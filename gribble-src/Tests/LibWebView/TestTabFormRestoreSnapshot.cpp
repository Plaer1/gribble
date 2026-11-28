/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <LibTest/TestCase.h>
#include <LibURL/Parser.h>
#include <LibWebView/TabFormRestoreSnapshot.h>

using namespace WebView;

static Utf16String utf16(StringView value) { return Utf16String::from_utf8(value); }

static TabFormRestoreSnapshot::FrameIdentity root_frame_identity()
{
    return {
        .navigable_id = { 1, 10 },
        .document_id = { 1, 20 },
        .frame_path = {},
        .document_url = URL::Parser::basic_parse("https://example.test/form"sv).release_value(),
        .document_origin = URL::Origin::create_opaque(),
    };
}

static TabFormRestoreSnapshot::Field text_field(size_t order, Vector<u32> path, String value = {})
{
    return {
        .tree_order_index = order,
        .kind = TabFormRestoreSnapshot::ControlKind::TextInput,
        .element = {
            .child_node_path = move(path),
            .namespace_uri = utf16("http://www.w3.org/1999/xhtml"sv),
            .local_name = utf16("input"sv),
            .id_attribute = {},
            .name_attribute = utf16("query"sv),
            .input_type = utf16("text"sv),
        },
        .value = Utf16String::from_utf8(value.bytes_as_string_view()),
    };
}

static TabFormRestoreSnapshot::Field radio_field(size_t order, Vector<u32> path, bool checked)
{
    return {
        .tree_order_index = order,
        .kind = TabFormRestoreSnapshot::ControlKind::Radio,
        .element = {
            .child_node_path = move(path),
            .namespace_uri = utf16("http://www.w3.org/1999/xhtml"sv),
            .local_name = utf16("input"sv),
            .name_attribute = utf16("choice"sv),
            .input_type = utf16("radio"sv),
        },
        .checked = checked,
    };
}

static TabFormRestoreSnapshot make_valid_snapshot()
{
    TabFormRestoreSnapshot snapshot;
    snapshot.session_tab_id = 4;
    snapshot.host_generation = 7;
    snapshot.capture_nonce = 9;
    snapshot.history_entry_identity = { .document_state_id = { 1, 30 }, .navigation_api_id = "entry"_utf16 };
    TabFormRestoreSnapshot::Frame frame {
        .identity = root_frame_identity(),
        .fields = {},
        .unsupported_controls = {},
    };
    frame.fields.append(text_field(2, { 0, 1 }, "draft"_string));
    frame.fields.append({
        .tree_order_index = 5,
        .kind = TabFormRestoreSnapshot::ControlKind::SelectOne,
        .element = {
            .child_node_path = { 0, 4 },
            .namespace_uri = utf16("http://www.w3.org/1999/xhtml"sv),
            .local_name = utf16("select"sv),
            .id_attribute = {},
            .name_attribute = utf16("country"sv),
            .input_type = {},
        },
        .value = {},
        .checked = false,
        .indeterminate = false,
        .options = {
            { .child_node_path = { 0 }, .id_attribute = {}, .value_attribute = utf16("us"sv), .label_attribute = utf16("United States"sv) },
            { .child_node_path = { 1 }, .id_attribute = {}, .value_attribute = utf16("ca"sv), .label_attribute = utf16("Canada"sv) },
        },
        .selected_option_indexes = { 1 },
    });
    for (auto const& field : frame.fields) {
        frame.control_roster.append({
            .structure = {
                .tree_order_index = field.tree_order_index,
                .kind = field.kind,
                .element = field.element,
                .options = field.options,
                .radio_group_first_member_tree_order_index = {},
                .radio_group_member_count = 0,
            },
            .state_disposition = TabFormRestoreSnapshot::StateDisposition::SavedField,
        });
    }
    frame.control_roster_complete = true;
    snapshot.frames.append(move(frame));
    return snapshot;
}

static TabFormRestoreSnapshot::Authority authority_for(TabFormRestoreSnapshot const& snapshot)
{
    return {
        .session_tab_id = snapshot.session_tab_id,
        .host_generation = snapshot.host_generation,
        .capture_nonce = snapshot.capture_nonce,
        .history_entry_identity = snapshot.history_entry_identity,
        .frames = { snapshot.frames[0].identity },
    };
}

