/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/ByteString.h>
#include <AK/NonnullOwnPtr.h>
#include <AK/RedBlackTree.h>
#include <AK/Vector.h>
#include <LibDNS/Message.h>
#include <LibDNS/Resolver.h>
#include <LibCore/EventLoop.h>
#include <LibIPC/Transport.h>
#include <LibTest/TestCase.h>
#include <LibURL/Parser.h>
#include <LibRequests/Request.h>
#include <LibRequests/RequestClient.h>
#include <RequestServer/CnameChain.h>
#include <RequestServer/CnameDecisionGate.h>

using namespace DNS::Messages;

static ResourceRecord cname(StringView owner, StringView target, u32 ttl)
{
    return ResourceRecord { DomainName::from_string(owner), ResourceType::CNAME, Class::IN, ttl, Records::CNAME { DomainName::from_string(target) }, {} };
}

TEST_CASE(cname_chain_is_ordered_and_uses_minimum_ttl)
{
    Vector<ResourceRecord> records;
    records.append(cname("alias.example"sv, "middle.example"sv, 70));
    records.append(cname("middle.example"sv, "origin.example"sv, 25));

    auto result = RequestServer::extract_cname_chain(DomainName::from_string("ALIAS.example"sv), records);
    EXPECT(result.has_value());
    EXPECT_EQ(result->names.size(), 3u);
    EXPECT_EQ(result->names[0], "alias.example"sv);
    EXPECT_EQ(result->names[1], "middle.example"sv);
    EXPECT_EQ(result->names[2], "origin.example"sv);
    EXPECT_EQ(result->minimum_record_ttl_seconds, 25u);

    auto trailing_dot_result = RequestServer::extract_cname_chain(DomainName::from_string("alias.example."sv), records);
    EXPECT(trailing_dot_result.has_value());
    if (trailing_dot_result.has_value())
        EXPECT_EQ(trailing_dot_result->names, result->names);
}

TEST_CASE(cname_chain_rejects_loops_conflicting_owners_and_overlong_chains)
{
    Vector<ResourceRecord> loop;
    loop.append(cname("a.example"sv, "b.example"sv, 20));
    loop.append(cname("b.example"sv, "a.example"sv, 20));
    EXPECT(!RequestServer::extract_cname_chain(DomainName::from_string("a.example"sv), loop).has_value());

    Vector<ResourceRecord> duplicate_owner;
    duplicate_owner.append(cname("a.example"sv, "b.example"sv, 20));
    duplicate_owner.append(cname("a.example"sv, "b.example"sv, 8));
    auto deduplicated = RequestServer::extract_cname_chain(DomainName::from_string("a.example"sv), duplicate_owner);
    EXPECT(deduplicated.has_value());
    if (deduplicated.has_value())
        EXPECT_EQ(deduplicated->minimum_record_ttl_seconds, 8u);
    duplicate_owner.clear();
    duplicate_owner.append(cname("a.example"sv, "b.example"sv, 20));
    duplicate_owner.append(cname("a.example"sv, "c.example"sv, 20));
    EXPECT(!RequestServer::extract_cname_chain(DomainName::from_string("a.example"sv), duplicate_owner).has_value());

    Vector<ResourceRecord> exactly_at_limit;
    for (size_t index = 0; index < RequestServer::maximum_cname_chain_length; ++index)
        exactly_at_limit.append(cname(ByteString::formatted("n{}.example", index), ByteString::formatted("n{}.example", index + 1), 30));
    EXPECT(RequestServer::extract_cname_chain(DomainName::from_string("n0.example"sv), exactly_at_limit).has_value());

    exactly_at_limit.append(cname(ByteString::formatted("n{}.example", RequestServer::maximum_cname_chain_length), "tail.example"sv, 30));
    EXPECT(!RequestServer::extract_cname_chain(DomainName::from_string("n0.example"sv), exactly_at_limit).has_value());
}

TEST_CASE(cname_chain_absent_or_unrelated_records_do_not_create_candidate)
{
    Vector<ResourceRecord> unrelated;
    unrelated.append(cname("other.example"sv, "origin.example"sv, 20));
    EXPECT(!RequestServer::extract_cname_chain(DomainName::from_string("alias.example"sv), unrelated).has_value());
}

