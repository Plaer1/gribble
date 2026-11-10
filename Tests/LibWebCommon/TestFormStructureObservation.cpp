/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/MemoryStream.h>
#include <LibIPC/Decoder.h>
#include <LibIPC/Encoder.h>
#include <LibTest/TestCase.h>
#include <LibURL/Host.h>
#include <LibURL/Origin.h>
#include <LibURL/Parser.h>
#include <LibWebCommon/HTML/FormStructureObservation.h>

using namespace Web::HTML;

static URL::URL parse_url(StringView input)
{
    return URL::Parser::basic_parse(input).release_value();
}

static FormStructureObservation::FrameIdentity identity(Web::PageId page, u64 id, u32 ordinal, URL::Origin origin = URL::Origin::create_opaque())
{
    return {
        .page_id = page,
        .navigable_id = { .namespace_id = 1, .local_id = id },
        .document_id = { .namespace_id = 2, .local_id = id + 100 },
        .history_entry_identity = {
            .document_state_id = { .namespace_id = 3, .local_id = id + 200 },
            .navigation_api_id = {},
        },
        .document_url = parse_url("https://example.test/document"sv),
        .document_origin = move(origin),
        .traversal_ordinal = ordinal,
    };
}

static FormStructureObservation::Frame frame(FormStructureObservation::FrameIdentity frame_identity)
{
    return { .identity = move(frame_identity), .visited_node_count = 1 };
}

static Vector<FormStructureObservationCollector::ExpectedParticipant> interleaved_expected()
{
    return {
        { identity(Web::PageId { 11 }, 1, 0) },
        { identity(Web::PageId { 12 }, 2, 1) },
        { identity(Web::PageId { 11 }, 3, 2) },
    };
}

TEST_CASE(page_replies_reassemble_global_interleaving_in_canonical_order)
{
    auto expected = interleaved_expected();
    auto collector = MUST(FormStructureObservationCollector::create({ .session_scope_id = 5, .session_tab_id = 7, .host_generation = 9, .operation_nonce = 12 }, expected));

    FormStructureObservation::PageReply page_b {
        .session_scope_id = 5,
        .session_tab_id = 7,
        .host_generation = 9,
        .operation_nonce = 12,
        .source_page_id = Web::PageId { 12 },
        .frames = { frame(expected[1].identity) },
    };
    FormStructureObservation::PageReply page_a {
        .session_scope_id = 5,
        .session_tab_id = 7,
        .host_generation = 9,
        .operation_nonce = 12,
        .source_page_id = Web::PageId { 11 },
        .frames = { frame(expected[0].identity), frame(expected[2].identity) },
    };
    MUST(collector.accept_page_reply(move(page_b)));
    MUST(collector.accept_page_reply(move(page_a)));

    auto collected = MUST(collector.finish(expected));
    ASSERT(collected.size() == 3);
    EXPECT_EQ(collected[0].identity.traversal_ordinal, 0u);
    EXPECT_EQ(collected[1].identity.traversal_ordinal, 1u);
    EXPECT_EQ(collected[2].identity.traversal_ordinal, 2u);
    EXPECT_EQ(collected[0].identity.page_id, Web::PageId { 11 });
    EXPECT_EQ(collected[1].identity.page_id, Web::PageId { 12 });
    EXPECT_EQ(collected[2].identity.page_id, Web::PageId { 11 });
    EXPECT(collector.is_terminal());
}

TEST_CASE(missing_page_or_changed_current_inventory_discards_partial_collection)
{
    auto expected = interleaved_expected();
    auto collector = MUST(FormStructureObservationCollector::create({ .session_scope_id = 5, .session_tab_id = 7, .host_generation = 9, .operation_nonce = 12 }, expected));
    MUST(collector.accept_page_reply({ .session_scope_id = 5, .session_tab_id = 7, .host_generation = 9, .operation_nonce = 12, .source_page_id = Web::PageId { 11 }, .frames = { frame(expected[0].identity), frame(expected[2].identity) } }));
    EXPECT(collector.finish(expected).is_error());
    EXPECT(collector.is_terminal());

    auto changed = MUST(FormStructureObservationCollector::create({ .session_scope_id = 5, .session_tab_id = 7, .host_generation = 9, .operation_nonce = 12 }, expected));
    MUST(changed.accept_page_reply({ .session_scope_id = 5, .session_tab_id = 7, .host_generation = 9, .operation_nonce = 12, .source_page_id = Web::PageId { 12 }, .frames = { frame(expected[1].identity) } }));
    auto changed_inventory = expected;
    changed_inventory[2].identity.traversal_ordinal = 1;
    EXPECT(changed.finish(changed_inventory).is_error());
    EXPECT(changed.is_terminal());
}

TEST_CASE(aggregate_visited_node_budget_applies_across_page_replies)
{
    Vector<FormStructureObservationCollector::ExpectedParticipant> expected {
        { identity(Web::PageId { 11 }, 1, 0) },
        { identity(Web::PageId { 12 }, 2, 1) },
    };
    FormStructureObservation::Limits limits;
    limits.max_total_visited_nodes = 5;
    auto collector = MUST(FormStructureObservationCollector::create(
        { .session_scope_id = 5, .session_tab_id = 7, .host_generation = 9, .operation_nonce = 12 }, expected, limits));

    auto first_frame = frame(expected[0].identity);
    first_frame.visited_node_count = 3;
    MUST(collector.accept_page_reply({
        .session_scope_id = 5,
        .session_tab_id = 7,
        .host_generation = 9,
        .operation_nonce = 12,
        .source_page_id = Web::PageId { 11 },
        .frames = { move(first_frame) },
    }));

    auto second_frame = frame(expected[1].identity);
    second_frame.visited_node_count = 3;
    EXPECT(collector.accept_page_reply({
                                           .session_scope_id = 5,
                                           .session_tab_id = 7,
                                           .host_generation = 9,
                                           .operation_nonce = 12,
                                           .source_page_id = Web::PageId { 12 },
                                           .frames = { move(second_frame) },
                                       })
            .is_error());
    EXPECT(collector.is_terminal());
}

