/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/HashMap.h>
#include <LibWebCommon/HTML/FormStructureObservation.h>
#include <LibWebView/TabFormRestoreSnapshot.h>

namespace WebView {

static constexpr auto html_namespace = u"http://www.w3.org/1999/xhtml"sv;

ErrorOr<TabFormRestoreSnapshot> adapt_root_form_state_reply(Web::HTML::FormStructureObservation::FormStatePageReply const& reply, RootFormSnapshotContext const& context)
{
    using Observation = Web::HTML::FormStructureObservation;
    if (context.session_window_id <= 0 || context.source_page_id.value() == 0)
        return Error::from_string_literal("Root form capture context is incomplete");
    if (context.root_traversal_ordinal != 0 || !context.root_frame.frame_path.is_empty()
        || context.authority.frames.size() != 1 || context.authority.frames[0] != context.root_frame)
        return Error::from_string_literal("Root form capture context is not exactly one root participant");
    if (reply.session_window_id != context.session_window_id || reply.session_scope_id != context.session_scope_id
        || reply.session_tab_id != context.authority.session_tab_id || reply.host_generation != context.authority.host_generation
        || reply.operation_nonce == 0 || reply.source_page_id != context.source_page_id || reply.frames.size() != 1)
        return Error::from_string_literal("Root form state reply identity does not match its context");

    auto const& source_frame = reply.frames[0];
    auto const& source_identity = source_frame.identity;
    if (source_frame.status != Observation::Status::Complete || source_frame.unsupported_reason != Observation::UnsupportedReason::None
        || source_identity.page_id != context.source_page_id || source_identity.traversal_ordinal != context.root_traversal_ordinal
        || source_identity.navigable_id != context.root_frame.navigable_id || source_identity.document_id != context.root_frame.document_id
        || source_identity.history_entry_identity != context.authority.history_entry_identity
        || source_identity.document_url != context.root_frame.document_url || source_identity.document_origin != context.root_frame.document_origin)
        return Error::from_string_literal("Root form state frame is unsupported or stale");

    if (source_identity.history_entry_identity.navigation_api_id.length_in_code_units()
        > TabFormRestoreSnapshot::Limits {}.max_identity_string_bytes / sizeof(char16_t))
        return Error::from_string_literal("Root form history identity exceeds snapshot bounds");

    // The Common validator performs bounded size preflight before mirroring its
    // structural data. Keep full validation ahead of snapshot reservations and
    // copies so malformed replies cannot make this adapter allocate first.
    TRY(Observation::validate_form_state_page_reply(reply, {}));

    TabFormRestoreSnapshot snapshot;
    snapshot.session_tab_id = context.authority.session_tab_id;
    snapshot.host_generation = context.authority.host_generation;
    snapshot.capture_nonce = reply.operation_nonce;
    snapshot.history_entry_identity = source_identity.history_entry_identity;

    TabFormRestoreSnapshot::Frame frame;
    frame.identity = context.root_frame;
    frame.control_roster_complete = true;
    frame.control_roster.ensure_capacity(source_frame.controls.size());
    frame.fields.ensure_capacity(source_frame.controls.size());
    for (auto const& source_control : source_frame.controls) {
        TabFormRestoreSnapshot::StateDisposition disposition;
        switch (source_control.disposition) {
        case Observation::StateDisposition::DefaultState:
            disposition = TabFormRestoreSnapshot::StateDisposition::DefaultState;
            break;
        case Observation::StateDisposition::SavedField:
            disposition = TabFormRestoreSnapshot::StateDisposition::SavedField;
            break;
        default:
            return Error::from_string_literal("Root form state contains an unknown state disposition");
        }
        frame.control_roster.append({ source_control.witness, disposition });
        if (disposition == TabFormRestoreSnapshot::StateDisposition::DefaultState) {
            if (source_control.state.has_value())
                return Error::from_string_literal("Root form default-state control has unexpected captured state");
            continue;
        }
        if (!source_control.state.has_value())
            return Error::from_string_literal("Root form state omits a required saved field");

        auto const& source_state = source_control.state.value();
        TabFormRestoreSnapshot::Field field {
            .tree_order_index = source_control.witness.tree_order_index,
            .kind = source_control.witness.kind,
            .element = source_control.witness.element,
            .value = {},
            .checked = source_state.checked,
            .indeterminate = source_state.indeterminate,
            .options = source_control.witness.options,
            .selected_option_indexes = source_state.selected_option_indexes,
        };
        if (source_control.witness.kind == Web::HTML::FormControlKind::TextInput || source_control.witness.kind == Web::HTML::FormControlKind::TextArea) {
            if (!source_state.value.has_value() || source_state.checked || source_state.indeterminate || !source_state.selected_option_indexes.is_empty())
                return Error::from_string_literal("Root form text field has no value");
            field.value = source_state.value.value();
        } else if (source_state.value.has_value()) {
            return Error::from_string_literal("Root form non-text field contains an unexpected value");
        }
        frame.fields.append(move(field));
    }
    snapshot.frames.append(move(frame));
    TRY(snapshot.validate(context.authority));
    return snapshot;
}

static bool is_nonzero(Web::HTML::CrossProcessId id)
{
    return id.namespace_id != 0 && id.local_id != 0;
}

static bool identity_matches(TabFormRestoreSnapshot::FrameIdentity const& left, TabFormRestoreSnapshot::FrameIdentity const& right)
{
    return left.navigable_id == right.navigable_id
        && left.document_id == right.document_id
        && left.frame_path == right.frame_path
        && left.document_url == right.document_url
        && left.document_origin == right.document_origin;
}

static ErrorOr<void> validate_frame_identity(TabFormRestoreSnapshot::FrameIdentity const& identity, TabFormRestoreSnapshot::Limits const& limits, size_t& identity_bytes, size_t& locator_components)
{
    if (!is_nonzero(identity.navigable_id) || !is_nonzero(identity.document_id))
        return Error::from_string_literal("Form snapshot frame identity is incomplete");
    if (identity.frame_path.size() > limits.max_locator_depth)
        return Error::from_string_literal("Form snapshot frame path exceeds its limit");
    if (identity.document_url.serialize().is_empty() || identity.document_url.serialize().bytes().size() > limits.max_identity_string_bytes)
        return Error::from_string_literal("Form snapshot document URL is invalid or too large");
    auto origin = identity.document_origin.serialize();
    if (origin.bytes().size() > limits.max_identity_string_bytes)
        return Error::from_string_literal("Form snapshot document origin is too large");
    if (identity.document_url.serialize().bytes().size() > limits.max_total_identity_string_bytes - min(identity_bytes, limits.max_total_identity_string_bytes))
        return Error::from_string_literal("Form snapshot identity strings exceed their aggregate limit");
    identity_bytes += identity.document_url.serialize().bytes().size();
    if (origin.bytes().size() > limits.max_total_identity_string_bytes - min(identity_bytes, limits.max_total_identity_string_bytes))
        return Error::from_string_literal("Form snapshot identity strings exceed their aggregate limit");
    identity_bytes += origin.bytes().size();
    if (identity.frame_path.size() > limits.max_total_locator_components - min(locator_components, limits.max_total_locator_components))
        return Error::from_string_literal("Form snapshot locator components exceed their aggregate limit");
    locator_components += identity.frame_path.size();
    return {};
}

static ErrorOr<void> account_identity_string(Utf16View value, TabFormRestoreSnapshot::Limits const& limits, size_t& identity_bytes)
{
    if (value.length_in_code_units() > limits.max_identity_string_bytes / sizeof(char16_t))
        return Error::from_string_literal("Form snapshot structural witness string is too large");
    auto bytes = value.length_in_code_units() * sizeof(char16_t);
    if (bytes > limits.max_total_identity_string_bytes - min(identity_bytes, limits.max_total_identity_string_bytes))
        return Error::from_string_literal("Form snapshot identity strings exceed their aggregate limit");
    identity_bytes += bytes;
    return {};
}

static ErrorOr<void> account_value(Utf16View value, TabFormRestoreSnapshot::Limits const& limits, size_t& value_code_units)
{
    auto length = value.length_in_code_units();
    if (length > limits.max_value_code_units
        || length > limits.max_total_value_code_units - min(value_code_units, limits.max_total_value_code_units))
        return Error::from_string_literal("Form snapshot values exceed their limit");
    value_code_units += length;
    return {};
}

static bool path_precedes(Vector<u32> const& left, Vector<u32> const& right)
{
    auto common_size = min(left.size(), right.size());
    for (size_t index = 0; index < common_size; ++index) {
        if (left[index] != right[index])
            return left[index] < right[index];
    }
    return left.size() < right.size();
}

static ErrorOr<void> validate_option_witnesses(ReadonlySpan<TabFormRestoreSnapshot::OptionWitness> options, TabFormRestoreSnapshot::Limits const& limits, size_t& identity_bytes, size_t& locator_components)
{
    if (options.size() > limits.max_options_per_select)
        return Error::from_string_literal("Form snapshot select option witness count exceeds its limit");
    Optional<Vector<u32>> previous_option_path;
    for (auto const& option : options) {
        if (option.child_node_path.is_empty() || option.child_node_path.size() > limits.max_locator_depth)
            return Error::from_string_literal("Form snapshot option locator is empty or too deep");
        if (previous_option_path.has_value() && !path_precedes(*previous_option_path, option.child_node_path))
            return Error::from_string_literal("Form snapshot option locators are duplicated or out of order");
        previous_option_path = option.child_node_path;
        if (option.value_attribute.has_value())
            TRY(account_identity_string(option.value_attribute->utf16_view(), limits, identity_bytes));
        if (option.id_attribute.has_value())
            TRY(account_identity_string(*option.id_attribute, limits, identity_bytes));
        if (option.label_attribute.has_value())
            TRY(account_identity_string(*option.label_attribute, limits, identity_bytes));
        if (option.child_node_path.size() > limits.max_total_locator_components - min(locator_components, limits.max_total_locator_components))
            return Error::from_string_literal("Form snapshot locator components exceed their aggregate limit");
        locator_components += option.child_node_path.size();
    }
    return {};
}

static ErrorOr<void> validate_element_witness(TabFormRestoreSnapshot::ElementWitness const&, TabFormRestoreSnapshot::ControlKind, TabFormRestoreSnapshot::Limits const&, size_t&, size_t&);

static ErrorOr<void> validate_control_witness(TabFormRestoreSnapshot::ControlWitness const& control, TabFormRestoreSnapshot::Limits const& limits, size_t& identity_bytes, size_t& locator_components)
{
    TRY(validate_element_witness(control.element, control.kind, limits, identity_bytes, locator_components));
    if (control.kind == TabFormRestoreSnapshot::ControlKind::SelectOne || control.kind == TabFormRestoreSnapshot::ControlKind::SelectMultiple) {
        TRY(validate_option_witnesses(control.options, limits, identity_bytes, locator_components));
    } else if (!control.options.is_empty()) {
        return Error::from_string_literal("Non-select control has option witnesses");
    }
    if (control.kind == TabFormRestoreSnapshot::ControlKind::Radio) {
        if (control.radio_group_first_member_tree_order_index.has_value() != (control.radio_group_member_count != 0)
            || (control.radio_group_first_member_tree_order_index.has_value() && *control.radio_group_first_member_tree_order_index > control.tree_order_index))
            return Error::from_string_literal("Radio control has invalid numeric group identity");
    } else if (control.radio_group_first_member_tree_order_index.has_value() || control.radio_group_member_count != 0) {
        return Error::from_string_literal("Non-radio control has radio group metadata");
    }
    return {};
}

struct RadioGroupValidation {
    size_t first_tree_order_index { NumericLimits<size_t>::max() };
    u32 declared_member_count { 0 };
    size_t actual_member_count { 0 };
    size_t captured_field_count { 0 };
    size_t checked_count { 0 };
    Optional<TabFormRestoreSnapshot::StateDisposition> state_disposition;
};

static ErrorOr<void> validate_element_witness(TabFormRestoreSnapshot::ElementWitness const& witness, TabFormRestoreSnapshot::ControlKind kind, TabFormRestoreSnapshot::Limits const& limits, size_t& identity_bytes, size_t& locator_components)
{
    if (witness.child_node_path.is_empty() || witness.child_node_path.size() > limits.max_locator_depth)
        return Error::from_string_literal("Form snapshot element locator is empty or too deep");
    if (!witness.namespace_uri.has_value() || witness.namespace_uri->utf16_view() != html_namespace)
        return Error::from_string_literal("Form snapshot control is outside the HTML namespace");
    TRY(account_identity_string(witness.namespace_uri->utf16_view(), limits, identity_bytes));
    TRY(account_identity_string(witness.local_name.utf16_view(), limits, identity_bytes));
    if (witness.local_name.is_empty())
        return Error::from_string_literal("Form snapshot control has no local name");
    if (witness.id_attribute.has_value())
        TRY(account_identity_string(witness.id_attribute->utf16_view(), limits, identity_bytes));
    if (witness.name_attribute.has_value())
        TRY(account_identity_string(witness.name_attribute->utf16_view(), limits, identity_bytes));
    if (witness.input_type.has_value())
        TRY(account_identity_string(witness.input_type->utf16_view(), limits, identity_bytes));
    if (witness.autocomplete_attribute.has_value())
        TRY(account_identity_string(witness.autocomplete_attribute->utf16_view(), limits, identity_bytes));
    if (witness.autocomplete_attribute.has_value() && Web::HTML::FormStructureObservation::has_sensitive_autocomplete_token(witness.autocomplete_attribute->utf16_view()))
        return Error::from_string_literal("Form snapshot contains a sensitive autocomplete witness");

    auto local_name = witness.local_name.utf16_view();
    auto input_type = witness.input_type.has_value() ? witness.input_type->utf16_view() : Utf16View {};
    auto is_input = local_name == u"input"sv;
    switch (kind) {
    case TabFormRestoreSnapshot::ControlKind::TextInput:
        if (!is_input || !witness.input_type.has_value()
            || !(input_type == u"text"sv || input_type == u"search"sv || input_type == u"tel"sv || input_type == u"url"sv || input_type == u"email"sv
                || input_type == u"date"sv || input_type == u"month"sv || input_type == u"week"sv || input_type == u"time"sv || input_type == u"datetime-local"sv
                || input_type == u"number"sv || input_type == u"range"sv || input_type == u"color"sv))
            return Error::from_string_literal("Form snapshot text input type does not match its supported kind");
        break;
    case TabFormRestoreSnapshot::ControlKind::TextArea:
        if (local_name != u"textarea"sv || witness.input_type.has_value())
            return Error::from_string_literal("Form snapshot textarea witness is invalid");
        break;
    case TabFormRestoreSnapshot::ControlKind::Checkbox:
        if (!is_input || !witness.input_type.has_value() || input_type != u"checkbox"sv)
            return Error::from_string_literal("Form snapshot checkbox witness is invalid");
        break;
    case TabFormRestoreSnapshot::ControlKind::Radio:
        if (!is_input || !witness.input_type.has_value() || input_type != u"radio"sv)
            return Error::from_string_literal("Form snapshot radio witness is invalid");
        break;
    case TabFormRestoreSnapshot::ControlKind::SelectOne:
    case TabFormRestoreSnapshot::ControlKind::SelectMultiple:
        if (local_name != u"select"sv || witness.input_type.has_value()
            || witness.multiple_attribute != (kind == TabFormRestoreSnapshot::ControlKind::SelectMultiple))
            return Error::from_string_literal("Form snapshot select witness is invalid");
        break;
    }

    if (kind != TabFormRestoreSnapshot::ControlKind::SelectOne && kind != TabFormRestoreSnapshot::ControlKind::SelectMultiple && witness.multiple_attribute)
        return Error::from_string_literal("Non-select form snapshot witness has a multiple attribute");

    if (witness.child_node_path.size() > limits.max_total_locator_components - min(locator_components, limits.max_total_locator_components))
        return Error::from_string_literal("Form snapshot locator components exceed their aggregate limit");
    locator_components += witness.child_node_path.size();
    return {};
}

ErrorOr<void> TabFormRestoreSnapshot::validate(Authority const& authority) const
{
    return validate(authority, Limits {});
}

ErrorOr<void> TabFormRestoreSnapshot::validate(Authority const& authority, Limits limits) const
{
    if (version != current_version)
        return Error::from_string_literal("Form snapshot version is unsupported");
    if (session_tab_id <= 0 || host_generation == 0 || capture_nonce == 0)
        return Error::from_string_literal("Form snapshot operation identity is incomplete");
    if (session_tab_id != authority.session_tab_id || host_generation != authority.host_generation || capture_nonce != authority.capture_nonce)
        return Error::from_string_literal("Form snapshot operation identity does not match its authority");
    if (history_entry_identity.document_state_id.namespace_id == 0 || history_entry_identity.document_state_id.local_id == 0
        || history_entry_identity != authority.history_entry_identity)
        return Error::from_string_literal("Form snapshot history entry identity does not match its authority");
    if (frames.is_empty() || frames.size() > limits.max_frames || frames.size() != authority.frames.size())
        return Error::from_string_literal("Form snapshot frame roster is empty, oversized, or mismatched");

    if (history_entry_identity.navigation_api_id.length_in_code_units() > limits.max_identity_string_bytes / sizeof(char16_t))
        return Error::from_string_literal("Form snapshot history identity string is too large");
    size_t identity_bytes = history_entry_identity.navigation_api_id.length_in_code_units() * sizeof(char16_t);
    size_t locator_components = 0;
    size_t field_count = 0;
    size_t total_value_code_units = 0;
    size_t control_count = 0;

    bool found_root = false;
    for (size_t frame_index = 0; frame_index < frames.size(); ++frame_index) {
        auto const& frame = frames[frame_index];
        TRY(validate_frame_identity(frame.identity, limits, identity_bytes, locator_components));
        if (!identity_matches(frame.identity, authority.frames[frame_index]))
            return Error::from_string_literal("Form snapshot frame identity or order does not match its authority");
        if (frame.identity.frame_path.is_empty()) {
            if (found_root || frame_index != 0)
                return Error::from_string_literal("Form snapshot root frame is duplicated or not first");
            found_root = true;
        } else {
            auto parent_path = frame.identity.frame_path;
            parent_path.take_last();
            if (!any_of(frames, [&](auto const& candidate) { return candidate.identity.frame_path == parent_path; }))
                return Error::from_string_literal("Form snapshot frame has no parent in the roster");
        }
        for (size_t previous = 0; previous < frame_index; ++previous) {
            if (frames[previous].identity.frame_path == frame.identity.frame_path
                || frames[previous].identity.navigable_id == frame.identity.navigable_id
                || frames[previous].identity.document_id == frame.identity.document_id)
                return Error::from_string_literal("Form snapshot frame identity is duplicated");
        }
        if (!frame.unsupported_controls.is_empty())
            return Error::from_string_literal("Form snapshot contains unsupported or sensitive controls");

        if (!frame.control_roster_complete)
            return Error::from_string_literal("Form snapshot control roster is incomplete");
        if (frame.control_roster.size() > limits.max_controls_per_frame)
            return Error::from_string_literal("Form snapshot per-frame control roster exceeds its limit");
        HashMap<size_t, RadioGroupValidation> radio_groups;
        Optional<size_t> previous_control_order;
        Optional<Vector<u32>> previous_control_path;
        size_t expected_field_count = 0;
        for (auto const& captured_control : frame.control_roster) {
            if (++control_count > limits.max_controls)
                return Error::from_string_literal("Form snapshot control roster exceeds its limit");
            auto const& control = captured_control.structure;
            if (static_cast<u8>(captured_control.state_disposition) > static_cast<u8>(StateDisposition::SavedField)
                || captured_control.state_disposition == StateDisposition::Unknown)
                return Error::from_string_literal("Form snapshot control state disposition is missing or invalid");
            if (previous_control_order.has_value() && control.tree_order_index <= *previous_control_order)
                return Error::from_string_literal("Form snapshot control roster is duplicated or out of order");
            previous_control_order = control.tree_order_index;
            TRY(validate_control_witness(control, limits, identity_bytes, locator_components));
            if (previous_control_path.has_value() && !path_precedes(*previous_control_path, control.element.child_node_path))
                return Error::from_string_literal("Form snapshot control locators are duplicated or out of order");
            previous_control_path = control.element.child_node_path;
            if (control.kind == ControlKind::Radio && control.radio_group_first_member_tree_order_index.has_value()) {
                auto& group = radio_groups.ensure(*control.radio_group_first_member_tree_order_index);
                if (group.declared_member_count != 0 && group.declared_member_count != control.radio_group_member_count)
                    return Error::from_string_literal("Radio group members disagree on group size");
                if (group.state_disposition.has_value() && *group.state_disposition != captured_control.state_disposition)
                    return Error::from_string_literal("Radio group members disagree on saved-state disposition");
                group.declared_member_count = control.radio_group_member_count;
                group.first_tree_order_index = min(group.first_tree_order_index, control.tree_order_index);
                group.state_disposition = captured_control.state_disposition;
                ++group.actual_member_count;
            }
            if (captured_control.state_disposition == StateDisposition::SavedField)
                ++expected_field_count;
        }
        for (auto const& group : radio_groups) {
            if (group.value.actual_member_count != group.value.declared_member_count || group.key != group.value.first_tree_order_index)
                return Error::from_string_literal("Radio group roster is incomplete");
        }

        Optional<size_t> previous_tree_order;
        Optional<Vector<u32>> previous_element_path;
        size_t control_index = 0;
        for (size_t field_index = 0; field_index < frame.fields.size(); ++field_index) {
            auto const& field = frame.fields[field_index];
            if (++field_count > limits.max_fields)
                return Error::from_string_literal("Form snapshot field count exceeds its limit");
            if (previous_tree_order.has_value() && field.tree_order_index <= *previous_tree_order)
                return Error::from_string_literal("Form snapshot fields are duplicated or out of tree order");
            previous_tree_order = field.tree_order_index;
            TRY(validate_element_witness(field.element, field.kind, limits, identity_bytes, locator_components));
            if (previous_element_path.has_value() && !path_precedes(*previous_element_path, field.element.child_node_path))
                return Error::from_string_literal("Form snapshot element locators are duplicated or out of order");
            previous_element_path = field.element.child_node_path;

            while (control_index < frame.control_roster.size()
                && path_precedes(frame.control_roster[control_index].structure.element.child_node_path, field.element.child_node_path))
                ++control_index;
            if (control_index >= frame.control_roster.size())
                return Error::from_string_literal("Form snapshot field is absent from its complete control roster");
            auto const& captured_control = frame.control_roster[control_index];
            auto const& matching_control = captured_control.structure;
            if (matching_control.element.child_node_path != field.element.child_node_path
                || matching_control.tree_order_index != field.tree_order_index
                || matching_control.kind != field.kind
                || matching_control.element != field.element
                || matching_control.options != field.options)
                return Error::from_string_literal("Form snapshot field does not match its control witness");
            if (captured_control.state_disposition != StateDisposition::SavedField)
                return Error::from_string_literal("Form snapshot contains a field for a control declared at default state");
            if (field.kind == ControlKind::Radio && matching_control.radio_group_first_member_tree_order_index.has_value()) {
                auto group = radio_groups.find(*matching_control.radio_group_first_member_tree_order_index);
                VERIFY(group != radio_groups.end());
                ++group->value.captured_field_count;
                group->value.checked_count += field.checked ? 1 : 0;
            }

            if (field.kind == ControlKind::TextInput || field.kind == ControlKind::TextArea) {
                if (!field.options.is_empty() || !field.selected_option_indexes.is_empty() || field.checked || field.indeterminate)
                    return Error::from_string_literal("Form snapshot text field has mismatched state");
                TRY(account_value(field.value.utf16_view(), limits, total_value_code_units));
            } else if (field.kind == ControlKind::Checkbox || field.kind == ControlKind::Radio) {
                if (!field.value.is_empty() || !field.options.is_empty() || !field.selected_option_indexes.is_empty())
                    return Error::from_string_literal("Form snapshot checkedness field has mismatched state");
            } else {
                if (!field.value.is_empty() || field.checked || field.indeterminate)
                    return Error::from_string_literal("Form snapshot select field has mismatched state");
                TRY(validate_option_witnesses(field.options, limits, identity_bytes, locator_components));
                u32 previous_index = 0;
                bool first_index = true;
                for (auto selected_index : field.selected_option_indexes) {
                    if (selected_index >= field.options.size() || (!first_index && selected_index <= previous_index))
                        return Error::from_string_literal("Form snapshot selected option indexes are invalid");
                    previous_index = selected_index;
                    first_index = false;
                }
                if (field.kind == ControlKind::SelectOne && field.selected_option_indexes.size() > 1)
                    return Error::from_string_literal("Single-select snapshot has multiple selected options");
            }
        }
        if (frame.fields.size() != expected_field_count)
            return Error::from_string_literal("Form snapshot omits a field required by its complete control roster");
        for (auto const& group : radio_groups) {
            VERIFY(group.value.state_disposition.has_value());
            if ((*group.value.state_disposition == StateDisposition::SavedField
                    && group.value.captured_field_count != group.value.actual_member_count)
                || (*group.value.state_disposition == StateDisposition::DefaultState && group.value.captured_field_count != 0)
                || group.value.checked_count > 1)
                return Error::from_string_literal("Captured radio group state is incomplete or invalid");
        }
    }
    if (!found_root)
        return Error::from_string_literal("Form snapshot has no root frame");
    return {};
}

ErrorOr<size_t> TabFormRestoreTargetWitnessBuilder::append_frame(TabFormRestoreSnapshot::FrameIdentity identity)
{
    if (m_target.frames.size() >= m_limits.max_frames)
        return Error::from_string_literal("Restore target frame count exceeds its limit");

    auto identity_bytes = m_identity_string_bytes;
    auto locator_components = m_locator_components;
    TRY(validate_frame_identity(identity, m_limits, identity_bytes, locator_components));
    if (m_target.frames.is_empty()) {
        if (!identity.frame_path.is_empty())
            return Error::from_string_literal("Restore target must start with its root frame");
    } else {
        auto const& previous = m_target.frames.last().identity;
        if (!path_precedes(previous.frame_path, identity.frame_path))
            return Error::from_string_literal("Restore target frame paths are duplicated or out of order");
        auto parent_path = identity.frame_path;
        if (parent_path.is_empty())
            return Error::from_string_literal("Restore target has more than one root frame");
        parent_path.take_last();
        if (!any_of(m_target.frames, [&](auto const& frame) { return frame.identity.frame_path == parent_path; }))
            return Error::from_string_literal("Restore target frame parent is missing");
        for (auto const& frame : m_target.frames) {
            if (frame.identity.navigable_id == identity.navigable_id || frame.identity.document_id == identity.document_id)
                return Error::from_string_literal("Restore target frame identity is duplicated");
        }
    }
    auto index = m_target.frames.size();
    m_target.frames.append({
        .identity = move(identity),
        .control_roster_complete = false,
        .controls = {},
        .unsupported_controls = {},
    });
    m_frame_completion.append(0);
    m_identity_string_bytes = identity_bytes;
    m_locator_components = locator_components;
    return index;
}

ErrorOr<void> TabFormRestoreTargetWitnessBuilder::set_destination_context(i64 session_tab_id, u64 host_generation, u64 operation_nonce, Web::HTML::SessionHistoryEntryIdentity history_entry_identity)
{
    if (m_destination_context_set || !m_target.frames.is_empty())
        return Error::from_string_literal("Restore target destination context is already set or too late");
    if (session_tab_id <= 0 || host_generation == 0 || operation_nonce == 0
        || history_entry_identity.document_state_id.namespace_id == 0 || history_entry_identity.document_state_id.local_id == 0
        || history_entry_identity.navigation_api_id.length_in_code_units() > m_limits.max_identity_string_bytes / sizeof(char16_t)
        || history_entry_identity.navigation_api_id.length_in_code_units() > m_limits.max_total_identity_string_bytes / sizeof(char16_t))
        return Error::from_string_literal("Restore target destination context is invalid");
    m_target.session_tab_id = session_tab_id;
    m_target.destination_host_generation = host_generation;
    m_target.operation_nonce = operation_nonce;
    m_target.destination_history_entry_identity = move(history_entry_identity);
    m_identity_string_bytes = m_target.destination_history_entry_identity.navigation_api_id.length_in_code_units() * sizeof(char16_t);
    m_destination_context_set = true;
    return {};
}

ErrorOr<void> TabFormRestoreTargetWitnessBuilder::append_control(size_t frame_index, TabFormRestoreSnapshot::ControlWitness control)
{
    if (frame_index >= m_target.frames.size() || m_frame_completion[frame_index])
        return Error::from_string_literal("Restore target frame is missing or already complete");
    if (m_target.frames[frame_index].controls.size() >= m_limits.max_controls_per_frame)
        return Error::from_string_literal("Restore target per-frame control count exceeds its limit");
    if (m_control_count >= m_limits.max_controls)
        return Error::from_string_literal("Restore target control count exceeds its limit");

    auto& frame = m_target.frames[frame_index];
    if (!frame.controls.is_empty()) {
        auto const& previous = frame.controls.last();
        if (control.tree_order_index <= previous.tree_order_index
            || !path_precedes(previous.element.child_node_path, control.element.child_node_path))
            return Error::from_string_literal("Restore target controls are duplicated or out of order");
    }

    auto identity_bytes = m_identity_string_bytes;
    auto locator_components = m_locator_components;
    TRY(validate_control_witness(control, m_limits, identity_bytes, locator_components));

    frame.controls.append(move(control));
    ++m_control_count;
    m_identity_string_bytes = identity_bytes;
    m_locator_components = locator_components;
    return {};
}

ErrorOr<void> TabFormRestoreTargetWitnessBuilder::append_unsupported_control(size_t frame_index, TabFormRestoreSnapshot::UnsupportedControl control)
{
    if (frame_index >= m_target.frames.size() || m_frame_completion[frame_index])
        return Error::from_string_literal("Restore target frame is missing or already complete");
    if (static_cast<u8>(control) > static_cast<u8>(TabFormRestoreSnapshot::UnsupportedControl::Unknown))
        return Error::from_string_literal("Restore target has an unknown unsupported-control marker");
    auto& unsupported = m_target.frames[frame_index].unsupported_controls;
    if (unsupported.contains([&](auto candidate) { return candidate == control; }))
        return Error::from_string_literal("Restore target unsupported-control marker is duplicated");
    unsupported.append(control);
    return {};
}

ErrorOr<void> TabFormRestoreTargetWitnessBuilder::complete_frame(size_t frame_index)
{
    if (frame_index >= m_target.frames.size() || m_frame_completion[frame_index])
        return Error::from_string_literal("Restore target frame is missing or already complete");
    m_frame_completion[frame_index] = 1;
    m_target.frames[frame_index].control_roster_complete = true;
    return {};
}

ErrorOr<TabFormRestoreSnapshot::TargetWitness> TabFormRestoreTargetWitnessBuilder::finish()
{
    if (!m_destination_context_set || m_target.frames.is_empty() || any_of(m_frame_completion, [](u8 complete) { return complete == 0; }))
        return Error::from_string_literal("Restore target roster is empty or incomplete");
    HashMap<size_t, u32> radio_group_counts;
    HashMap<size_t, u32> radio_group_declared_counts;
    HashMap<size_t, size_t> radio_group_first_orders;
    for (auto const& frame : m_target.frames) {
        for (auto const& control : frame.controls) {
            if (control.kind != TabFormRestoreSnapshot::ControlKind::Radio)
                continue;
            if (!control.radio_group_first_member_tree_order_index.has_value())
                continue;
            auto& count = radio_group_counts.ensure(*control.radio_group_first_member_tree_order_index);
            ++count;
            auto& first_order = radio_group_first_orders.ensure(*control.radio_group_first_member_tree_order_index);
            first_order = count == 1 ? control.tree_order_index : min(first_order, control.tree_order_index);
            auto& declared_count = radio_group_declared_counts.ensure(*control.radio_group_first_member_tree_order_index);
            if (declared_count != 0 && declared_count != control.radio_group_member_count)
                return Error::from_string_literal("Restore target radio group size is inconsistent");
            declared_count = control.radio_group_member_count;
        }
    }
    for (auto const& entry : radio_group_counts) {
        auto declared = radio_group_declared_counts.find(entry.key);
        auto first = radio_group_first_orders.find(entry.key);
        if (declared == radio_group_declared_counts.end() || entry.value != declared->value || first == radio_group_first_orders.end() || first->value != entry.key)
            return Error::from_string_literal("Restore target radio group roster is incomplete");
    }
    m_target.complete = true;
    return move(m_target);
}

}