TEST_CASE(zero_ttl_is_preserved_as_noncacheable_alias_metadata)
{
    Vector<ResourceRecord> records;
    records.append(cname("alias.example"sv, "origin.example"sv, 0));
    auto result = RequestServer::extract_cname_chain(DomainName::from_string("alias.example"sv), records);
    EXPECT(result.has_value());
    EXPECT_EQ(result->minimum_record_ttl_seconds, 0u);
}

TEST_CASE(expired_cached_cname_record_cannot_become_candidate)
{
    auto original = DomainName::from_string("alias.example"sv);
    auto canonical = DomainName::from_string("origin.example"sv);
    auto lookup = make_ref_counted<DNS::LookupResult>(original);
    lookup->will_add_record_of_type(ResourceType::A);
    lookup->will_add_record_of_type(ResourceType::AAAA);
    auto received_at = UnixDateTime::now() - AK::Duration::from_seconds(5);
    lookup->add_record(cname("alias.example"sv, "origin.example"sv, 1), received_at);
    lookup->add_record(ResourceRecord { canonical, ResourceType::A, Class::IN, 60, Records::A { IPv4Address { 127, 0, 0, 1 } }, {} });
    lookup->finished_request();
    lookup->check_expiration();

    EXPECT(lookup->records(ResourceType::CNAME).is_empty());
    EXPECT(!RequestServer::extract_cname_chain(original, lookup->records(ResourceType::CNAME)).has_value());
}

TEST_CASE(cname_decision_is_bound_to_connection_request_nonce_and_is_one_shot)
{
    RequestServer::CnameDecisionGate gate;
    EXPECT(gate.begin(7, 11, 101));
    EXPECT(!gate.begin(7, 11, 102));
    EXPECT(!gate.consume(8, 11, 101));
    EXPECT(!gate.consume(7, 12, 101));
    EXPECT(!gate.consume(7, 11, 102));
    EXPECT(gate.is_pending());
    EXPECT(gate.consume(7, 11, 101));
    EXPECT(!gate.consume(7, 11, 101));

    EXPECT(gate.begin(7, 11, 202));
    EXPECT(gate.expire());
    EXPECT(!gate.consume(7, 11, 202));

    EXPECT(gate.begin(7, 11, 303));
    gate.cancel(); // stop/disconnect/destruction invalidates any queued response
    EXPECT(!gate.consume(7, 11, 303));
}

TEST_CASE(request_client_pins_request_while_candidate_callback_stops_itself)
{
    Core::EventLoop event_loop;
    auto pair = MUST(IPC::Transport::create_paired());
    auto remote_transport = MUST(pair.remote_handle.create_transport());
    (void)remote_transport;
    auto client = adopt_ref(*new Requests::RequestClient { move(pair.local), 77 });
    bool callback_returned_after_stop = false;
    size_t callback_count = 0;
    Requests::Request* request_from_map = nullptr;

    auto request = client->start_request(
        ByteString { "GET" },
        URL::Parser::basic_parse("http://localhost/"sv).release_value(),
        {}, {}, HTTP::CacheMode::Default, HTTP::Cookie::IncludeCredentials::No,
        Requests::RequestClient::TransferLease::No, {}, Requests::RequestClient::CacheMissNotification::No,
        0, {}, [&](u64, Vector<ByteString>, u32) {
            ++callback_count;
            // The map is the only owner. Removing this request from the callback used to destroy
            // its Function while the Function was still executing.
            VERIFY(request_from_map);
            VERIFY(request_from_map->stop());
            callback_returned_after_stop = true;
        });
    request_from_map = request.ptr();
    request = nullptr;

    Vector<ByteString> chain;
    chain.append(ByteString { "localhost" });
    client->cname_candidate(0, 0x1234, move(chain), 10);
    EXPECT(callback_returned_after_stop);

    Vector<ByteString> replayed_chain;
    replayed_chain.append(ByteString { "localhost" });
    client->cname_candidate(0, 0x1234, move(replayed_chain), 10);
    EXPECT_EQ(callback_count, 1u);
}