static FormStructureObservation::CaptureRequest interleaved_request()
{
    auto frame_a0 = identity(Web::PageId { 11 }, 1, 0);
    auto frame_b1 = identity(Web::PageId { 12 }, 2, 1);
    auto frame_a2 = identity(Web::PageId { 11 }, 3, 2);
    return {
        .session_scope_id = 5,
        .session_tab_id = 7,
        .host_generation = 9,
        .operation_nonce = 12,
        .total_visited_node_budget = 7,
        .pages = {
            { .page_id = Web::PageId { 11 }, .frames = { { .identity = move(frame_a0), .max_visited_node_count = 2 }, { .identity = move(frame_a2), .max_visited_node_count = 2 } } },
            { .page_id = Web::PageId { 12 }, .frames = { { .identity = move(frame_b1), .max_visited_node_count = 3 } } },
        },
    };
}

TEST_CASE(capture_request_round_trip_preserves_page_partitions_identity_and_budgets)
{
    auto request = interleaved_request();
    auto opaque_origin = request.pages[0].frames[0].identity.document_origin;
    IPC::MessageBuffer message;
    IPC::Encoder encoder { message };
    MUST(encoder.encode(request));
    Queue<IPC::Attachment> attachments;
    FixedMemoryStream stream { message.data().span() };
    IPC::Decoder decoder { stream, attachments };
    auto decoded = MUST(decoder.decode<FormStructureObservation::CaptureRequest>());
    EXPECT_EQ(decoded, request);
    EXPECT_EQ(decoded.pages[0].frames[0].identity.document_origin, opaque_origin);
    EXPECT_EQ(decoded.pages[0].frames[0].identity.traversal_ordinal, 0u);
    EXPECT_EQ(decoded.pages[0].frames[1].identity.traversal_ordinal, 2u);
    EXPECT_EQ(decoded.pages[1].frames[0].identity.traversal_ordinal, 1u);
}

TEST_CASE(capture_request_rejects_bad_partition_and_budget_atomically)
{
    auto request = interleaved_request();
    request.pages[1].frames[0].max_visited_node_count = 4;
    EXPECT(FormStructureObservation::validate_capture_request(request, {}).is_error());

    request = interleaved_request();
    request.pages[1].frames[0].identity.page_id = Web::PageId { 11 };
    EXPECT(FormStructureObservation::validate_capture_request(request, {}).is_error());

    request = interleaved_request();
    request.pages[0].frames[1].identity.traversal_ordinal = 3;
    EXPECT(FormStructureObservation::validate_capture_request(request, {}).is_error());

    request = interleaved_request();
    request.pages[1].frames[0].identity.navigable_id = request.pages[0].frames[0].identity.navigable_id;
    EXPECT(FormStructureObservation::validate_capture_request(request, {}).is_error());

    request = interleaved_request();
    request.pages[0].frames.clear();
    EXPECT(FormStructureObservation::validate_capture_request(request, {}).is_error());

    request = interleaved_request();
    request.total_visited_node_budget = FormStructureObservation::Limits {}.max_total_visited_nodes + 1;
    EXPECT(FormStructureObservation::validate_capture_request(request, {}).is_error());

    request = interleaved_request();
    auto duplicate_page = request.pages[0];
    request.pages.append(move(duplicate_page));
    EXPECT(FormStructureObservation::validate_capture_request(request, {}).is_error());

    IPC::MessageBuffer message;
    IPC::Encoder encoder { message };
    EXPECT(encoder.encode(request).is_error());
    EXPECT(message.data().is_empty());
}

TEST_CASE(wrong_page_duplicate_reply_and_stale_operation_fail_closed)
{
    auto expected = interleaved_expected();
    auto wrong_page = MUST(FormStructureObservationCollector::create({ .session_scope_id = 5, .session_tab_id = 7, .host_generation = 9, .operation_nonce = 12 }, expected));
    auto wrong = FormStructureObservation::PageReply { .session_scope_id = 5, .session_tab_id = 7, .host_generation = 9, .operation_nonce = 12, .source_page_id = Web::PageId { 99 }, .frames = { frame(expected[0].identity) } };
    EXPECT(wrong_page.accept_page_reply(move(wrong)).is_error());
    EXPECT(wrong_page.is_terminal());

    auto duplicate_page = MUST(FormStructureObservationCollector::create({ .session_scope_id = 5, .session_tab_id = 7, .host_generation = 9, .operation_nonce = 12 }, expected));
    auto page_a = FormStructureObservation::PageReply { .session_scope_id = 5, .session_tab_id = 7, .host_generation = 9, .operation_nonce = 12, .source_page_id = Web::PageId { 11 }, .frames = { frame(expected[0].identity), frame(expected[2].identity) } };
    MUST(duplicate_page.accept_page_reply(page_a));
    EXPECT(duplicate_page.accept_page_reply(move(page_a)).is_error());
    EXPECT(duplicate_page.is_terminal());

    auto stale = MUST(FormStructureObservationCollector::create({ .session_scope_id = 5, .session_tab_id = 7, .host_generation = 9, .operation_nonce = 12 }, expected));
    auto stale_reply = FormStructureObservation::PageReply { .session_scope_id = 5, .session_tab_id = 7, .host_generation = 8, .operation_nonce = 12, .source_page_id = Web::PageId { 12 }, .frames = { frame(expected[1].identity) } };
    EXPECT(stale.accept_page_reply(move(stale_reply)).is_error());
    EXPECT(stale.is_terminal());
}

