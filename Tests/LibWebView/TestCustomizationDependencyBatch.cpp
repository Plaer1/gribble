/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/ByteBuffer.h>
#include <AK/Function.h>
#include <AK/Vector.h>
#include <LibTest/TestCase.h>
#include <LibURL/Parser.h>
#include <LibURL/URL.h>
#include <LibWebView/Customization/DependencyBatch.h>
#include <LibWebView/Customization/UserscriptMetadata.h>

using namespace WebView::Customization;

struct PendingRequest {
    URL::URL url;
    size_t response_body_limit { 0 };
    DependencyBatch::FetchCallback callback;
};

struct FakeFetcher {
    Vector<PendingRequest> pending;
    DependencyBatch::Fetcher function()
    {
        return [this](URL::URL url, size_t body_limit, DependencyBatch::FetchCallback callback) {
            pending.append({ move(url), body_limit, move(callback) });
        };
    }
};

static DependencyPlanResult make_plan(StringView directives)
{
    auto source = MUST(String::formatted("// ==UserScript==\n// @name Dependency batch\n// @namespace tests\n// @version 1\n{}// ==/UserScript==\nvoid 0;\n", directives));
    auto parsed = parse_userscript_metadata(source.bytes_as_string_view());
    VERIFY(parsed.metadata.has_value());
    return build_dependency_plan(parsed.metadata.value());
}

static URL::URL parse_url(StringView value)
{
    return URL::Parser::basic_parse(value).release_value();
}

static DependencyFetchResponse response_for(URL::URL const& url, StringView body)
{
    return {
        .response_url = url,
        .status_code = 200,
        .redirect_location = {},
        .redirect_was_followed = false,
        .body = MUST(ByteBuffer::copy(body.bytes())),
    };
}

TEST_CASE(dependency_batch_fetches_sequentially_preserving_order_and_duplicates)
{
    auto plan = make_plan(
        "// @require https://cdn.example.test/a.js\n"
        "// @resource logo https://cdn.example.test/logo.png\n"
        "// @require https://cdn.example.test/a.js\n"sv);
    VERIFY(plan.valid);

    FakeFetcher fake;
    auto batch = MUST(DependencyBatch::create(plan, fake.function()));
    Optional<CompletedDependencyBatch> completed;
    String failure;
    MUST(batch->start([&](auto result, String error) {
        completed = move(result);
        failure = move(error);
    }));
    EXPECT_EQ(fake.pending.size(), 1u);
    EXPECT_EQ(fake.pending[0].response_body_limit, DependencyBatch::maximum_response_bytes);

    for (size_t i = 0; i < 3; ++i) {
        auto request = move(fake.pending[i]);
        EXPECT_EQ(request.url, plan.dependencies[i].url);
        request.callback(response_for(request.url, "body"sv));
        if (i < 2)
            EXPECT_EQ(fake.pending.size(), i + 2);
    }

    EXPECT(failure.is_empty());
    VERIFY(completed.has_value());
    EXPECT_EQ(completed->dependencies.size(), 3u);
    EXPECT_EQ(completed->dependencies[0].kind, DependencyKind::Require);
    EXPECT_EQ(completed->dependencies[1].resource_name.value(), "logo"sv);
    EXPECT_EQ(completed->dependencies[2].final_url, completed->dependencies[0].final_url);
    EXPECT(batch->is_finished());
}

TEST_CASE(dependency_batch_never_publishes_partial_result_after_failure)
{
    auto plan = make_plan(
        "// @require https://cdn.example.test/a.js\n"
        "// @require https://cdn.example.test/b.js\n"sv);
    FakeFetcher fake;
    auto batch = MUST(DependencyBatch::create(plan, fake.function()));
    bool called = false;
    Optional<CompletedDependencyBatch> completed;
    MUST(batch->start([&](auto result, String) {
        called = true;
        completed = move(result);
    }));

    auto first = move(fake.pending[0]);
    first.callback(response_for(first.url, "first"sv));
    EXPECT_EQ(fake.pending.size(), 2u);
    auto second = move(fake.pending[1]);
    second.callback({});

    EXPECT(called);
    EXPECT(!completed.has_value());
    EXPECT(batch->is_finished());
}

TEST_CASE(dependency_batch_ignores_duplicate_and_stale_callbacks)
{
    auto plan = make_plan(
        "// @require https://cdn.example.test/a.js\n"
        "// @require https://cdn.example.test/b.js\n"sv);
    FakeFetcher fake;
    auto batch = MUST(DependencyBatch::create(plan, fake.function()));
    Optional<CompletedDependencyBatch> completed;
    MUST(batch->start([&](auto result, String) { completed = move(result); }));

    auto first_url = fake.pending[0].url;
    fake.pending[0].callback(response_for(first_url, "first"sv));
    EXPECT_EQ(fake.pending.size(), 2u);
    fake.pending[0].callback({});
    EXPECT(!batch->is_finished());

    auto second = move(fake.pending[1]);
    second.callback(response_for(second.url, "second"sv));
    VERIFY(completed.has_value());
    EXPECT_EQ(completed->dependencies.size(), 2u);
}