TEST_CASE(request_client_cname_terminal_observation_is_one_shot_and_cancel_is_reentrant_safe)
{
    Core::EventLoop event_loop;
    auto pair = MUST(IPC::Transport::create_paired());
    auto remote_transport = MUST(pair.remote_handle.create_transport());
    (void)remote_transport;
    auto client = adopt_ref(*new Requests::RequestClient { move(pair.local), 78 });
    size_t callback_count = 0;
    Requests::Request* request_from_callback = nullptr;

    auto request = client->start_request(
        ByteString { "GET" }, URL::Parser::basic_parse("http://localhost/"sv).release_value(),
        {}, {}, HTTP::CacheMode::Default, HTTP::Cookie::IncludeCredentials::No,
        Requests::RequestClient::TransferLease::No, {}, Requests::RequestClient::CacheMissNotification::No,
        0, {}, {}, [&](Requests::CnameObservationOutcome outcome, Vector<ByteString>, u32) {
            ++callback_count;
            EXPECT_EQ(outcome, Requests::CnameObservationOutcome::Canceled);
            VERIFY(request_from_callback);
            (void)request_from_callback->stop();
        });
    request_from_callback = request.ptr();

    EXPECT(request->stop());
    EXPECT_EQ(callback_count, 1u);
    // A late/replayed terminal event finds no live request; it cannot call the observer again.
    client->cname_observation(0, Requests::CnameObservationOutcome::Candidate, {}, 0);
    EXPECT_EQ(callback_count, 1u);
}

TEST_CASE(request_client_transfer_finishes_pending_cname_observation)
{
    Core::EventLoop event_loop;
    auto pair = MUST(IPC::Transport::create_paired());
    auto remote_transport = MUST(pair.remote_handle.create_transport());
    (void)remote_transport;
    auto client = adopt_ref(*new Requests::RequestClient { move(pair.local), 79 });
    size_t candidate_count = 0;
    size_t terminal_count = 0;
    bool callback_saw_request_removed = false;
    Requests::Request* request_from_callback = nullptr;

    auto request = client->start_request(
        ByteString { "GET" }, URL::Parser::basic_parse("http://localhost/"sv).release_value(),
        {}, {}, HTTP::CacheMode::Default, HTTP::Cookie::IncludeCredentials::No,
        Requests::RequestClient::TransferLease::No, {}, Requests::RequestClient::CacheMissNotification::No,
        0, {}, [&](u64, Vector<ByteString>, u32) { ++candidate_count; },
        [&](Requests::CnameObservationOutcome outcome, Vector<ByteString>, u32) {
            ++terminal_count;
            EXPECT_EQ(outcome, Requests::CnameObservationOutcome::Transferred);
            VERIFY(request_from_callback);
            // RequestClient must take the request out of its map before invoking observers.
            // A reentrant stop therefore cannot cancel a response already exported elsewhere.
            callback_saw_request_removed = !request_from_callback->stop();
        });
    request_from_callback = request.ptr();

    Vector<ByteString> chain;
    chain.append(ByteString { "localhost" });
    client->cname_candidate(0, 0x5678, move(chain), 10);
    EXPECT_EQ(candidate_count, 1u);
    client->request_transferred(0);
    EXPECT_EQ(terminal_count, 1u);
    EXPECT(callback_saw_request_removed);

    // Events from the old connection after transfer are ignored because the source request was removed.
    client->cname_observation(0, Requests::CnameObservationOutcome::Candidate, {}, 0);
    EXPECT_EQ(terminal_count, 1u);
}

TEST_CASE(request_client_rejects_unknown_cname_observation_values)
{
    Core::EventLoop event_loop;
    auto pair = MUST(IPC::Transport::create_paired());
    auto remote_transport = MUST(pair.remote_handle.create_transport());
    (void)remote_transport;
    auto client = adopt_ref(*new Requests::RequestClient { move(pair.local), 80 });
    size_t callback_count = 0;

    (void)client->start_request(
        ByteString { "GET" }, URL::Parser::basic_parse("http://localhost/"sv).release_value(),
        {}, {}, HTTP::CacheMode::Default, HTTP::Cookie::IncludeCredentials::No,
        Requests::RequestClient::TransferLease::No, {}, Requests::RequestClient::CacheMissNotification::No,
        0, {}, {}, [&](Requests::CnameObservationOutcome outcome, Vector<ByteString> chain, u32 ttl) {
            ++callback_count;
            EXPECT_EQ(outcome, Requests::CnameObservationOutcome::Failed);
            EXPECT(chain.is_empty());
            EXPECT_EQ(ttl, 0u);
        });

    Vector<ByteString> untrusted_chain;
    untrusted_chain.append(ByteString { "untrusted.example" });
    client->cname_observation(0, static_cast<Requests::CnameObservationOutcome>(0xff), move(untrusted_chain), 45);
    EXPECT_EQ(callback_count, 1u);
    EXPECT(!Requests::is_valid_cname_observation_outcome(static_cast<Requests::CnameObservationOutcome>(0xff)));
}