TEST_CASE(unsupported_frame_and_global_ordinal_gaps_are_rejected)
{
    auto expected = interleaved_expected();
    auto gap = expected;
    gap[2].identity.traversal_ordinal = 3;
    EXPECT(FormStructureObservationCollector::create({ .session_scope_id = 5, .session_tab_id = 7, .host_generation = 9, .operation_nonce = 12 }, move(gap)).is_error());

    auto collector = MUST(FormStructureObservationCollector::create({ .session_scope_id = 5, .session_tab_id = 7, .host_generation = 9, .operation_nonce = 12 }, expected));
    auto unsupported = frame(expected[1].identity);
    unsupported.status = FormStructureObservation::Status::Unsupported;
    unsupported.unsupported_reason = FormStructureObservation::UnsupportedReason::PasswordControl;
    FormStructureObservation::PageReply reply { .session_scope_id = 5, .session_tab_id = 7, .host_generation = 9, .operation_nonce = 12, .source_page_id = Web::PageId { 12 }, .frames = { move(unsupported) } };
    EXPECT(collector.accept_page_reply(move(reply)).is_error());
    EXPECT(collector.is_terminal());
}

static FormStructureObservation::ActivityOperation activity_operation()
{
    return {
        .session_window_id = 22,
        .session_scope_id = 5,
        .session_tab_id = 7,
        .host_generation = 9,
        .operation_nonce = 12,
        .total_visited_node_budget = 7,
    };
}

static Vector<FormStructureObservation::ActivityExpectedPage> activity_expected_pages()
{
    auto a0 = identity(Web::PageId { 11 }, 1, 0);
    auto b1 = identity(Web::PageId { 12 }, 2, 1);
    auto a2 = identity(Web::PageId { 11 }, 3, 2);
    return {
        { .page_id = Web::PageId { 11 }, .frames = { { .identity = move(a0), .max_visited_node_count = 2 }, { .identity = move(a2), .max_visited_node_count = 2 } } },
        { .page_id = Web::PageId { 12 }, .frames = { { .identity = move(b1), .max_visited_node_count = 3 } } },
    };
}

static FormStructureObservation::ActivityFrameResult activity_result(FormStructureObservation::FrameIdentity frame_identity, bool dirty = false)
{
    return { .identity = move(frame_identity), .status = FormStructureObservation::Status::Complete, .has_dirty_fields = dirty };
}

TEST_CASE(form_activity_page_request_and_reply_round_trip_value_free_status_and_native_identity)
{
    auto expected = activity_expected_pages();
    auto const& frame_a = expected[0].frames[0];
    FormStructureObservation::ActivityPageRequest request {
        .session_window_id = 22,
        .session_scope_id = 5,
        .session_tab_id = 7,
        .host_generation = 9,
        .operation_nonce = 12,
        .source_page_id = Web::PageId { 11 },
        .total_visited_node_budget = 4,
        .frames = expected[0].frames,
    };
    IPC::MessageBuffer request_message;
    IPC::Encoder request_encoder { request_message };
    MUST(request_encoder.encode(request));
    Queue<IPC::Attachment> request_attachments;
    FixedMemoryStream request_stream { request_message.data().span() };
    IPC::Decoder request_decoder { request_stream, request_attachments };
    auto decoded_request = MUST(request_decoder.decode<FormStructureObservation::ActivityPageRequest>());
    EXPECT_EQ(decoded_request, request);
    EXPECT_EQ(decoded_request.frames[0].identity.document_origin, frame_a.identity.document_origin);

    FormStructureObservation::ActivityPageReply reply {
        .session_window_id = 22,
        .session_scope_id = 5,
        .session_tab_id = 7,
        .host_generation = 9,
        .operation_nonce = 12,
        .source_page_id = Web::PageId { 11 },
        .frames = { activity_result(frame_a.identity, true), activity_result(expected[0].frames[1].identity) },
    };
    IPC::MessageBuffer reply_message;
    IPC::Encoder reply_encoder { reply_message };
    MUST(reply_encoder.encode(reply));
    Queue<IPC::Attachment> reply_attachments;
    FixedMemoryStream reply_stream { reply_message.data().span() };
    IPC::Decoder reply_decoder { reply_stream, reply_attachments };
    auto decoded_reply = MUST(reply_decoder.decode<FormStructureObservation::ActivityPageReply>());
    EXPECT_EQ(decoded_reply, reply);
    EXPECT_EQ(decoded_reply.frames[0].status, FormStructureObservation::Status::Complete);
    EXPECT(decoded_reply.frames[0].has_dirty_fields);
}

static FormControlWitness shared_text_control(size_t order, u32 path)
{
    return {
        .tree_order_index = order,
        .kind = FormControlKind::TextInput,
        .element = {
            .child_node_path = { path },
            .namespace_uri = Utf16String::from_utf8("http://www.w3.org/1999/xhtml"sv),
            .local_name = Utf16String::from_utf8("input"sv),
            .id_attribute = Utf16String {},
            .name_attribute = {},
            .input_type = Utf16String::from_utf8("text"sv),
            .autocomplete_attribute = Utf16String::from_utf8("off"sv),
        },
    };
}