static Web::HTML::FormStructureObservation::FormStatePageReply root_form_reply()
{
    using Observation = Web::HTML::FormStructureObservation;
    auto url = URL::Parser::basic_parse("https://example.test/form"sv).release_value();
    Web::HTML::FormControlWitness witness {
        .tree_order_index = 0,
        .kind = Web::HTML::FormControlKind::TextInput,
        .element = {
            .child_node_path = { 0 },
            .namespace_uri = utf16("http://www.w3.org/1999/xhtml"sv),
            .local_name = utf16("input"sv),
            .id_attribute = {},
            .name_attribute = utf16("query"sv),
            .input_type = utf16("text"sv),
            .autocomplete_attribute = {},
            .multiple_attribute = false,
        },
        .options = {},
        .radio_group_first_member_tree_order_index = {},
        .radio_group_member_count = 0,
    };
    return {
        .session_window_id = 3,
        .session_scope_id = 17,
        .session_tab_id = 4,
        .host_generation = 7,
        .operation_nonce = 9,
        .source_page_id = Web::PageId { 55 },
        .frames = { {
            .identity = {
                .page_id = Web::PageId { 55 },
                .navigable_id = { 1, 10 },
                .document_id = { 1, 20 },
                .history_entry_identity = { .document_state_id = { 1, 30 }, .navigation_api_id = "entry"_utf16 },
                .document_url = move(url),
                .document_origin = URL::Origin::create_opaque(),
                .traversal_ordinal = 0,
            },
            .status = Observation::Status::Complete,
            .unsupported_reason = Observation::UnsupportedReason::None,
            .visited_node_count = 2,
            .controls = { {
                .witness = move(witness),
                .disposition = Observation::StateDisposition::SavedField,
                .state = Observation::CapturedFieldState { .value = utf16("draft"sv) },
            } },
        } },
    };
}

static RootFormSnapshotContext root_form_context(Web::HTML::FormStructureObservation::FormStatePageReply const& reply)
{
    auto const& identity = reply.frames[0].identity;
    TabFormRestoreSnapshot::FrameIdentity root {
        .navigable_id = identity.navigable_id,
        .document_id = identity.document_id,
        .frame_path = {},
        .document_url = identity.document_url,
        .document_origin = identity.document_origin,
    };
    return {
        .session_window_id = reply.session_window_id,
        .session_scope_id = reply.session_scope_id,
        .source_page_id = reply.source_page_id,
        .authority = {
            .session_tab_id = reply.session_tab_id,
            .host_generation = reply.host_generation,
            .capture_nonce = reply.operation_nonce,
            .history_entry_identity = identity.history_entry_identity,
            .frames = { root },
        },
        .root_frame = move(root),
        .root_traversal_ordinal = 0,
    };
}

TEST_CASE(root_form_adapter_converts_only_an_exact_single_root_reply)
{
    auto reply = root_form_reply();
    auto context = root_form_context(reply);
    auto candidate = adapt_root_form_state_reply(reply, context);
    EXPECT(!candidate.is_error());
    if (candidate.is_error())
        return;
    EXPECT(!candidate.value().validate(context.authority).is_error());
    EXPECT(candidate.value().frames.size() == 1);
    EXPECT(candidate.value().frames[0].identity.frame_path.is_empty());
    EXPECT(candidate.value().frames[0].fields.size() == 1);
    EXPECT(candidate.value().frames[0].fields[0].value == utf16("draft"sv));
}

TEST_CASE(root_form_adapter_rejects_subframes_and_stale_or_unsupported_identity)
{
    auto reply = root_form_reply();
    auto context = root_form_context(reply);
    auto child = reply.frames[0];
    child.identity.navigable_id.local_id++;
    child.identity.document_id.local_id++;
    child.identity.traversal_ordinal = 1;
    reply.frames.append(move(child));
    EXPECT(adapt_root_form_state_reply(reply, context).is_error());

    reply = root_form_reply();
    context = root_form_context(reply);
    reply.frames[0].identity.document_id.local_id++;
    EXPECT(adapt_root_form_state_reply(reply, context).is_error());

    reply = root_form_reply();
    context = root_form_context(reply);
    reply.frames[0].unsupported_reason = Web::HTML::FormStructureObservation::UnsupportedReason::SensitiveAutocomplete;
    EXPECT(adapt_root_form_state_reply(reply, context).is_error());
}