TEST_CASE(dependency_batch_cancel_discards_staged_data_and_ignores_late_response)
{
    auto plan = make_plan(
        "// @require https://cdn.example.test/a.js\n"
        "// @require https://cdn.example.test/b.js\n"sv);
    FakeFetcher fake;
    auto batch = MUST(DependencyBatch::create(plan, fake.function()));
    size_t completion_count = 0;
    Optional<CompletedDependencyBatch> completed;
    MUST(batch->start([&](auto result, String) {
        ++completion_count;
        completed = move(result);
    }));
    auto first = move(fake.pending[0]);
    first.callback(response_for(first.url, "first"sv));
    auto second = move(fake.pending[1]);
    batch->cancel();
    second.callback(response_for(second.url, "late"sv));

    EXPECT_EQ(completion_count, 1u);
    EXPECT(!completed.has_value());
    EXPECT(batch->is_finished());
}

TEST_CASE(dependency_batch_accepts_only_credential_free_same_origin_redirect_chains)
{
    auto plan = make_plan("// @require https://cdn.example.test/a.js\n"sv);
    FakeFetcher fake;
    auto batch = MUST(DependencyBatch::create(plan, fake.function()));
    Optional<CompletedDependencyBatch> completed;
    MUST(batch->start([&](auto result, String) { completed = move(result); }));
    auto request = move(fake.pending[0]);
    auto redirect = parse_url("https://cdn.example.test/final.js"sv);
    auto redirect_response = response_for(request.url, ""sv);
    redirect_response.status_code = 302;
    redirect_response.redirect_location = redirect;
    request.callback(move(redirect_response));
    EXPECT_EQ(fake.pending.size(), 2u);
    auto final_request = move(fake.pending[1]);
    EXPECT_EQ(final_request.url, redirect);
    final_request.callback(response_for(final_request.url, "ok"sv));
    VERIFY(completed.has_value());
    EXPECT_EQ(completed->dependencies[0].final_url, redirect);

    FakeFetcher cross_origin_fake;
    auto cross_origin_batch = MUST(DependencyBatch::create(plan, cross_origin_fake.function()));
    bool rejected = false;
    MUST(cross_origin_batch->start([&](auto result, String) { rejected = !result.has_value(); }));
    auto cross_request = move(cross_origin_fake.pending[0]);
    auto unsafe = parse_url("https://other.example.test/final.js"sv);
    auto unsafe_response = response_for(cross_request.url, ""sv);
    unsafe_response.status_code = 302;
    unsafe_response.redirect_location = unsafe;
    cross_request.callback(move(unsafe_response));
    EXPECT(rejected);
    // The cross-origin URL is rejected before it can be handed to the fetch transport.
    EXPECT_EQ(cross_origin_fake.pending.size(), 1u);
}

TEST_CASE(dependency_batch_rejects_transport_followed_and_inconsistent_responses)
{
    auto plan = make_plan("// @require https://cdn.example.test/a.js\n"sv);
    for (bool followed : { false, true }) {
        FakeFetcher fake;
        auto batch = MUST(DependencyBatch::create(plan, fake.function()));
        bool rejected = false;
        MUST(batch->start([&](auto result, String) { rejected = !result.has_value(); }));
        auto request = move(fake.pending[0]);
        auto response = response_for(request.url, ""sv);
        response.redirect_was_followed = followed;
        if (!followed)
            response.response_url = parse_url("https://cdn.example.test/other.js"sv);
        request.callback(move(response));
        EXPECT(rejected);
        EXPECT_EQ(fake.pending.size(), 1u);
    }
}

TEST_CASE(dependency_batch_rejects_unsuccessful_status_and_malformed_redirect)
{
    auto plan = make_plan("// @require https://cdn.example.test/a.js\n"sv);
    struct ResponseCase {
        u16 status;
        bool has_location;
    };
    for (auto [status, has_location] : { ResponseCase { 404, false }, ResponseCase { 302, false }, ResponseCase { 200, true } }) {
        FakeFetcher fake;
        auto batch = MUST(DependencyBatch::create(plan, fake.function()));
        bool rejected = false;
        MUST(batch->start([&](auto result, String) { rejected = !result.has_value(); }));
        auto request = move(fake.pending[0]);
        auto response = response_for(request.url, "error page"sv);
        response.status_code = status;
        if (has_location)
            response.redirect_location = parse_url("https://cdn.example.test/elsewhere.js"sv);
        request.callback(move(response));
        EXPECT(rejected);
        EXPECT_EQ(fake.pending.size(), 1u);
    }
}