TEST_CASE(structural_page_request_and_reply_round_trip_shared_utf16_witness_and_opaque_origin)
{
    auto frame_identity = identity(Web::PageId { 11 }, 1, 0);
    char16_t unpaired_surrogate[] { 0xd800 };
    auto control = shared_text_control(0, 1);
    control.element.name_attribute = Utf16String::from_utf16({ unpaired_surrogate, 1 });
    auto request = FormStructureObservation::StructuralPageRequest {
        .session_window_id = 22,
        .session_scope_id = 5,
        .session_tab_id = 7,
        .host_generation = 9,
        .operation_nonce = 12,
        .source_page_id = Web::PageId { 11 },
        .total_visited_node_budget = 4,
        .frames = { { .identity = frame_identity, .max_visited_node_count = 4 } },
    };
    IPC::MessageBuffer request_message;
    IPC::Encoder request_encoder { request_message };
    MUST(request_encoder.encode(request));
    Queue<IPC::Attachment> request_attachments;
    FixedMemoryStream request_stream { request_message.data().span() };
    IPC::Decoder request_decoder { request_stream, request_attachments };
    auto decoded_request = MUST(request_decoder.decode<FormStructureObservation::StructuralPageRequest>());
    EXPECT_EQ(decoded_request, request);
    EXPECT_EQ(decoded_request.frames[0].identity.document_origin, frame_identity.document_origin);

    auto select = FormControlWitness {
        .tree_order_index = 1,
        .kind = FormControlKind::SelectOne,
        .element = {
            .child_node_path = { 2 },
            .namespace_uri = Utf16String::from_utf8("http://www.w3.org/1999/xhtml"sv),
            .local_name = Utf16String::from_utf8("select"sv),
        },
        .options = {
            { .child_node_path = { 0 }, .id_attribute = {}, .value_attribute = Utf16String {}, .label_attribute = Utf16String::from_utf8("empty value"sv) },
            { .child_node_path = { 1 }, .id_attribute = {}, .value_attribute = {}, .label_attribute = Utf16String::from_utf8("absent value"sv) },
        },
    };
    FormStructureObservation::StructuralPageReply reply {
        .session_window_id = 22,
        .session_scope_id = 5,
        .session_tab_id = 7,
        .host_generation = 9,
        .operation_nonce = 12,
        .source_page_id = Web::PageId { 11 },
        .frames = {
            {
                .identity = frame_identity,
                .status = FormStructureObservation::Status::Complete,
                .visited_node_count = 4,
                .controls = { move(control), move(select) },
            },
        },
    };
    IPC::MessageBuffer reply_message;
    IPC::Encoder reply_encoder { reply_message };
    MUST(reply_encoder.encode(reply));
    Queue<IPC::Attachment> reply_attachments;
    FixedMemoryStream reply_stream { reply_message.data().span() };
    IPC::Decoder reply_decoder { reply_stream, reply_attachments };
    auto decoded_reply = MUST(reply_decoder.decode<FormStructureObservation::StructuralPageReply>());
    EXPECT_EQ(decoded_reply, reply);
    EXPECT_EQ(decoded_reply.frames[0].controls[0].element.name_attribute->length_in_code_units(), 1u);
    EXPECT_EQ(decoded_reply.frames[0].controls[0].element.name_attribute->code_unit_at(0), 0xd800);
    EXPECT(decoded_reply.frames[0].controls[1].options[0].value_attribute.has_value());
    EXPECT(decoded_reply.frames[0].controls[1].options[0].value_attribute->is_empty());
    EXPECT(!decoded_reply.frames[0].controls[1].options[1].value_attribute.has_value());
}

TEST_CASE(form_state_page_reply_round_trips_saved_and_default_state_without_losing_presence)
{
    auto frame_identity = identity(Web::PageId { 11 }, 1, 0);
    auto text = shared_text_control(0, 1);
    auto select = FormControlWitness {
        .tree_order_index = 1,
        .kind = FormControlKind::SelectMultiple,
        .element = {
            .child_node_path = { 2 },
            .namespace_uri = Utf16String::from_utf8("http://www.w3.org/1999/xhtml"sv),
            .local_name = Utf16String::from_utf8("select"sv),
            .multiple_attribute = true,
        },
        .options = {
            { .child_node_path = { 0 }, .value_attribute = Utf16String {} },
            { .child_node_path = { 1 }, .value_attribute = {} },
        },
    };
    auto reply = FormStructureObservation::FormStatePageReply {
        .session_window_id = 22,
        .session_scope_id = 5,
        .session_tab_id = 7,
        .host_generation = 9,
        .operation_nonce = 12,
        .source_page_id = Web::PageId { 11 },
        .frames = {
            {
                .identity = frame_identity,
                .status = FormStructureObservation::Status::Complete,
                .visited_node_count = 4,
                .controls = {
                    {
                        .witness = move(text),
                        .disposition = FormStructureObservation::StateDisposition::SavedField,
                        .state = FormStructureObservation::CapturedFieldState { .value = Utf16String::from_utf8("typed"sv) },
                    },
                    {
                        .witness = move(select),
                        .disposition = FormStructureObservation::StateDisposition::SavedField,
                        .state = FormStructureObservation::CapturedFieldState { .selected_option_indexes = { 0 } },
                    },
                },
            },
        },
    };
    EXPECT(!FormStructureObservation::validate_form_state_page_reply(reply, {}).is_error());

    IPC::MessageBuffer message;
    IPC::Encoder encoder { message };
    MUST(encoder.encode(reply));
    Queue<IPC::Attachment> attachments;
    FixedMemoryStream stream { message.data().span() };
    IPC::Decoder decoder { stream, attachments };
    auto decoded = MUST(decoder.decode<FormStructureObservation::FormStatePageReply>());
    EXPECT_EQ(decoded, reply);
    EXPECT(decoded.frames[0].controls[0].state->value.has_value());
    EXPECT(decoded.frames[0].controls[1].witness.options[0].value_attribute.has_value());
    EXPECT(decoded.frames[0].controls[1].witness.options[0].value_attribute->is_empty());
    EXPECT(!decoded.frames[0].controls[1].witness.options[1].value_attribute.has_value());
}

