/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <LibWebView/TabFormRestoreTargetMatcher.h>

namespace WebView {

ErrorOr<void> TabFormRestoreTargetMatcher::validate(TabFormRestoreSnapshot const& snapshot, TabFormRestoreSnapshot::TargetWitness const& target, TabFormRestoreSnapshot::Authority const& capture_authority, TabFormRestoreDestinationTicket const& ticket)
{
    return validate(snapshot, target, capture_authority, ticket, TabFormRestoreSnapshot::Limits {});
}

ErrorOr<void> TabFormRestoreTargetMatcher::validate(TabFormRestoreSnapshot const& snapshot, TabFormRestoreSnapshot::TargetWitness const& target, TabFormRestoreSnapshot::Authority const& capture_authority, TabFormRestoreDestinationTicket const& ticket, TabFormRestoreSnapshot::Limits limits)
{
    TRY(snapshot.validate(capture_authority, limits));
    auto valid_history_identity = [&](Web::HTML::SessionHistoryEntryIdentity const& identity) {
        return identity.document_state_id.namespace_id != 0
            && identity.document_state_id.local_id != 0
            && identity.navigation_api_id.length_in_code_units() <= limits.max_identity_string_bytes / sizeof(char16_t);
    };
    if (!valid_history_identity(ticket.source_history_entry_identity)
        || !valid_history_identity(ticket.destination_history_entry_identity))
        return Error::from_string_literal("Restore destination ticket history identity exceeds its limits");
    if (ticket.session_tab_id != snapshot.session_tab_id
        || ticket.source_host_generation != snapshot.host_generation
        || ticket.source_capture_nonce != snapshot.capture_nonce
        || ticket.source_history_entry_identity != snapshot.history_entry_identity
        || ticket.destination_host_generation == 0 || ticket.operation_nonce == 0)
        return Error::from_string_literal("Restore destination ticket does not match the captured provenance or current destination identity");
    if (target.version != TabFormRestoreSnapshot::current_version || !target.complete
        || target.session_tab_id != ticket.session_tab_id
        || target.destination_host_generation != ticket.destination_host_generation
        || target.operation_nonce != ticket.operation_nonce
        || !valid_history_identity(target.destination_history_entry_identity)
        || target.destination_history_entry_identity != ticket.destination_history_entry_identity
        || target.frames.size() != snapshot.frames.size() || target.frames.size() > limits.max_frames
        || ticket.frame_mappings.size() != snapshot.frames.size())
        return Error::from_string_literal("Restore target witness is incomplete, unsupported, or has a different frame count");

    size_t control_count = 0;
    size_t locator_components = 0;
    size_t identity_string_bytes = ticket.destination_history_entry_identity.navigation_api_id.length_in_code_units() * sizeof(char16_t);
    auto account_frame_identity = [&](TabFormRestoreSnapshot::FrameIdentity const& identity) -> bool {
        auto url = identity.document_url.serialize();
        auto origin = identity.document_origin.serialize();
        if (url.bytes().size() > limits.max_identity_string_bytes || origin.bytes().size() > limits.max_identity_string_bytes
            || url.bytes().size() > limits.max_total_identity_string_bytes - min(identity_string_bytes, limits.max_total_identity_string_bytes))
            return false;
        identity_string_bytes += url.bytes().size();
        if (origin.bytes().size() > limits.max_total_identity_string_bytes - min(identity_string_bytes, limits.max_total_identity_string_bytes))
            return false;
        identity_string_bytes += origin.bytes().size();
        if (identity.frame_path.size() > limits.max_locator_depth
            || identity.frame_path.size() > limits.max_total_locator_components - min(locator_components, limits.max_total_locator_components))
            return false;
        locator_components += identity.frame_path.size();
        return true;
    };
    for (size_t frame_index = 0; frame_index < snapshot.frames.size(); ++frame_index) {
        auto const& captured_frame = snapshot.frames[frame_index];
        auto const& target_frame = target.frames[frame_index];
        auto const& mapping = ticket.frame_mappings[frame_index];
        if (mapping.source_frame_index != frame_index)
            return Error::from_string_literal("Restore destination frame mapping is missing, duplicated, reordered, or not source-verified");
        if (!target_frame.control_roster_complete)
            return Error::from_string_literal("Restore target frame identity or control roster is incomplete or changed");
        auto const& destination_identity = mapping.destination_identity;
        if (!account_frame_identity(mapping.source_identity)
            || !account_frame_identity(destination_identity)
            || !account_frame_identity(target_frame.identity))
            return Error::from_string_literal("Restore target or frame mapping exceeds structural witness limits");
        if (mapping.source_identity != captured_frame.identity)
            return Error::from_string_literal("Restore destination source frame identity changed");
        if (destination_identity.navigable_id.namespace_id == 0 || destination_identity.navigable_id.local_id == 0
            || destination_identity.document_id.namespace_id == 0 || destination_identity.document_id.local_id == 0
            || destination_identity.frame_path != captured_frame.identity.frame_path
            || destination_identity.document_url != captured_frame.identity.document_url
            || destination_identity.document_origin != captured_frame.identity.document_origin
            || target_frame.identity != destination_identity)
            return Error::from_string_literal("Restore destination frame path, URL, origin, or identity does not match the verified mapping");
        for (size_t previous_index = 0; previous_index < frame_index; ++previous_index) {
            auto const& previous = ticket.frame_mappings[previous_index].destination_identity;
            if (destination_identity.navigable_id == previous.navigable_id || destination_identity.document_id == previous.document_id)
                return Error::from_string_literal("Restore destination frame mapping contains duplicate identities");
        }
        if (!target_frame.unsupported_controls.is_empty())
            return Error::from_string_literal("Restore target contains unsupported or sensitive controls");
        if (target_frame.controls.size() != captured_frame.control_roster.size())
            return Error::from_string_literal("Restore target has missing or extra controls");
        if (target_frame.controls.size() > limits.max_controls_per_frame)
            return Error::from_string_literal("Restore target per-frame control count exceeds its limit");
        if (target_frame.controls.size() > limits.max_controls - min(control_count, limits.max_controls))
            return Error::from_string_literal("Restore target control count exceeds its limit");

        // Revalidate the untrusted target roster under the same aggregate limits;
        // exact structural equality alone would not bound caller-built vectors.
        for (size_t control_index = 0; control_index < captured_frame.control_roster.size(); ++control_index) {
            auto const& expected = captured_frame.control_roster[control_index].structure;
            auto const& actual = target_frame.controls[control_index];
            if (actual.options.size() > limits.max_options_per_select)
                return Error::from_string_literal("Restore target option count exceeds its limit");
            auto account_string = [&](Utf16View value) -> bool {
                auto code_units = value.length_in_code_units();
                if (code_units > limits.max_identity_string_bytes / sizeof(char16_t))
                    return false;
                auto bytes = code_units * sizeof(char16_t);
                if (bytes > limits.max_total_identity_string_bytes - min(identity_string_bytes, limits.max_total_identity_string_bytes))
                    return false;
                identity_string_bytes += bytes;
                return true;
            };
            if (actual.element.child_node_path.size() > limits.max_locator_depth
                || actual.element.child_node_path.size() > limits.max_total_locator_components - min(locator_components, limits.max_total_locator_components))
                return Error::from_string_literal("Restore target element locator exceeds its limit");
            locator_components += actual.element.child_node_path.size();
            if (!actual.element.namespace_uri.has_value() || !account_string(actual.element.namespace_uri->utf16_view()) || !account_string(actual.element.local_name.utf16_view())
                || (actual.element.id_attribute.has_value() && !account_string(actual.element.id_attribute->utf16_view()))
                || (actual.element.name_attribute.has_value() && !account_string(actual.element.name_attribute->utf16_view()))
                || (actual.element.input_type.has_value() && !account_string(actual.element.input_type->utf16_view()))
                || (actual.element.autocomplete_attribute.has_value() && !account_string(actual.element.autocomplete_attribute->utf16_view())))
                return Error::from_string_literal("Restore target structural strings exceed their limit");
            for (auto const& option : actual.options) {
                if (option.child_node_path.is_empty() || option.child_node_path.size() > limits.max_locator_depth
                    || option.child_node_path.size() > limits.max_total_locator_components - min(locator_components, limits.max_total_locator_components))
                    return Error::from_string_literal("Restore target option locator exceeds its limit");
                locator_components += option.child_node_path.size();
                if ((option.value_attribute.has_value() && !account_string(option.value_attribute->utf16_view()))
                    || (option.id_attribute.has_value() && !account_string(option.id_attribute->utf16_view()))
                    || (option.label_attribute.has_value() && !account_string(option.label_attribute->utf16_view())))
                    return Error::from_string_literal("Restore target option strings exceed their limit");
            }
            if (actual != expected)
                return Error::from_string_literal("Restore target order, type, structure, options, or radio group changed");
        }
        control_count += target_frame.controls.size();
    }
    return {};
}

}