TEST_CASE(root_form_adapter_rejects_foreign_operation_and_partial_values)
{
    auto reply = root_form_reply();
    auto context = root_form_context(reply);
    reply.session_window_id++;
    EXPECT(adapt_root_form_state_reply(reply, context).is_error());

    reply = root_form_reply();
    context = root_form_context(reply);
    reply.session_scope_id++;
    EXPECT(adapt_root_form_state_reply(reply, context).is_error());

    reply = root_form_reply();
    context = root_form_context(reply);
    reply.frames[0].controls[0].state->value = {};
    EXPECT(adapt_root_form_state_reply(reply, context).is_error());

    reply = root_form_reply();
    context = root_form_context(reply);
    context.root_traversal_ordinal = 1;
    EXPECT(adapt_root_form_state_reply(reply, context).is_error());
}

TEST_CASE(root_form_adapter_preflights_oversized_rosters_and_nested_payloads)
{
    using Observation = Web::HTML::FormStructureObservation;
    auto reply = root_form_reply();
    auto context = root_form_context(reply);
    auto witness = reply.frames[0].controls[0].witness;
    for (size_t index = 0; index < Observation::Limits {}.max_controls_per_frame + 1; ++index) {
        reply.frames[0].controls.append({
            .witness = witness,
            .disposition = Observation::StateDisposition::DefaultState,
            .state = {},
        });
    }
    EXPECT(adapt_root_form_state_reply(reply, context).is_error());

    reply = root_form_reply();
    context = root_form_context(reply);
    Vector<char16_t> oversized_value;
    oversized_value.resize(Observation::Limits {}.max_value_code_units + 1);
    reply.frames[0].controls[0].state->value = Utf16String::from_utf16(Utf16View { oversized_value.data(), oversized_value.size() });
    EXPECT(adapt_root_form_state_reply(reply, context).is_error());

    reply = root_form_reply();
    context = root_form_context(reply);
    reply.frames[0].controls[0].state->selected_option_indexes.resize(Observation::Limits {}.max_options_per_select + 1);
    EXPECT(adapt_root_form_state_reply(reply, context).is_error());

    reply = root_form_reply();
    context = root_form_context(reply);
    Vector<char16_t> oversized_attribute;
    oversized_attribute.resize(Observation::Limits {}.max_total_string_code_units + 1);
    reply.frames[0].controls[0].witness.element.id_attribute = Utf16String::from_utf16(Utf16View { oversized_attribute.data(), oversized_attribute.size() });
    EXPECT(adapt_root_form_state_reply(reply, context).is_error());
}

TEST_CASE(form_restore_snapshot_accepts_bounded_exact_in_memory_contract)
{
    auto snapshot = make_valid_snapshot();
    auto authority = authority_for(snapshot);
    EXPECT(!snapshot.validate(authority).is_error());
}

TEST_CASE(form_restore_snapshot_rejects_operation_or_history_mismatch)
{
    auto snapshot = make_valid_snapshot();
    auto authority = authority_for(snapshot);
    ++authority.capture_nonce;
    EXPECT(snapshot.validate(authority).is_error());

    authority = authority_for(snapshot);
    authority.history_entry_identity.document_state_id.local_id++;
    EXPECT(snapshot.validate(authority).is_error());
}

TEST_CASE(form_restore_snapshot_rejects_missing_reordered_or_duplicate_frames_and_fields)
{
    auto snapshot = make_valid_snapshot();
    auto authority = authority_for(snapshot);
    authority.frames.append({
        .navigable_id = { 1, 11 },
        .document_id = { 1, 21 },
        .frame_path = { 0 },
        .document_url = URL::Parser::basic_parse("https://child.example.test/"sv).release_value(),
        .document_origin = URL::Origin::create_opaque(),
    });
    EXPECT(snapshot.validate(authority).is_error());

    auto child = authority.frames.last();
    snapshot.frames.append({ .identity = child, .control_roster_complete = true, .fields = {}, .unsupported_controls = {} });
    EXPECT(!snapshot.validate(authority).is_error());

    swap(snapshot.frames[0], snapshot.frames[1]);
    EXPECT(snapshot.validate(authority).is_error());
    swap(snapshot.frames[0], snapshot.frames[1]);

    auto duplicate = snapshot.frames[0].fields[0];
    duplicate.tree_order_index = 3;
    snapshot.frames[0].fields.insert(1, move(duplicate));
    EXPECT(snapshot.validate(authority).is_error());

    snapshot.frames[0].fields.remove(1);
    swap(snapshot.frames[0].fields[0], snapshot.frames[0].fields[1]);
    EXPECT(snapshot.validate(authority).is_error());
}