TEST_CASE(form_state_page_reply_rejects_unsupported_partial_and_over_limit_candidates)
{
    auto make_reply = [] {
        return FormStructureObservation::FormStatePageReply {
            .session_window_id = 22,
            .session_scope_id = 5,
            .session_tab_id = 7,
            .host_generation = 9,
            .operation_nonce = 12,
            .source_page_id = Web::PageId { 11 },
            .frames = { { .identity = identity(Web::PageId { 11 }, 1, 0), .status = FormStructureObservation::Status::Complete, .visited_node_count = 2 } },
        };
    };
    auto reply = make_reply();
    reply.frames[0].status = FormStructureObservation::Status::Unsupported;
    reply.frames[0].unsupported_reason = FormStructureObservation::UnsupportedReason::SensitiveAutocomplete;
    EXPECT(!FormStructureObservation::validate_form_state_page_reply(reply, {}).is_error());

    reply = make_reply();
    auto radio = shared_text_control(0, 1);
    radio.kind = FormControlKind::Radio;
    radio.element.input_type = Utf16String::from_utf8("radio"sv);
    radio.element.name_attribute = Utf16String::from_utf8("group"sv);
    radio.radio_group_first_member_tree_order_index = 0;
    radio.radio_group_member_count = 2;
    auto second = radio;
    second.tree_order_index = 1;
    second.element.child_node_path = { 2 };
    reply.frames[0].visited_node_count = 3;
    reply.frames[0].controls = {
        { .witness = radio, .disposition = FormStructureObservation::StateDisposition::SavedField, .state = FormStructureObservation::CapturedFieldState { .checked = true } },
        { .witness = second },
    };
    EXPECT(FormStructureObservation::validate_form_state_page_reply(reply, {}).is_error());

    reply = make_reply();
    auto text = shared_text_control(0, 1);
    reply.frames[0].visited_node_count = 2;
    reply.frames[0].controls = { { .witness = move(text), .disposition = FormStructureObservation::StateDisposition::SavedField, .state = FormStructureObservation::CapturedFieldState { .value = Utf16String::from_utf8("oversize"sv) } } };
    FormStructureObservation::Limits limits;
    limits.max_value_code_units = 4;
    limits.max_total_value_code_units = 4;
    EXPECT(FormStructureObservation::validate_form_state_page_reply(reply, limits).is_error());
}

TEST_CASE(structural_page_request_and_reply_reject_duplicate_stale_and_over_limit_data)
{
    auto first = identity(Web::PageId { 11 }, 1, 0);
    auto second = identity(Web::PageId { 11 }, 2, 1);
    FormStructureObservation::StructuralPageRequest request {
        .session_window_id = 22,
        .session_scope_id = 5,
        .session_tab_id = 7,
        .host_generation = 9,
        .operation_nonce = 12,
        .source_page_id = Web::PageId { 11 },
        .total_visited_node_budget = 5,
        .frames = { { .identity = first, .max_visited_node_count = 2 }, { .identity = second, .max_visited_node_count = 3 } },
    };
    EXPECT(!FormStructureObservation::validate_structural_page_request(request, {}).is_error());
    request.frames[1].identity.navigable_id = request.frames[0].identity.navigable_id;
    EXPECT(FormStructureObservation::validate_structural_page_request(request, {}).is_error());
    request.frames[1].identity = second;
    request.total_visited_node_budget = 6;
    EXPECT(FormStructureObservation::validate_structural_page_request(request, {}).is_error());

    FormStructureObservation::StructuralPageReply reply {
        .session_window_id = 22,
        .session_scope_id = 5,
        .session_tab_id = 7,
        .host_generation = 9,
        .operation_nonce = 12,
        .source_page_id = Web::PageId { 11 },
        .frames = { { .identity = first, .status = FormStructureObservation::Status::Complete, .visited_node_count = 2, .controls = { shared_text_control(0, 1) } } },
    };
    EXPECT(!FormStructureObservation::validate_structural_page_reply(reply, {}).is_error());
    reply.frames[0].controls[0].element.autocomplete_attribute = Utf16String::from_utf8("section-a CC-HONORIFIC-PREFIX"sv);
    EXPECT(FormStructureObservation::validate_structural_page_reply(reply, {}).is_error());
    reply.frames[0].controls[0].element.autocomplete_attribute = Utf16String::from_utf8("off"sv);
    EXPECT(!FormStructureObservation::validate_structural_page_reply(reply, {}).is_error());
    reply.frames.append({
        .identity = second,
        .status = FormStructureObservation::Status::Complete,
        .visited_node_count = 1,
        .controls = { shared_text_control(0, 1) },
    });
    auto aggregate_limits = FormStructureObservation::Limits {};
    aggregate_limits.max_total_controls = 2;
    EXPECT(!FormStructureObservation::validate_structural_page_reply(reply, aggregate_limits).is_error());
    aggregate_limits.max_total_controls = 1;
    EXPECT(FormStructureObservation::validate_structural_page_reply(reply, aggregate_limits).is_error());
    reply.frames.remove(1);
    auto duplicate_frame = reply.frames[0];
    duplicate_frame.identity.traversal_ordinal = 1;
    duplicate_frame.identity.document_id = reply.frames[0].identity.document_id;
    reply.frames.append(move(duplicate_frame));
    EXPECT(FormStructureObservation::validate_structural_page_reply(reply, {}).is_error());
    reply.frames.remove(1);
    reply.frames[0].controls.append(shared_text_control(1, 2));
    auto limits = FormStructureObservation::Limits {};
    limits.max_controls_per_frame = 1;
    EXPECT(FormStructureObservation::validate_structural_page_reply(reply, limits).is_error());
    reply.frames[0].controls.remove(1);
    reply.frames[0].identity.page_id = Web::PageId { 12 };
    EXPECT(FormStructureObservation::validate_structural_page_reply(reply, {}).is_error());
}