TEST_CASE(dependency_batch_rejects_redirect_response_bodies)
{
    auto plan = make_plan("// @require https://cdn.example.test/a.js\n"sv);
    FakeFetcher fake;
    auto batch = MUST(DependencyBatch::create(plan, fake.function()));
    bool rejected = false;
    MUST(batch->start([&](auto result, String) { rejected = !result.has_value(); }));
    auto request = move(fake.pending[0]);
    auto response = response_for(request.url, "unexpected redirect payload"sv);
    response.status_code = 302;
    response.redirect_location = parse_url("https://cdn.example.test/final.js"sv);
    request.callback(move(response));
    EXPECT(rejected);
    EXPECT_EQ(fake.pending.size(), 1u);
}

TEST_CASE(dependency_batch_rejects_unsafe_redirects_and_response_size_overruns)
{
    auto plan = make_plan("// @require https://cdn.example.test/a.js\n"sv);
    auto run_with_response = [&](DependencyFetchResponse response) {
        FakeFetcher fake;
        auto batch = MUST(DependencyBatch::create(plan, fake.function()));
        bool rejected = false;
        MUST(batch->start([&](auto result, String) { rejected = !result.has_value(); }));
        auto request = move(fake.pending[0]);
        request.callback(move(response));
        return rejected;
    };

    auto credentialed = parse_url("https://user:secret@cdn.example.test/final.js"sv);
    auto credentialed_response = response_for(plan.dependencies[0].url, ""sv);
    credentialed_response.status_code = 302;
    credentialed_response.redirect_location = credentialed;
    EXPECT(run_with_response(move(credentialed_response)));

    FakeFetcher redirect_limit_fake;
    auto redirect_limit_batch = MUST(DependencyBatch::create(plan, redirect_limit_fake.function()));
    bool redirect_limit_rejected = false;
    MUST(redirect_limit_batch->start([&](auto result, String) { redirect_limit_rejected = !result.has_value(); }));
    for (size_t i = 0; i <= DependencyBatch::maximum_redirects; ++i) {
        auto request = move(redirect_limit_fake.pending[i]);
        auto next = parse_url(MUST(String::formatted("https://cdn.example.test/r{}.js", i)));
        auto redirect_response = response_for(request.url, ""sv);
        redirect_response.status_code = 302;
        redirect_response.redirect_location = next;
        request.callback(move(redirect_response));
    }
    EXPECT(redirect_limit_rejected);
    EXPECT_EQ(redirect_limit_fake.pending.size(), DependencyBatch::maximum_redirects + 1);

    auto oversized = response_for(plan.dependencies[0].url, ""sv);
    oversized.body = MUST(ByteBuffer::create_zeroed(DependencyBatch::maximum_response_bytes + 1));
    EXPECT(run_with_response(move(oversized)));
}

TEST_CASE(dependency_batch_enforces_aggregate_body_limit)
{
    auto plan = make_plan(
        "// @require https://cdn.example.test/a.js\n"
        "// @require https://cdn.example.test/b.js\n"
        "// @require https://cdn.example.test/c.js\n"sv);
    FakeFetcher fake;
    auto batch = MUST(DependencyBatch::create(plan, fake.function()));
    bool rejected = false;
    MUST(batch->start([&](auto result, String) { rejected = !result.has_value(); }));

    for (size_t i = 0; i < 3; ++i) {
        auto request = move(fake.pending[i]);
        auto response = response_for(request.url, ""sv);
        EXPECT_EQ(request.response_body_limit, min(DependencyBatch::maximum_response_bytes, DependencyBatch::maximum_aggregate_bytes - i * DependencyBatch::maximum_response_bytes));
        response.body = MUST(ByteBuffer::create_zeroed(i < 2 ? DependencyBatch::maximum_response_bytes : 1));
        request.callback(move(response));
    }
    EXPECT(rejected);
}

TEST_CASE(dependency_batch_rejects_unverifiable_integrity_before_fetch)
{
    auto plan = make_plan("// @require https://cdn.example.test/a.js\n"sv);
    plan.dependencies[0].integrity = DependencyIntegrity { .algorithm = "sha256"_string, .digest = "abc"_string };
    bool fetched = false;
    auto creation = DependencyBatch::create(plan, [&](URL::URL, size_t, DependencyBatch::FetchCallback) { fetched = true; });
    EXPECT(creation.is_error());
    EXPECT(!fetched);
}

TEST_CASE(dependency_batch_does_not_trust_plan_validity_for_unknown_dependency_kinds)
{
    auto plan = make_plan("// @require https://cdn.example.test/a.js\n"sv);
    plan.dependencies[0].kind = static_cast<DependencyKind>(0xff);
    bool fetched = false;
    auto creation = DependencyBatch::create(plan, [&](URL::URL, size_t, DependencyBatch::FetchCallback) { fetched = true; });
    EXPECT(creation.is_error());
    EXPECT(!fetched);
}
