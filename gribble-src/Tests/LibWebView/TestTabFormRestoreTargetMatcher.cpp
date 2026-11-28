/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <LibTest/TestCase.h>
#include <LibURL/Parser.h>
#include <LibWebView/TabFormRestoreTargetMatcher.h>

using namespace WebView;

static Utf16String utf16(StringView value) { return Utf16String::from_utf8(value); }

static TabFormRestoreSnapshot::FrameIdentity root_identity()
{
    return {
        .navigable_id = { 2, 10 },
        .document_id = { 2, 20 },
        .frame_path = {},
        .document_url = URL::Parser::basic_parse("https://restore.test/page"sv).release_value(),
        .document_origin = URL::Origin::create_opaque(),
    };
}

static TabFormRestoreSnapshot::ElementWitness input_element(u32 child_index, String type, Optional<String> name = {})
{
    return {
        .child_node_path = { child_index },
        .namespace_uri = utf16("http://www.w3.org/1999/xhtml"sv),
        .local_name = utf16("input"sv),
        .id_attribute = {},
        .name_attribute = name.has_value() ? Optional<Utf16String> { utf16(*name) } : Optional<Utf16String> {},
        .input_type = utf16(type),
    };
}

static TabFormRestoreSnapshot make_snapshot()
{
    TabFormRestoreSnapshot snapshot;
    snapshot.session_tab_id = 42;
    snapshot.host_generation = 5;
    snapshot.capture_nonce = 9;
    snapshot.history_entry_identity = { .document_state_id = { 2, 30 }, .navigation_api_id = "nav"_utf16 };
    TabFormRestoreSnapshot::Frame frame {
        .identity = root_identity(),
        .control_roster_complete = true,
        .control_roster = {
            {
                .structure = { .tree_order_index = 0, .kind = TabFormRestoreSnapshot::ControlKind::TextInput, .element = input_element(1, "text"_string, "query"_string) },
                .state_disposition = TabFormRestoreSnapshot::StateDisposition::SavedField,
            },
            {
                .structure = {
                    .tree_order_index = 1,
                    .kind = TabFormRestoreSnapshot::ControlKind::SelectOne,
                    .element = {
                        .child_node_path = { 3 },
                        .namespace_uri = utf16("http://www.w3.org/1999/xhtml"sv),
                        .local_name = utf16("select"sv),
                    },
                    .options = {
                        { .child_node_path = { 0 }, .value_attribute = utf16("a"sv), .label_attribute = utf16("Alpha"sv) },
                        { .child_node_path = { 2 }, .value_attribute = utf16("b"sv), .label_attribute = utf16("Beta"sv) },
                    },
                },
                .state_disposition = TabFormRestoreSnapshot::StateDisposition::SavedField,
            },
        },
        .fields = {
            {
                .tree_order_index = 0,
                .kind = TabFormRestoreSnapshot::ControlKind::TextInput,
                .element = input_element(1, "text"_string, "query"_string),
                .value = "draft"_utf16,
            },
            {
                .tree_order_index = 1,
                .kind = TabFormRestoreSnapshot::ControlKind::SelectOne,
                .element = {
                    .child_node_path = { 3 },
                    .namespace_uri = utf16("http://www.w3.org/1999/xhtml"sv),
                    .local_name = utf16("select"sv),
                },
                .options = {
                    { .child_node_path = { 0 }, .value_attribute = utf16("a"sv), .label_attribute = utf16("Alpha"sv) },
                    { .child_node_path = { 2 }, .value_attribute = utf16("b"sv), .label_attribute = utf16("Beta"sv) },
                },
                .selected_option_indexes = { 1 },
            },
        },
        .unsupported_controls = {},
    };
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

static TabFormRestoreDestinationTicket ticket_for(TabFormRestoreSnapshot const& snapshot)
{
    TabFormRestoreDestinationTicket ticket {
        .session_tab_id = snapshot.session_tab_id,
        .source_host_generation = snapshot.host_generation,
        .source_capture_nonce = snapshot.capture_nonce,
        .source_history_entry_identity = snapshot.history_entry_identity,
        .destination_host_generation = snapshot.host_generation + 3,
        .operation_nonce = snapshot.capture_nonce + 17,
        .destination_history_entry_identity = snapshot.history_entry_identity,
        .frame_mappings = {},
    };
    ticket.destination_history_entry_identity.document_state_id.local_id += 100;
    for (size_t index = 0; index < snapshot.frames.size(); ++index) {
        auto destination_identity = snapshot.frames[index].identity;
        destination_identity.navigable_id.local_id += 200;
        destination_identity.document_id.local_id += 300;
        ticket.frame_mappings.append({
            .source_frame_index = index,
            .source_identity = snapshot.frames[index].identity,
            .destination_identity = move(destination_identity),
        });
    }
    return ticket;
}

static TabFormRestoreSnapshot::TargetWitness target_for(TabFormRestoreSnapshot const& snapshot, TabFormRestoreDestinationTicket const& ticket)
{
    TabFormRestoreSnapshot::TargetWitness target;
    target.complete = true;
    target.session_tab_id = ticket.session_tab_id;
    target.destination_host_generation = ticket.destination_host_generation;
    target.operation_nonce = ticket.operation_nonce;
    target.destination_history_entry_identity = ticket.destination_history_entry_identity;
    for (size_t index = 0; index < snapshot.frames.size(); ++index) {
        auto const& frame = snapshot.frames[index];
        target.frames.append({
            .identity = ticket.frame_mappings[index].destination_identity,
            .control_roster_complete = true,
            .controls = {},
        });
        for (auto const& captured_control : frame.control_roster)
            target.frames.last().controls.append(captured_control.structure);
    }
    return target;
}

TEST_CASE(tab_form_restore_target_matcher_accepts_exact_roster)
{
    auto snapshot = make_snapshot();
    auto ticket = ticket_for(snapshot);
    auto target = target_for(snapshot, ticket);
    EXPECT(!TabFormRestoreTargetMatcher::validate(snapshot, target, authority_for(snapshot), ticket).is_error());
}

TEST_CASE(tab_form_restore_target_matcher_rejects_sensitive_honorific_autocomplete_tokens)
{
    for (auto autocomplete : { "shipping CC-HONORIFIC-PREFIX"sv, "billing cc-HONORIFIC-SUFFIX"sv }) {
        auto snapshot = make_snapshot();
        auto value = Utf16String::from_utf8(autocomplete);
        snapshot.frames[0].control_roster[0].structure.element.autocomplete_attribute = value;
        snapshot.frames[0].fields[0].element.autocomplete_attribute = move(value);
        auto authority = authority_for(snapshot);
        auto ticket = ticket_for(snapshot);
        auto target = target_for(snapshot, ticket);
        EXPECT(TabFormRestoreTargetMatcher::validate(snapshot, target, authority, ticket).is_error());
    }
}

TEST_CASE(tab_form_restore_target_matcher_preserves_utf16_and_attribute_presence)
{
    auto snapshot = make_snapshot();
    auto& element = snapshot.frames[0].control_roster[0].structure.element;
    element.id_attribute = Utf16String {};
    char16_t unpaired_surrogate[] { 0xd800 };
    element.name_attribute = Utf16String::from_utf16({ unpaired_surrogate, 1 });
    // The captured source field must carry the same structural witness as
    // the complete roster; otherwise snapshot.validate correctly rejects the
    // fixture before the destination matcher is reached.
    snapshot.frames[0].fields[0].element.id_attribute = element.id_attribute;
    snapshot.frames[0].fields[0].element.name_attribute = element.name_attribute;
    auto& option = snapshot.frames[0].control_roster[1].structure.options[0];
    option.value_attribute = Utf16String {};
    option.id_attribute = {};
    snapshot.frames[0].fields[1].options[0].value_attribute = option.value_attribute;
    snapshot.frames[0].fields[1].options[0].id_attribute = option.id_attribute;

    auto authority = authority_for(snapshot);
    auto ticket = ticket_for(snapshot);
    auto target = target_for(snapshot, ticket);
    EXPECT(!TabFormRestoreTargetMatcher::validate(snapshot, target, authority, ticket).is_error());

    target.frames[0].controls[0].element.id_attribute = {};
    EXPECT(TabFormRestoreTargetMatcher::validate(snapshot, target, authority, ticket).is_error());
    target = target_for(snapshot, ticket);
    target.frames[0].controls[0].element.name_attribute = utf16("replacement"sv);
    EXPECT(TabFormRestoreTargetMatcher::validate(snapshot, target, authority, ticket).is_error());
    target = target_for(snapshot, ticket);
    target.frames[0].controls[1].options[0].value_attribute = {};
    EXPECT(TabFormRestoreTargetMatcher::validate(snapshot, target, authority, ticket).is_error());
}

TEST_CASE(tab_form_restore_target_matcher_compares_structure_without_capture_disposition)
{
    auto captured = make_snapshot();
    auto ticket = ticket_for(captured);
    auto target = target_for(captured, ticket);
    EXPECT(!TabFormRestoreTargetMatcher::validate(captured, target, authority_for(captured), ticket).is_error());

    auto default_state_capture = captured;
    default_state_capture.frames[0].fields.remove(0);
    default_state_capture.frames[0].control_roster[0].state_disposition = TabFormRestoreSnapshot::StateDisposition::DefaultState;
    // The same destination DOM structure can match either captured disposition;
    // the target producer reports no source-only state metadata.
    EXPECT(!TabFormRestoreTargetMatcher::validate(default_state_capture, target, authority_for(default_state_capture), ticket).is_error());
}

TEST_CASE(tab_form_restore_target_matcher_rejects_control_order_omission_and_structure_changes)
{
    auto snapshot = make_snapshot();
    auto authority = authority_for(snapshot);
    auto ticket = ticket_for(snapshot);
    auto target = target_for(snapshot, ticket);
    swap(target.frames[0].controls[0], target.frames[0].controls[1]);
    EXPECT(TabFormRestoreTargetMatcher::validate(snapshot, target, authority, ticket).is_error());

    target = target_for(snapshot, ticket);
    target.frames[0].controls.remove(1);
    EXPECT(TabFormRestoreTargetMatcher::validate(snapshot, target, authority, ticket).is_error());

    target = target_for(snapshot, ticket);
    target.frames[0].controls[0].element.input_type = utf16("email"sv);
    EXPECT(TabFormRestoreTargetMatcher::validate(snapshot, target, authority, ticket).is_error());

    target = target_for(snapshot, ticket);
    target.frames[0].controls[1].options[0].child_node_path = { 1 };
    EXPECT(TabFormRestoreTargetMatcher::validate(snapshot, target, authority, ticket).is_error());

    target = target_for(snapshot, ticket);
    target.frames[0].controls[1].options[0].value_attribute = utf16("changed"sv);
    EXPECT(TabFormRestoreTargetMatcher::validate(snapshot, target, authority, ticket).is_error());

    target = target_for(snapshot, ticket);
    target.frames[0].controls.append(target.frames[0].controls[0]);
    EXPECT(TabFormRestoreTargetMatcher::validate(snapshot, target, authority, ticket).is_error());
}

TEST_CASE(tab_form_restore_target_matcher_rejects_missing_extra_frames_and_unsupported_controls)
{
    auto snapshot = make_snapshot();
    auto authority = authority_for(snapshot);
    auto ticket = ticket_for(snapshot);
    auto target = target_for(snapshot, ticket);
    target.frames[0].unsupported_controls.append(TabFormRestoreSnapshot::UnsupportedControl::Password);
    EXPECT(TabFormRestoreTargetMatcher::validate(snapshot, target, authority, ticket).is_error());

    target = target_for(snapshot, ticket);
    target.frames.clear();
    EXPECT(TabFormRestoreTargetMatcher::validate(snapshot, target, authority, ticket).is_error());

    target = target_for(snapshot, ticket);
    target.frames.append(target.frames[0]);
    EXPECT(TabFormRestoreTargetMatcher::validate(snapshot, target, authority, ticket).is_error());
}

TEST_CASE(tab_form_restore_target_matcher_separates_capture_provenance_from_destination_ticket)
{
    auto snapshot = make_snapshot();
    auto authority = authority_for(snapshot);
    auto ticket = ticket_for(snapshot);
    auto target = target_for(snapshot, ticket);

    // The fixture ticket has a fresh host generation, operation nonce, history entry,
    // and frame/document IDs, while the snapshot remains bound to its capture IDs.
    EXPECT(ticket.destination_host_generation != snapshot.host_generation);
    EXPECT(ticket.operation_nonce != snapshot.capture_nonce);
    EXPECT(ticket.destination_history_entry_identity != snapshot.history_entry_identity);
    EXPECT(ticket.frame_mappings[0].destination_identity.document_id != snapshot.frames[0].identity.document_id);
    EXPECT(!TabFormRestoreTargetMatcher::validate(snapshot, target, authority, ticket).is_error());

    auto stale_ticket = ticket;
    ++stale_ticket.destination_host_generation;
    EXPECT(TabFormRestoreTargetMatcher::validate(snapshot, target, authority, stale_ticket).is_error());
    stale_ticket = ticket;
    ++stale_ticket.operation_nonce;
    EXPECT(TabFormRestoreTargetMatcher::validate(snapshot, target, authority, stale_ticket).is_error());
    stale_ticket = ticket;
    ++stale_ticket.source_capture_nonce;
    EXPECT(TabFormRestoreTargetMatcher::validate(snapshot, target, authority, stale_ticket).is_error());

    auto unverified_mapping = ticket;
    ++unverified_mapping.frame_mappings[0].source_identity.document_id.local_id;
    EXPECT(TabFormRestoreTargetMatcher::validate(snapshot, target, authority, unverified_mapping).is_error());
    unverified_mapping = ticket;
    unverified_mapping.frame_mappings[0].source_frame_index = 1;
    EXPECT(TabFormRestoreTargetMatcher::validate(snapshot, target, authority, unverified_mapping).is_error());
}

TEST_CASE(tab_form_restore_target_matcher_rejects_destination_url_origin_and_path_mismatches)
{
    auto snapshot = make_snapshot();
    auto authority = authority_for(snapshot);
    auto ticket = ticket_for(snapshot);
    auto target = target_for(snapshot, ticket);

    auto changed_url_ticket = ticket;
    changed_url_ticket.frame_mappings[0].destination_identity.document_url = URL::Parser::basic_parse("https://other.test/page"sv).release_value();
    target.frames[0].identity = changed_url_ticket.frame_mappings[0].destination_identity;
    EXPECT(TabFormRestoreTargetMatcher::validate(snapshot, target, authority, changed_url_ticket).is_error());

    target = target_for(snapshot, ticket);
    auto changed_origin_ticket = ticket;
    changed_origin_ticket.frame_mappings[0].destination_identity.document_origin = URL::Origin::create_opaque();
    target.frames[0].identity = changed_origin_ticket.frame_mappings[0].destination_identity;
    EXPECT(TabFormRestoreTargetMatcher::validate(snapshot, target, authority, changed_origin_ticket).is_error());

    target = target_for(snapshot, ticket);
    auto changed_path_ticket = ticket;
    changed_path_ticket.frame_mappings[0].destination_identity.frame_path = { 0 };
    target.frames[0].identity = changed_path_ticket.frame_mappings[0].destination_identity;
    EXPECT(TabFormRestoreTargetMatcher::validate(snapshot, target, authority, changed_path_ticket).is_error());
}

TEST_CASE(tab_form_restore_target_builder_rejects_ambiguous_radio_group_rosters)
{
    TabFormRestoreTargetWitnessBuilder builder({});
    EXPECT(!builder.set_destination_context(42, 8, 18, { .document_state_id = { 2, 31 }, .navigation_api_id = "restore"_utf16 }).is_error());
    auto frame_index = builder.append_frame(root_identity()).release_value();
    auto radio = TabFormRestoreSnapshot::ControlWitness {
        .tree_order_index = 0,
        .kind = TabFormRestoreSnapshot::ControlKind::Radio,
        .element = input_element(1, "radio"_string, "choice"_string),
        .radio_group_first_member_tree_order_index = 0,
        .radio_group_member_count = 2,
    };
    EXPECT(!builder.append_control(frame_index, radio).is_error());
    radio.tree_order_index = 1;
    radio.element.child_node_path = { 2 };
    EXPECT(!builder.append_control(frame_index, radio).is_error());
    EXPECT(!builder.complete_frame(frame_index).is_error());
    EXPECT(!builder.finish().is_error());

    TabFormRestoreTargetWitnessBuilder mismatched({});
    EXPECT(!mismatched.set_destination_context(42, 8, 19, { .document_state_id = { 2, 32 }, .navigation_api_id = "restore"_utf16 }).is_error());
    frame_index = mismatched.append_frame(root_identity()).release_value();
    radio.tree_order_index = 0;
    radio.element.child_node_path = { 1 };
    radio.radio_group_member_count = 3;
    EXPECT(!mismatched.append_control(frame_index, radio).is_error());
    radio.tree_order_index = 1;
    radio.element.child_node_path = { 2 };
    radio.radio_group_member_count = 2;
    EXPECT(!mismatched.append_control(frame_index, radio).is_error());
    EXPECT(!mismatched.complete_frame(frame_index).is_error());
    EXPECT(mismatched.finish().is_error());
}

TEST_CASE(tab_form_restore_target_builder_enforces_frame_control_option_and_locator_limits)
{
    TabFormRestoreSnapshot::Limits limits;
    limits.max_controls = 1;
    TabFormRestoreTargetWitnessBuilder controls(limits);
    auto frame_index = controls.append_frame(root_identity()).release_value();
    TabFormRestoreSnapshot::ControlWitness control {
        .tree_order_index = 0,
        .kind = TabFormRestoreSnapshot::ControlKind::TextInput,
        .element = input_element(1, "text"_string),
    };
    EXPECT(!controls.append_control(frame_index, control).is_error());
    control.tree_order_index = 1;
    control.element.child_node_path = { 2 };
    EXPECT(controls.append_control(frame_index, control).is_error());

    limits = {};
    limits.max_options_per_select = 1;
    TabFormRestoreTargetWitnessBuilder options(limits);
    frame_index = options.append_frame(root_identity()).release_value();
    TabFormRestoreSnapshot::ControlWitness select {
        .tree_order_index = 0,
        .kind = TabFormRestoreSnapshot::ControlKind::SelectOne,
        .element = {
            .child_node_path = { 1 },
            .namespace_uri = utf16("http://www.w3.org/1999/xhtml"sv),
            .local_name = utf16("select"sv),
        },
        .options = {
            { .child_node_path = { 0 }, .value_attribute = utf16("one"sv) },
            { .child_node_path = { 1 }, .value_attribute = utf16("two"sv) },
        },
    };
    EXPECT(options.append_control(frame_index, select).is_error());

    limits = {};
    limits.max_locator_depth = 1;
    TabFormRestoreTargetWitnessBuilder locator(limits);
    frame_index = locator.append_frame(root_identity()).release_value();
    control.element.child_node_path = { 1, 2 };
    EXPECT(locator.append_control(frame_index, control).is_error());
}

TEST_CASE(tab_form_restore_target_builder_enforces_per_frame_and_cross_frame_control_caps)
{
    auto append_two_root_controls = [](TabFormRestoreTargetWitnessBuilder& builder, size_t frame_index) -> bool {
        for (size_t index = 0; index < 2; ++index) {
            TabFormRestoreSnapshot::ControlWitness control {
                .tree_order_index = index,
                .kind = TabFormRestoreSnapshot::ControlKind::TextInput,
                .element = input_element(static_cast<u32>(index + 1), "text"_string),
            };
            if (builder.append_control(frame_index, move(control)).is_error())
                return false;
        }
        return true;
    };
    auto child = root_identity();
    child.navigable_id.local_id++;
    child.document_id.local_id++;
    child.frame_path = { 0 };

    TabFormRestoreSnapshot::Limits limits;
    limits.max_controls_per_frame = 2;
    limits.max_controls = 4;
    TabFormRestoreTargetWitnessBuilder exact_per_frame_and_aggregate(limits);
    EXPECT(!exact_per_frame_and_aggregate.set_destination_context(42, 8, 18, { .document_state_id = { 2, 31 }, .navigation_api_id = "restore"_utf16 }).is_error());
    auto root_index = exact_per_frame_and_aggregate.append_frame(root_identity()).release_value();
    EXPECT(append_two_root_controls(exact_per_frame_and_aggregate, root_index));
    EXPECT(!exact_per_frame_and_aggregate.complete_frame(root_index).is_error());
    auto child_index = exact_per_frame_and_aggregate.append_frame(child).release_value();
    EXPECT(append_two_root_controls(exact_per_frame_and_aggregate, child_index));
    EXPECT(!exact_per_frame_and_aggregate.complete_frame(child_index).is_error());
    EXPECT(!exact_per_frame_and_aggregate.finish().is_error());

    TabFormRestoreTargetWitnessBuilder one_over_per_frame(limits);
    root_index = one_over_per_frame.append_frame(root_identity()).release_value();
    EXPECT(append_two_root_controls(one_over_per_frame, root_index));
    TabFormRestoreSnapshot::ControlWitness third {
        .tree_order_index = 2,
        .kind = TabFormRestoreSnapshot::ControlKind::TextInput,
        .element = input_element(3, "text"_string),
    };
    EXPECT(one_over_per_frame.append_control(root_index, move(third)).is_error());

    limits.max_controls = 3;
    TabFormRestoreTargetWitnessBuilder one_over_aggregate(limits);
    root_index = one_over_aggregate.append_frame(root_identity()).release_value();
    EXPECT(append_two_root_controls(one_over_aggregate, root_index));
    EXPECT(!one_over_aggregate.complete_frame(root_index).is_error());
    child_index = one_over_aggregate.append_frame(child).release_value();
    TabFormRestoreSnapshot::ControlWitness first_child {
        .tree_order_index = 0,
        .kind = TabFormRestoreSnapshot::ControlKind::TextInput,
        .element = input_element(1, "text"_string),
    };
    EXPECT(!one_over_aggregate.append_control(child_index, move(first_child)).is_error());
    TabFormRestoreSnapshot::ControlWitness second_child {
        .tree_order_index = 1,
        .kind = TabFormRestoreSnapshot::ControlKind::TextInput,
        .element = input_element(2, "text"_string),
    };
    EXPECT(one_over_aggregate.append_control(child_index, move(second_child)).is_error());
}