TEST_CASE(shared_autocomplete_policy_matches_honorific_tokens_case_insensitively)
{
    auto prefix_tokens = Utf16String::from_utf8("section-a CC-HONORIFIC-PREFIX"sv);
    auto suffix_tokens = Utf16String::from_utf8("billing cc-honorific-suffix"sv);
    auto longer_token = Utf16String::from_utf8("cc-honorific-prefixish"sv);
    EXPECT(FormStructureObservation::has_sensitive_autocomplete_token(prefix_tokens.utf16_view()));
    EXPECT(FormStructureObservation::has_sensitive_autocomplete_token(suffix_tokens.utf16_view()));
    EXPECT(!FormStructureObservation::has_sensitive_autocomplete_token(longer_token.utf16_view()));
}

TEST_CASE(structural_identity_preflights_origin_serialization_size)
{
    auto expect_exact_bound = [](URL::Origin origin) {
        auto frame_identity = identity(Web::PageId { 11 }, 1, 0, move(origin));
        auto serialized_origin = frame_identity.document_origin.serialize();
        auto limits = FormStructureObservation::Limits {};
        limits.max_origin_bytes = serialized_origin.bytes().size();
        auto request = FormStructureObservation::StructuralPageRequest {
            .session_window_id = 22,
            .session_scope_id = 5,
            .session_tab_id = 7,
            .host_generation = 9,
            .operation_nonce = 12,
            .source_page_id = Web::PageId { 11 },
            .total_visited_node_budget = 1,
            .frames = { { .identity = frame_identity, .max_visited_node_count = 1 } },
        };
        EXPECT(!FormStructureObservation::validate_structural_page_request(request, limits).is_error());
        --limits.max_origin_bytes;
        EXPECT(FormStructureObservation::validate_structural_page_request(request, limits).is_error());
    };

    URL::Host ipv4_host { URL::Host::VariantType { AK::IPv4Address { 127, 0, 0, 1 } } };
    expect_exact_bound(URL::Origin { Optional<String> { "http"_string }, ipv4_host, {} });

    auto ipv6_host = [](Array<u16, 8> pieces) {
        return URL::Host { URL::Host::VariantType { AK::IPv6Address { pieces } } };
    };
    expect_exact_bound(URL::Origin::create_opaque());
    expect_exact_bound(URL::Origin { Optional<String> { "https"_string }, ipv6_host({ 0, 0, 0, 0, 0, 0, 0, 0 }), {} });
    expect_exact_bound(URL::Origin { Optional<String> { "https"_string }, ipv6_host({ 1, 0, 0, 2, 3, 4, 5, 6 }), {} }); // Middle compression.
    expect_exact_bound(URL::Origin { Optional<String> { "https"_string }, ipv6_host({ 1, 2, 3, 4, 5, 0, 0, 0 }), {} }); // Trailing compression.
    expect_exact_bound(URL::Origin { Optional<String> { "https"_string }, ipv6_host({ 0, 0, 1, 2, 0, 0, 3, 4 }), {} }); // Equal runs select the first.
    expect_exact_bound(URL::Origin { Optional<String> { "https"_string }, ipv6_host({ 1, 2, 3, 0, 4, 5, 6, 7 }), {} }); // A single zero is not compressed.

    URL::Host named_host { "x"_string };
    expect_exact_bound(URL::Origin { Optional<String> { "https"_string }, named_host, Optional<u16> { 7 } });

    URL::Host long_host { MUST(String::repeated('x', 93)) };
    expect_exact_bound(URL::Origin { Optional<String> { "https"_string }, long_host, {} });
}

TEST_CASE(form_activity_aggregator_distinguishes_complete_clean_dirty_and_protected)
{
    auto expected_pages = activity_expected_pages();
    auto expected_inventory = Vector<FormStructureObservation::FrameIdentity> {
        expected_pages[0].frames[0].identity,
        expected_pages[1].frames[0].identity,
        expected_pages[0].frames[1].identity,
    };
    auto reply_for = [&](Web::PageId page, Vector<FormStructureObservation::ActivityFrameResult> frames) {
        return FormStructureObservation::ActivityPageReply {
            .session_window_id = 22,
            .session_scope_id = 5,
            .session_tab_id = 7,
            .host_generation = 9,
            .operation_nonce = 12,
            .source_page_id = page,
            .frames = move(frames),
        };
    };

    auto clean = MUST(FormActivityObservationCollector::create(activity_operation(), expected_pages));
    MUST(clean.accept_page_reply(reply_for(Web::PageId { 12 }, { activity_result(expected_inventory[1]) })));
    MUST(clean.accept_page_reply(reply_for(Web::PageId { 11 }, { activity_result(expected_inventory[0]), activity_result(expected_inventory[2]) })));
    auto clean_result = MUST(clean.finish(expected_inventory));
    EXPECT_EQ(clean_result.status, FormStructureObservation::ActivityAggregate::Status::Protected);

    auto dirty = MUST(FormActivityObservationCollector::create(activity_operation(), expected_pages));
    MUST(dirty.accept_page_reply(reply_for(Web::PageId { 11 }, { activity_result(expected_inventory[0], true), activity_result(expected_inventory[2]) })));
    MUST(dirty.accept_page_reply(reply_for(Web::PageId { 12 }, { activity_result(expected_inventory[1]) })));
    auto dirty_result = MUST(dirty.finish(expected_inventory));
    EXPECT_EQ(dirty_result.status, FormStructureObservation::ActivityAggregate::Status::CompleteDirty);

    auto protected_result = MUST(FormActivityObservationCollector::create(activity_operation(), expected_pages));
    auto unsupported = activity_result(expected_inventory[0]);
    unsupported.status = FormStructureObservation::Status::Unsupported;
    unsupported.unsupported_reason = FormStructureObservation::UnsupportedReason::PasswordControl;
    MUST(protected_result.accept_page_reply(reply_for(Web::PageId { 11 }, { move(unsupported), activity_result(expected_inventory[2]) })));
    MUST(protected_result.accept_page_reply(reply_for(Web::PageId { 12 }, { activity_result(expected_inventory[1]) })));
    auto protected_aggregate = MUST(protected_result.finish(expected_inventory));
    EXPECT_EQ(protected_aggregate.status, FormStructureObservation::ActivityAggregate::Status::Protected);
}