TEST_CASE(form_restore_snapshot_rejects_missing_target_and_control_type_mismatch)
{
    auto snapshot = make_valid_snapshot();
    auto authority = authority_for(snapshot);
    authority.frames[0].document_id.local_id++;
    EXPECT(snapshot.validate(authority).is_error());

    authority = authority_for(snapshot);
    snapshot.frames[0].fields[0].element.input_type = utf16("password"sv);
    EXPECT(snapshot.validate(authority).is_error());

    snapshot = make_valid_snapshot();
    snapshot.frames[0].fields[1].element.multiple_attribute = true;
    EXPECT(snapshot.validate(authority_for(snapshot)).is_error());
}

TEST_CASE(form_restore_snapshot_requires_explicit_field_disposition_for_each_control)
{
    auto snapshot = make_valid_snapshot();
    auto authority = authority_for(snapshot);
    snapshot.frames[0].fields.remove(0);
    EXPECT(snapshot.validate(authority).is_error());

    snapshot.frames[0].control_roster[0].state_disposition = TabFormRestoreSnapshot::StateDisposition::DefaultState;
    EXPECT(!snapshot.validate(authority).is_error());

    snapshot.frames[0].fields.insert(0, text_field(2, { 0, 1 }, "draft"_string));
    EXPECT(snapshot.validate(authority).is_error());
}

TEST_CASE(form_restore_snapshot_requires_all_or_no_saved_radio_group_fields)
{
    auto snapshot = make_valid_snapshot();
    auto& frame = snapshot.frames[0];
    frame.fields.clear();
    frame.control_roster.clear();
    for (size_t index = 0; index < 2; ++index) {
        auto path = Vector<u32> { static_cast<u32>(index + 1) };
        auto field = radio_field(index, path, index == 0);
        frame.control_roster.append({
            .structure = {
                .tree_order_index = index,
                .kind = TabFormRestoreSnapshot::ControlKind::Radio,
                .element = field.element,
                .radio_group_first_member_tree_order_index = 0,
                .radio_group_member_count = 2,
            },
            .state_disposition = TabFormRestoreSnapshot::StateDisposition::SavedField,
        });
        frame.fields.append(move(field));
    }
    auto authority = authority_for(snapshot);
    EXPECT(!snapshot.validate(authority).is_error());
    frame.control_roster[0].structure.radio_group_first_member_tree_order_index = 1;
    frame.control_roster[1].structure.radio_group_first_member_tree_order_index = 1;
    EXPECT(snapshot.validate(authority).is_error());
    frame.control_roster[0].structure.radio_group_first_member_tree_order_index = 0;
    frame.control_roster[1].structure.radio_group_first_member_tree_order_index = 0;
    frame.fields.remove(1);
    EXPECT(snapshot.validate(authority).is_error());

    frame.fields.clear();
    frame.control_roster[0].state_disposition = TabFormRestoreSnapshot::StateDisposition::DefaultState;
    frame.control_roster[1].state_disposition = TabFormRestoreSnapshot::StateDisposition::DefaultState;
    EXPECT(!snapshot.validate(authority).is_error());

    frame.control_roster[0].state_disposition = TabFormRestoreSnapshot::StateDisposition::SavedField;
    EXPECT(snapshot.validate(authority).is_error());
}

TEST_CASE(form_restore_snapshot_rejects_sensitive_autocomplete_witnesses)
{
    for (auto autocomplete : { "section-login USERNAME"sv, "shipping CC-HONORIFIC-PREFIX"sv, "billing cc-honorific-suffix"sv }) {
        auto snapshot = make_valid_snapshot();
        auto& control = snapshot.frames[0].control_roster[0].structure;
        control.element.autocomplete_attribute = utf16(autocomplete);
        auto field = snapshot.frames[0].fields[0];
        field.element.autocomplete_attribute = control.element.autocomplete_attribute;
        snapshot.frames[0].fields[0] = move(field);
        EXPECT(snapshot.validate(authority_for(snapshot)).is_error());
    }
}

TEST_CASE(form_restore_snapshot_retains_the_observers_reviewed_text_input_types)
{
    static constexpr Array types { "text"sv, "search"sv, "tel"sv, "url"sv, "email"sv, "date"sv, "month"sv, "week"sv, "time"sv, "datetime-local"sv, "number"sv, "range"sv, "color"sv };
    for (auto type : types) {
        auto snapshot = make_valid_snapshot();
        auto value = utf16(type);
        snapshot.frames[0].control_roster[0].structure.element.input_type = value;
        snapshot.frames[0].fields[0].element.input_type = move(value);
        EXPECT(!snapshot.validate(authority_for(snapshot)).is_error());
    }
}