TEST_CASE(form_activity_clean_requires_one_source_page_without_a_shared_epoch)
{
    auto all_pages = activity_expected_pages();
    auto identity_a = all_pages[0].frames[0].identity;
    Vector<FormStructureObservation::ActivityExpectedPage> one_page {
        { .page_id = Web::PageId { 11 }, .frames = { { .identity = identity_a, .max_visited_node_count = 2 } } },
    };
    auto operation = activity_operation();
    operation.total_visited_node_budget = 2;
    auto collector = MUST(FormActivityObservationCollector::create(operation, move(one_page)));
    MUST(collector.accept_page_reply({
        .session_window_id = 22,
        .session_scope_id = 5,
        .session_tab_id = 7,
        .host_generation = 9,
        .operation_nonce = 12,
        .source_page_id = Web::PageId { 11 },
        .frames = { activity_result(identity_a) },
    }));
    auto clean = MUST(collector.finish({ identity_a }));
    EXPECT_EQ(clean.status, FormStructureObservation::ActivityAggregate::Status::CompleteClean);
}

TEST_CASE(form_activity_replay_stale_partition_or_changed_inventory_fails_closed)
{
    auto expected_pages = activity_expected_pages();
    auto inventory = Vector<FormStructureObservation::FrameIdentity> {
        expected_pages[0].frames[0].identity,
        expected_pages[1].frames[0].identity,
        expected_pages[0].frames[1].identity,
    };
    auto make_reply = [&](u64 nonce, Web::PageId page, Vector<FormStructureObservation::ActivityFrameResult> frames) {
        return FormStructureObservation::ActivityPageReply {
            .session_window_id = 22,
            .session_scope_id = 5,
            .session_tab_id = 7,
            .host_generation = 9,
            .operation_nonce = nonce,
            .source_page_id = page,
            .frames = move(frames),
        };
    };

    auto stale = MUST(FormActivityObservationCollector::create(activity_operation(), expected_pages));
    EXPECT(stale.accept_page_reply(make_reply(11, Web::PageId { 12 }, { activity_result(inventory[1]) })).is_error());
    EXPECT(stale.is_terminal());

    auto changed = MUST(FormActivityObservationCollector::create(activity_operation(), expected_pages));
    MUST(changed.accept_page_reply(make_reply(12, Web::PageId { 12 }, { activity_result(inventory[1]) })));
    MUST(changed.accept_page_reply(make_reply(12, Web::PageId { 11 }, { activity_result(inventory[0]), activity_result(inventory[2]) })));
    auto changed_inventory = inventory;
    changed_inventory[2].document_url = parse_url("https://example.test/changed"sv);
    EXPECT(changed.finish(changed_inventory).is_error());

    auto invalid = MUST(FormActivityObservationCollector::create(activity_operation(), expected_pages));
    auto dirty_unsupported = activity_result(inventory[0], true);
    dirty_unsupported.status = FormStructureObservation::Status::Unsupported;
    dirty_unsupported.unsupported_reason = FormStructureObservation::UnsupportedReason::FileControl;
    EXPECT(invalid.accept_page_reply(make_reply(12, Web::PageId { 11 }, { move(dirty_unsupported), activity_result(inventory[2]) })).is_error());
    EXPECT(invalid.is_terminal());
}

TEST_CASE(ipc_round_trip_preserves_native_opaque_origin_identity)
{
    auto origin_a = URL::Origin::create_opaque();
    auto origin_b = URL::Origin::create_opaque();

    // Keep the native Origin codec covered independently of the enclosing message layout. This
    // distinguishes a codec regression from a DTO field-order or bounded-decoder issue.
    {
        IPC::MessageBuffer origin_message;
        IPC::Encoder origin_encoder { origin_message };
        MUST(origin_encoder.encode(origin_a));
        Queue<IPC::Attachment> origin_attachments;
        FixedMemoryStream origin_stream { origin_message.data().span() };
        IPC::Decoder origin_decoder { origin_stream, origin_attachments };
        auto decoded_origin = MUST(origin_decoder.decode<URL::Origin>());
        EXPECT_EQ(decoded_origin, origin_a);
    }

    auto document_a = identity(Web::PageId { 11 }, 1, 0, origin_a);
    auto document_b = identity(Web::PageId { 12 }, 2, 1, origin_b);
    auto observed_frame = frame(document_a);
    observed_frame.controls.append({
        .tree_order_index = 1,
        .kind = FormStructureObservation::Kind::SelectSelection,
        .child_node_path = { 2 },
        .local_name = "select"_utf16_fly_string,
        .options = { { .child_node_path = { 0 }, .value_attribute = "choice"_utf16 } },
    });
    FormStructureObservation::PageReply reply {
        .session_scope_id = 5,
        .session_tab_id = 7,
        .host_generation = 9,
        .operation_nonce = 12,
        .source_page_id = Web::PageId { 11 },
        .frames = { move(observed_frame) },
    };

    IPC::MessageBuffer message;
    IPC::Encoder encoder { message };
    MUST(encoder.encode(reply));
    Queue<IPC::Attachment> attachments;
    FixedMemoryStream stream { message.data().span() };
    IPC::Decoder decoder { stream, attachments };
    auto decoded = MUST(decoder.decode<FormStructureObservation::PageReply>());
    EXPECT_EQ(decoded.frames[0].identity.document_origin, origin_a);
    EXPECT(!(decoded.frames[0].identity.document_origin == origin_b));
    EXPECT_EQ(decoded.frames[0].identity.document_url, document_a.document_url);
    ASSERT(decoded.frames[0].controls.size() == 1);
    ASSERT(decoded.frames[0].controls[0].options.size() == 1);
    EXPECT_EQ(decoded.frames[0].controls[0].options[0].value_attribute, Optional<Utf16String> { "choice"_utf16 });
}

TEST_CASE(oversized_frame_count_is_rejected_before_vector_allocation)
{
    IPC::MessageBuffer message;
    IPC::Encoder encoder { message };
    MUST(encoder.encode(static_cast<i64>(7)));
    MUST(encoder.encode(static_cast<u64>(5)));
    MUST(encoder.encode(static_cast<u64>(9)));
    MUST(encoder.encode(static_cast<u64>(12)));
    MUST(encoder.encode(Web::PageId { 11 }));
    MUST(encoder.encode_size(4097));

    Queue<IPC::Attachment> attachments;
    FixedMemoryStream stream { message.data().span() };
    IPC::Decoder decoder { stream, attachments };
    EXPECT(decoder.decode<FormStructureObservation::PageReply>().is_error());
}

TEST_CASE(capture_request_oversized_page_and_frame_counts_fail_before_allocation)
{
    auto make_message = [](size_t page_count, size_t frame_count) {
        IPC::MessageBuffer message;
        IPC::Encoder encoder { message };
        MUST(encoder.encode(static_cast<i64>(7)));
        MUST(encoder.encode(static_cast<u64>(5)));
        MUST(encoder.encode(static_cast<u64>(9)));
        MUST(encoder.encode(static_cast<u64>(12)));
        MUST(encoder.encode(static_cast<size_t>(100)));
        MUST(encoder.encode_size(page_count));
        if (page_count > 0) {
            MUST(encoder.encode(Web::PageId { 11 }));
            MUST(encoder.encode_size(frame_count));
        }
        return message;
    };

    {
        auto message = make_message(4097, 1);
        Queue<IPC::Attachment> attachments;
        FixedMemoryStream stream { message.data().span() };
        IPC::Decoder decoder { stream, attachments };
        EXPECT(decoder.decode<FormStructureObservation::CaptureRequest>().is_error());
    }
    {
        auto message = make_message(1, 4097);
        Queue<IPC::Attachment> attachments;
        FixedMemoryStream stream { message.data().span() };
        IPC::Decoder decoder { stream, attachments };
        EXPECT(decoder.decode<FormStructureObservation::CaptureRequest>().is_error());
    }

    {
        IPC::MessageBuffer message;
        IPC::Encoder encoder { message };
        auto frame_identity = identity(Web::PageId { 11 }, 1, 0);
        MUST(encoder.encode(static_cast<i64>(7)));
        MUST(encoder.encode(static_cast<u64>(5)));
        MUST(encoder.encode(static_cast<u64>(9)));
        MUST(encoder.encode(static_cast<u64>(12)));
        MUST(encoder.encode(static_cast<size_t>(100)));
        MUST(encoder.encode_size(1));
        MUST(encoder.encode(Web::PageId { 11 }));
        MUST(encoder.encode_size(1));
        MUST(encoder.encode(frame_identity.page_id));
        MUST(encoder.encode(frame_identity.navigable_id));
        MUST(encoder.encode(frame_identity.document_id));
        MUST(encoder.encode(frame_identity.history_entry_identity.document_state_id));
        MUST(encoder.encode(frame_identity.history_entry_identity.navigation_api_id));
        MUST(encoder.encode(frame_identity.document_url));
        MUST(encoder.encode(frame_identity.document_origin));
        MUST(encoder.encode(frame_identity.traversal_ordinal));
        MUST(encoder.encode(static_cast<size_t>(-1)));
        Queue<IPC::Attachment> attachments;
        FixedMemoryStream stream { message.data().span() };
        IPC::Decoder decoder { stream, attachments };
        EXPECT(decoder.decode<FormStructureObservation::CaptureRequest>().is_error());
    }
}

TEST_CASE(oversized_navigation_api_id_is_rejected_before_string_allocation)
{
    IPC::MessageBuffer message;
    IPC::Encoder encoder { message };
    MUST(encoder.encode(static_cast<i64>(7)));
    MUST(encoder.encode(static_cast<u64>(5)));
    MUST(encoder.encode(static_cast<u64>(9)));
    MUST(encoder.encode(static_cast<u64>(12)));
    MUST(encoder.encode(Web::PageId { 11 }));
    MUST(encoder.encode_size(1));

    MUST(encoder.encode(Web::PageId { 11 }));
    MUST(encoder.encode(Web::HTML::CrossProcessId { .namespace_id = 1, .local_id = 1 }));
    MUST(encoder.encode(Web::HTML::CrossProcessId { .namespace_id = 2, .local_id = 101 }));
    MUST(encoder.encode(Web::HTML::CrossProcessId { .namespace_id = 3, .local_id = 201 }));
    MUST(encoder.encode(true));
    MUST(encoder.encode_size(FormStructureObservation::Limits {}.max_total_string_code_units + 1));
    // The hostile string body is intentionally omitted: the decoder must reject its declared
    // length before it attempts allocation or reads any body bytes.

    Queue<IPC::Attachment> attachments;
    FixedMemoryStream stream { message.data().span() };
    IPC::Decoder decoder { stream, attachments };
    EXPECT(decoder.decode<FormStructureObservation::PageReply>().is_error());
}