TEST_CASE(form_restore_snapshot_rejects_sensitive_controls_without_storing_values)
{
    for (auto reason : { TabFormRestoreSnapshot::UnsupportedControl::Password,
             TabFormRestoreSnapshot::UnsupportedControl::File,
             TabFormRestoreSnapshot::UnsupportedControl::SensitiveAutocomplete,
             TabFormRestoreSnapshot::UnsupportedControl::ContentEditable,
             TabFormRestoreSnapshot::UnsupportedControl::FormAssociatedCustomElement,
             TabFormRestoreSnapshot::UnsupportedControl::Unknown }) {
        auto snapshot = make_valid_snapshot();
        snapshot.frames[0].unsupported_controls.append(reason);
        EXPECT(snapshot.validate(authority_for(snapshot)).is_error());
    }
}

TEST_CASE(form_restore_snapshot_enforces_field_value_frame_and_locator_limits)
{
    auto snapshot = make_valid_snapshot();
    auto limits = TabFormRestoreSnapshot::Limits { .max_value_code_units = 2 };
    EXPECT(snapshot.validate(authority_for(snapshot), limits).is_error());

    snapshot = make_valid_snapshot();
    limits = {};
    limits.max_locator_depth = 1;
    EXPECT(snapshot.validate(authority_for(snapshot), limits).is_error());

    snapshot = make_valid_snapshot();
    limits = {};
    limits.max_fields = 1;
    EXPECT(snapshot.validate(authority_for(snapshot), limits).is_error());

    snapshot = make_valid_snapshot();
    limits = {};
    limits.max_frames = 0;
    EXPECT(snapshot.validate(authority_for(snapshot), limits).is_error());
}

TEST_CASE(form_restore_snapshot_enforces_per_frame_and_cross_frame_control_caps)
{
    auto snapshot = make_valid_snapshot(); // Exactly two controls in the root frame.
    auto limits = TabFormRestoreSnapshot::Limits {};
    limits.max_controls_per_frame = 2;
    limits.max_controls = 4;
    EXPECT(!snapshot.validate(authority_for(snapshot), limits).is_error());

    auto child_identity = TabFormRestoreSnapshot::FrameIdentity {
        .navigable_id = { 1, 11 },
        .document_id = { 1, 21 },
        .frame_path = { 0 },
        .document_url = URL::Parser::basic_parse("https://child.example.test/"sv).release_value(),
        .document_origin = URL::Origin::create_opaque(),
    };
    TabFormRestoreSnapshot::Frame child {
        .identity = child_identity,
        .fields = {},
        .unsupported_controls = {},
    };
    for (size_t index = 0; index < 2; ++index) {
        auto order = index;
        auto path = Vector<u32> { static_cast<u32>(index + 1) };
        child.control_roster.append({
            .structure = {
                .tree_order_index = order,
                .kind = TabFormRestoreSnapshot::ControlKind::TextInput,
                .element = {
                    .child_node_path = move(path),
                    .namespace_uri = utf16("http://www.w3.org/1999/xhtml"sv),
                    .local_name = utf16("input"sv),
                    .input_type = utf16("text"sv),
                },
            },
            .state_disposition = TabFormRestoreSnapshot::StateDisposition::DefaultState,
        });
    }
    child.control_roster_complete = true;
    snapshot.frames.append(move(child));
    auto authority = authority_for(snapshot);
    authority.frames.append(child_identity);

    // Two controls per frame is valid at the per-frame limit and four total
    // controls is valid at the independent cross-frame aggregate limit.
    EXPECT(!snapshot.validate(authority, limits).is_error());
    limits.max_controls = 3;
    EXPECT(snapshot.validate(authority, limits).is_error());

    // Three controls in one frame exceeds the per-frame cap even when the
    // aggregate cap has room for the entire snapshot.
    auto& child_frame = snapshot.frames[1];
    child_frame.control_roster.append({
        .structure = {
            .tree_order_index = 2,
            .kind = TabFormRestoreSnapshot::ControlKind::TextInput,
            .element = {
                .child_node_path = { 3 },
                .namespace_uri = utf16("http://www.w3.org/1999/xhtml"sv),
                .local_name = utf16("input"sv),
                .input_type = utf16("text"sv),
            },
        },
        .state_disposition = TabFormRestoreSnapshot::StateDisposition::DefaultState,
    });
    limits.max_controls = 10;
    EXPECT(snapshot.validate(authority, limits).is_error());
}
