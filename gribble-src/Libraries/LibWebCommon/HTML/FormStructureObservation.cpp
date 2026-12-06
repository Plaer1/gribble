/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/Checked.h>
#include <LibIPC/Decoder.h>
#include <LibIPC/Encoder.h>
#include <LibWebCommon/HTML/FormStructureObservation.h>
#include <LibWebCommon/Infra/CharacterTypes.h>

namespace Web::HTML {

using Status = FormStructureObservation::Status;
using UnsupportedReason = FormStructureObservation::UnsupportedReason;
using Kind = FormStructureObservation::Kind;
using FrameIdentity = FormStructureObservation::FrameIdentity;
using Option = FormStructureObservation::Option;
using Limits = FormStructureObservation::Limits;
using Control = FormStructureObservation::Control;

bool FormStructureObservation::has_sensitive_autocomplete_token(Utf16View value)
{
    static constexpr Array sensitive_tokens {
        u"username"sv,
        u"current-password"sv,
        u"new-password"sv,
        u"one-time-code"sv,
        u"webauthn"sv,
        u"cc-name"sv,
        u"cc-given-name"sv,
        u"cc-additional-name"sv,
        u"cc-family-name"sv,
        u"cc-honorific-prefix"sv,
        u"cc-honorific-suffix"sv,
        u"cc-number"sv,
        u"cc-exp"sv,
        u"cc-exp-month"sv,
        u"cc-exp-year"sv,
        u"cc-csc"sv,
        u"cc-type"sv,
        u"transaction-currency"sv,
        u"transaction-amount"sv,
    };

    for (size_t start = 0, index = 0; index <= value.length_in_code_units(); ++index) {
        if (index != value.length_in_code_units() && !Infra::is_ascii_whitespace(value.code_unit_at(index)))
            continue;
        if (index != start) {
            auto token = value.substring_view(start, index - start);
            for (auto const& sensitive_token : sensitive_tokens) {
                if (token.equals_ignoring_ascii_case(sensitive_token))
                    return true;
            }
        }
        start = index + 1;
    }
    return false;
}

static bool valid_limits(Limits limits)
{
    return limits.max_frames > 0 && limits.max_frames <= 4096
        && limits.max_controls_per_frame > 0 && limits.max_controls_per_frame <= 4096
        && limits.max_total_controls > 0 && limits.max_total_controls <= 16'384
        && limits.max_saved_fields > 0 && limits.max_saved_fields <= 4'096
        && limits.max_total_options > 0 && limits.max_total_options <= 100'000
        && limits.max_visited_nodes_per_frame > 0 && limits.max_visited_nodes_per_frame <= 100'000
        && limits.max_total_visited_nodes > 0 && limits.max_total_visited_nodes <= 1'000'000
        && limits.max_options_per_select > 0 && limits.max_options_per_select <= 10'000
        && limits.max_path_depth > 0 && limits.max_path_depth <= 256
        && limits.max_total_path_components > 0 && limits.max_total_path_components <= 1'000'000
        && limits.max_total_string_code_units > 0 && limits.max_total_string_code_units <= 1'048'576
        && limits.max_value_code_units > 0 && limits.max_value_code_units <= 1'048'576
        && limits.max_total_value_code_units > 0 && limits.max_total_value_code_units <= 1'048'576
        && limits.max_url_bytes > 0 && limits.max_url_bytes <= 16 * 1024
        && limits.max_origin_bytes > 0 && limits.max_origin_bytes <= 16 * 1024
        && limits.max_wire_bytes > 0 && limits.max_wire_bytes <= 8 * 1024 * 1024;
}

static bool valid_id(CrossProcessId id)
{
    return id.namespace_id > 0 && id.local_id > 0;
}

static size_t decimal_digit_count(u16 value)
{
    size_t digits = 1;
    while (value >= 10) {
        value /= 10;
        ++digits;
    }
    return digits;
}

static size_t ipv4_serialized_size(AK::IPv4Address const& address)
{
    size_t size = 3; // Dots between four octets.
    auto value = address.to_u32();
    for (size_t index = 0; index < 4; ++index) {
        auto octet = (value >> (24 - index * 8)) & 0xff;
        size += octet >= 100 ? 3 : octet >= 10 ? 2
                                               : 1;
    }
    return size;
}

static size_t ipv6_serialized_size(AK::IPv6Address const& address)
{
    Optional<size_t> compressed_start;
    size_t longest_zero_run = 1;
    for (size_t index = 0; index < 8;) {
        if (address[index] != 0) {
            ++index;
            continue;
        }
        auto start = index;
        while (index < 8 && address[index] == 0)
            ++index;
        auto run_length = index - start;
        if (run_length > longest_zero_run) {
            longest_zero_run = run_length;
            compressed_start = start;
        }
    }

    size_t size = 2; // Brackets around the serialized IPv6 address.
    bool ignore_compressed_zeroes = false;
    for (size_t index = 0; index < 8; ++index) {
        if (ignore_compressed_zeroes && address[index] == 0)
            continue;
        if (ignore_compressed_zeroes)
            ignore_compressed_zeroes = false;
        if (compressed_start == index) {
            size += index == 0 ? 2 : 1; // `::` at the beginning, otherwise the separator `:`.
            ignore_compressed_zeroes = true;
            continue;
        }
        auto piece = address[index];
        size += piece >= 0x1000 ? 4 : piece >= 0x100 ? 3
            : piece >= 0x10                          ? 2
                                                     : 1;
        if (index != 7)
            ++size;
    }
    return size;
}

static Optional<size_t> serialized_host_size(URL::Host const& host)
{
    return host.value().visit([](auto const& host_part) -> size_t {
        if constexpr (requires { host_part.bytes(); })
            return host_part.bytes().size();
        else if constexpr (requires { host_part.value.bytes(); })
            return host_part.value.bytes().size();
        else if constexpr (requires { host_part.to_u32(); })
            return ipv4_serialized_size(host_part);
        else
            return ipv6_serialized_size(host_part);
    });
}

static Optional<size_t> origin_serialization_size(URL::Origin const& origin)
{
    if (origin.is_opaque())
        return 4;
    auto host_size = serialized_host_size(origin.host());
    if (!host_size.has_value())
        return {};
    auto scheme_size = origin.scheme().has_value() ? origin.scheme()->bytes().size() : 0;
    auto size = Checked<size_t> { scheme_size } + Checked<size_t> { 3 } + Checked<size_t> { *host_size };
    if (origin.port().has_value())
        size += Checked<size_t> { 1 + decimal_digit_count(*origin.port()) };
    if (size.has_overflow())
        return {};
    return size.value();
}

static bool add_bounded(size_t& total, size_t increment, size_t maximum)
{
    auto sum = Checked<size_t> { total } + Checked<size_t> { increment };
    if (sum.has_overflow() || sum.value() > maximum)
        return false;
    total = sum.value();
    return true;
}

static ErrorOr<void> validate_identity(FrameIdentity const&, Limits);

// Bound every collection and payload that validate_form_state_page_reply() will
// copy into its structural mirror. This pass grows no vectors; URL/Origin length
// checks use the native serializers, whose temporary strings are capped afterward.
static ErrorOr<void> preflight_form_state_reply_copy_bound(FormStructureObservation::FormStatePageReply const& reply, Limits limits)
{
    size_t total_controls = 0;
    size_t total_options = 0;
    size_t total_saved_fields = 0;
    size_t total_value_code_units = 0;
    size_t total_path_components = 0;
    size_t total_string_code_units = 0;
    size_t estimated_wire_bytes = 128;

    auto account_string = [&](size_t length) {
        auto byte_length = Checked<size_t> { length } * Checked<size_t> { sizeof(char16_t) };
        return !byte_length.has_overflow()
            && add_bounded(total_string_code_units, length, limits.max_total_string_code_units)
            && add_bounded(estimated_wire_bytes, byte_length.value(), limits.max_wire_bytes);
    };

    for (auto const& frame : reply.frames) {
        TRY(validate_identity(frame.identity, limits));
        auto serialized_url = frame.identity.document_url.serialize();
        auto serialized_origin = frame.identity.document_origin.serialize();
        auto url_bytes = serialized_url.bytes().size();
        auto origin_bytes = serialized_origin.bytes().size();
        if (frame.controls.size() > limits.max_controls_per_frame
            || frame.visited_node_count > limits.max_visited_nodes_per_frame
            || !add_bounded(total_controls, frame.controls.size(), limits.max_total_controls)
            || !add_bounded(estimated_wire_bytes, 256, limits.max_wire_bytes)
            || !add_bounded(estimated_wire_bytes, url_bytes, limits.max_wire_bytes)
            || !add_bounded(estimated_wire_bytes, origin_bytes, limits.max_wire_bytes)
            || !account_string(frame.identity.history_entry_identity.navigation_api_id.length_in_code_units()))
            return Error::from_string_literal("Form-state reply exceeds copy preflight bounds");

        for (auto const& captured : frame.controls) {
            auto const& witness = captured.witness;
            if (witness.element.child_node_path.is_empty() || witness.element.child_node_path.size() > limits.max_path_depth
                || !add_bounded(total_path_components, witness.element.child_node_path.size(), limits.max_total_path_components)
                || !account_string(witness.element.namespace_uri.has_value() ? witness.element.namespace_uri->length_in_code_units() : 0)
                || !account_string(witness.element.local_name.length_in_code_units())
                || !account_string(witness.element.id_attribute.has_value() ? witness.element.id_attribute->length_in_code_units() : 0)
                || !account_string(witness.element.name_attribute.has_value() ? witness.element.name_attribute->length_in_code_units() : 0)
                || !account_string(witness.element.input_type.has_value() ? witness.element.input_type->length_in_code_units() : 0)
                || !account_string(witness.element.autocomplete_attribute.has_value() ? witness.element.autocomplete_attribute->length_in_code_units() : 0)
                || witness.options.size() > limits.max_options_per_select
                || !add_bounded(total_options, witness.options.size(), limits.max_total_options)
                || !add_bounded(estimated_wire_bytes, 128 + witness.element.child_node_path.size() * sizeof(u32), limits.max_wire_bytes))
                return Error::from_string_literal("Form-state control exceeds copy preflight bounds");

            for (auto const& option : witness.options) {
                if (option.child_node_path.is_empty() || option.child_node_path.size() > limits.max_path_depth
                    || !add_bounded(total_path_components, option.child_node_path.size(), limits.max_total_path_components)
                    || !account_string(option.id_attribute.has_value() ? option.id_attribute->length_in_code_units() : 0)
                    || !account_string(option.value_attribute.has_value() ? option.value_attribute->length_in_code_units() : 0)
                    || !account_string(option.label_attribute.has_value() ? option.label_attribute->length_in_code_units() : 0)
                    || !add_bounded(estimated_wire_bytes, 32 + option.child_node_path.size() * sizeof(u32), limits.max_wire_bytes))
                    return Error::from_string_literal("Form-state option exceeds copy preflight bounds");
            }

            if (captured.disposition != FormStructureObservation::StateDisposition::DefaultState
                && captured.disposition != FormStructureObservation::StateDisposition::SavedField)
                return Error::from_string_literal("Form-state disposition is invalid");
            if ((captured.disposition == FormStructureObservation::StateDisposition::DefaultState) != !captured.state.has_value())
                return Error::from_string_literal("Form-state disposition and field payload are inconsistent");
            if (!captured.state.has_value())
                continue;
            if (!add_bounded(total_saved_fields, 1, limits.max_saved_fields)
                || !add_bounded(estimated_wire_bytes, 64, limits.max_wire_bytes))
                return Error::from_string_literal("Form-state saved-field count exceeds its preflight bound");

            auto const& state = captured.state.value();
            if (state.value.has_value()) {
                auto length = state.value->length_in_code_units();
                auto byte_length = Checked<size_t> { length } * Checked<size_t> { sizeof(char16_t) };
                if (length > limits.max_value_code_units || byte_length.has_overflow()
                    || !add_bounded(total_value_code_units, length, limits.max_total_value_code_units)
                    || !add_bounded(estimated_wire_bytes, byte_length.value(), limits.max_wire_bytes))
                    return Error::from_string_literal("Form-state value exceeds its copy preflight bound");
            }
            auto selected_indexes_bytes = Checked<size_t> { state.selected_option_indexes.size() } * Checked<size_t> { sizeof(u32) };
            if (state.selected_option_indexes.size() > limits.max_options_per_select || selected_indexes_bytes.has_overflow()
                || !add_bounded(estimated_wire_bytes, selected_indexes_bytes.value(), limits.max_wire_bytes))
                return Error::from_string_literal("Form-state selected indexes exceed their copy preflight bound");
        }
    }
    return {};
}

static bool valid_status(Status status)
{
    return status == Status::Complete || status == Status::Unsupported || status == Status::DocumentMismatch || status == Status::LimitExceeded;
}

static bool valid_unsupported_reason(UnsupportedReason reason)
{
    return to_underlying(reason) <= to_underlying(UnsupportedReason::UnsupportedInputType);
}

static bool valid_kind(Kind kind)
{
    return kind == Kind::TextValue || kind == Kind::Checkedness || kind == Kind::SelectSelection;
}

static bool structural_path_precedes(Vector<u32> const& left, Vector<u32> const& right)
{
    auto common = min(left.size(), right.size());
    for (size_t index = 0; index < common; ++index) {
        if (left[index] != right[index])
            return left[index] < right[index];
    }
    return left.size() < right.size();
}

static ErrorOr<void> validate_identity(FrameIdentity const& identity, Limits limits)
{
    if (identity.page_id.value() == 0 || !valid_id(identity.navigable_id) || !valid_id(identity.document_id)
        || !valid_id(identity.history_entry_identity.document_state_id) || identity.traversal_ordinal >= limits.max_frames
        || identity.document_url.serialize().is_empty())
        return Error::from_string_literal("Form structure frame identity is invalid");
    auto serialized_url = identity.document_url.serialize();
    if (serialized_url.bytes().size() > limits.max_url_bytes)
        return Error::from_string_literal("Form structure document URL exceeds its bound");
    auto origin_size = origin_serialization_size(identity.document_origin);
    if (!origin_size.has_value() || *origin_size > limits.max_origin_bytes)
        return Error::from_string_literal("Form structure document Origin exceeds its pre-serialization bound");
    auto serialized_origin = identity.document_origin.serialize();
    if (serialized_origin.bytes().size() > limits.max_origin_bytes)
        return Error::from_string_literal("Form structure document Origin exceeds its bound");
    return {};
}

static ErrorOr<void> validate_option(Option const& option, Limits limits, size_t& path_components, size_t& string_code_units)
{
    if (option.child_node_path.is_empty() || option.child_node_path.size() > limits.max_path_depth
        || !add_bounded(path_components, option.child_node_path.size(), limits.max_total_path_components))
        return Error::from_string_literal("Form structure option path exceeds its bound");
    for (auto const* value : { &option.id_attribute, &option.value_attribute, &option.label_attribute }) {
        if (value->has_value() && !add_bounded(string_code_units, value->value().length_in_code_units(), limits.max_total_string_code_units))
            return Error::from_string_literal("Form structure option strings exceed their bound");
    }
    return {};
}

static bool account_string_size(size_t code_units, size_t& string_code_units, size_t& estimated_wire_bytes, FormStructureObservation::Limits limits)
{
    if (!add_bounded(string_code_units, code_units, limits.max_total_string_code_units))
        return false;
    auto bytes = Checked<size_t> { code_units } * Checked<size_t> { 2 };
    return !bytes.has_overflow() && add_bounded(estimated_wire_bytes, bytes.value(), limits.max_wire_bytes);
}

static bool account_frame_collection(FormStructureObservation::Frame const& frame, size_t& total_visited_nodes, size_t& total_controls, size_t& total_options, size_t& path_components, size_t& string_code_units, size_t& estimated_wire_bytes, FormStructureObservation::Limits limits)
{
    if (!add_bounded(total_visited_nodes, frame.visited_node_count, limits.max_total_visited_nodes)
        || !add_bounded(total_controls, frame.controls.size(), limits.max_total_controls)
        || !add_bounded(estimated_wire_bytes, 256, limits.max_wire_bytes))
        return false;
    auto url_size = frame.identity.document_url.serialize().bytes().size();
    auto origin_size_bound = origin_serialization_size(frame.identity.document_origin);
    if (!origin_size_bound.has_value() || *origin_size_bound > limits.max_origin_bytes)
        return false;
    auto serialized_origin = frame.identity.document_origin.serialize();
    auto serialized_origin_size = serialized_origin.bytes().size();
    auto entry_size = frame.identity.history_entry_identity.navigation_api_id.length_in_code_units();
    if (!add_bounded(estimated_wire_bytes, url_size, limits.max_wire_bytes)
        || !add_bounded(estimated_wire_bytes, serialized_origin_size, limits.max_wire_bytes)
        || !account_string_size(entry_size, string_code_units, estimated_wire_bytes, limits))
        return false;

    for (auto const& control : frame.controls) {
        if (!add_bounded(path_components, control.child_node_path.size(), limits.max_total_path_components)
            || !add_bounded(estimated_wire_bytes, 128 + control.child_node_path.size() * sizeof(u32), limits.max_wire_bytes)
            || !account_string_size(control.local_name.length_in_code_units(), string_code_units, estimated_wire_bytes, limits))
            return false;
        if (control.namespace_uri.has_value() && !account_string_size(control.namespace_uri->length_in_code_units(), string_code_units, estimated_wire_bytes, limits))
            return false;
        for (auto const* value : { &control.id_attribute, &control.name_attribute }) {
            if (value->has_value() && !account_string_size(value->value().length_in_code_units(), string_code_units, estimated_wire_bytes, limits))
                return false;
        }
        if (control.input_type.has_value() && !account_string_size(control.input_type->length_in_code_units(), string_code_units, estimated_wire_bytes, limits))
            return false;
        for (auto const& option : control.options) {
            if (!add_bounded(total_options, 1, limits.max_total_options))
                return false;
            if (!add_bounded(path_components, option.child_node_path.size(), limits.max_total_path_components)
                || !add_bounded(estimated_wire_bytes, 32 + option.child_node_path.size() * sizeof(u32), limits.max_wire_bytes))
                return false;
            for (auto const* value : { &option.id_attribute, &option.value_attribute, &option.label_attribute }) {
                if (value->has_value() && !account_string_size(value->value().length_in_code_units(), string_code_units, estimated_wire_bytes, limits))
                    return false;
            }
        }
    }
    return true;
}

ErrorOr<void> FormStructureObservation::validate_frame(Frame const& frame, Limits limits)
{
    if (!valid_limits(limits))
        return Error::from_string_literal("Form structure limits are outside hard bounds");
    TRY(validate_identity(frame.identity, limits));
    if (!valid_status(frame.status) || !valid_unsupported_reason(frame.unsupported_reason)
        || frame.visited_node_count > limits.max_visited_nodes_per_frame
        || frame.controls.size() > limits.max_controls_per_frame)
        return Error::from_string_literal("Form structure frame status or size is invalid");
    if (frame.status != Status::Complete && !frame.controls.is_empty())
        return Error::from_string_literal("Incomplete form structure frame contains partial controls");
    if ((frame.status == Status::Complete && frame.unsupported_reason != UnsupportedReason::None)
        || (frame.status == Status::Unsupported && frame.unsupported_reason == UnsupportedReason::None)
        || ((frame.status == Status::DocumentMismatch || frame.status == Status::LimitExceeded) && frame.unsupported_reason != UnsupportedReason::None))
        return Error::from_string_literal("Form structure unsupported reason does not match status");

    size_t path_components = 0;
    size_t string_code_units = 0;
    size_t previous_tree_order_index = 0;
    bool has_previous_control = false;
    for (auto const& control : frame.controls) {
        if (!valid_kind(control.kind) || control.child_node_path.is_empty() || control.child_node_path.size() > limits.max_path_depth
            || !add_bounded(path_components, control.child_node_path.size(), limits.max_total_path_components)
            || (has_previous_control && control.tree_order_index <= previous_tree_order_index))
            return Error::from_string_literal("Form structure control order or path is invalid");
        previous_tree_order_index = control.tree_order_index;
        has_previous_control = true;

        if (control.local_name.is_empty())
            return Error::from_string_literal("Form structure control has no local name");
        if (!add_bounded(string_code_units, control.local_name.length_in_code_units(), limits.max_total_string_code_units))
            return Error::from_string_literal("Form structure strings exceed their bound");
        if (control.namespace_uri.has_value() && !add_bounded(string_code_units, control.namespace_uri->length_in_code_units(), limits.max_total_string_code_units))
            return Error::from_string_literal("Form structure strings exceed their bound");
        for (auto const* value : { &control.id_attribute, &control.name_attribute }) {
            if (value->has_value() && !add_bounded(string_code_units, value->value().length_in_code_units(), limits.max_total_string_code_units))
                return Error::from_string_literal("Form structure strings exceed their bound");
        }
        if (control.input_type.has_value() && !add_bounded(string_code_units, control.input_type->length_in_code_units(), limits.max_total_string_code_units))
            return Error::from_string_literal("Form structure strings exceed their bound");

        if (control.kind != Kind::SelectSelection && !control.options.is_empty())
            return Error::from_string_literal("Non-select form control contains options");
        if (control.kind != Kind::Checkedness && (control.radio_group_first_member_tree_order_index.has_value() || control.radio_group_member_count != 0))
            return Error::from_string_literal("Non-checked form control contains radio-group metadata");
        if (control.radio_group_member_count == 0 && control.radio_group_first_member_tree_order_index.has_value())
            return Error::from_string_literal("Radio-group first member is present for an empty group");
        if (control.radio_group_member_count > 0 && (!control.radio_group_first_member_tree_order_index.has_value() || control.radio_group_first_member_tree_order_index.value() > control.tree_order_index))
            return Error::from_string_literal("Radio-group metadata is inconsistent");
        if (control.options.size() > limits.max_options_per_select)
            return Error::from_string_literal("Form structure select option count exceeds its bound");
        for (auto const& option : control.options)
            TRY(validate_option(option, limits, path_components, string_code_units));
    }
    return {};
}

ErrorOr<void> FormStructureObservation::validate_page_reply(PageReply const& reply, Limits limits)
{
    if (reply.session_scope_id == 0 || reply.session_tab_id <= 0 || reply.host_generation == 0 || reply.operation_nonce == 0 || reply.source_page_id.value() == 0
        || !valid_limits(limits)
        || reply.frames.is_empty() || reply.frames.size() > limits.max_frames)
        return Error::from_string_literal("Form structure page reply identity or limits are invalid");

    size_t total_controls = 0;
    size_t total_options = 0;
    size_t total_visited_nodes = 0;
    size_t total_path_components = 0;
    size_t total_string_code_units = 0;
    size_t estimated_wire_bytes = 64;
    u32 previous_ordinal = 0;
    bool has_previous_frame = false;
    for (auto const& frame : reply.frames) {
        TRY(validate_frame(frame, limits));
        if (frame.identity.page_id != reply.source_page_id || (has_previous_frame && frame.identity.traversal_ordinal <= previous_ordinal))
            return Error::from_string_literal("Form structure reply has a wrong page or unordered frame partition");
        previous_ordinal = frame.identity.traversal_ordinal;
        has_previous_frame = true;
        if (!account_frame_collection(frame, total_visited_nodes, total_controls, total_options, total_path_components, total_string_code_units, estimated_wire_bytes, limits))
            return Error::from_string_literal("Form structure reply aggregate exceeds its bound");
    }
    return {};
}

ErrorOr<void> FormStructureObservation::validate_capture_request(CaptureRequest const& request, Limits limits)
{
    if (request.session_scope_id == 0 || request.session_tab_id <= 0 || request.host_generation == 0 || request.operation_nonce == 0
        || !valid_limits(limits) || request.pages.is_empty() || request.pages.size() > limits.max_frames
        || request.total_visited_node_budget == 0 || request.total_visited_node_budget > limits.max_total_visited_nodes)
        return Error::from_string_literal("Form structure capture request identity or limits are invalid");

    size_t total_frames = 0;
    size_t total_budget = 0;
    size_t total_path_components = 0;
    size_t total_string_code_units = 0;
    size_t estimated_wire_bytes = 64;
    Vector<CrossProcessId> navigable_ids;
    Vector<CrossProcessId> document_ids;
    for (size_t page_index = 0; page_index < request.pages.size(); ++page_index) {
        auto const& page = request.pages[page_index];
        if (page.page_id.value() == 0 || page.frames.is_empty()
            || !add_bounded(estimated_wire_bytes, 32, limits.max_wire_bytes))
            return Error::from_string_literal("Form structure capture page partition is invalid");
        for (size_t previous_page = 0; previous_page < page_index; ++previous_page) {
            if (request.pages[previous_page].page_id == page.page_id)
                return Error::from_string_literal("Form structure capture request repeats a page");
        }
        u32 previous_ordinal = 0;
        bool has_previous_ordinal = false;
        for (size_t frame_index = 0; frame_index < page.frames.size(); ++frame_index) {
            auto const& frame_request = page.frames[frame_index];
            auto const& identity = frame_request.identity;
            if (identity.page_id != page.page_id || (has_previous_ordinal && identity.traversal_ordinal <= previous_ordinal)
                || frame_request.max_visited_node_count == 0 || frame_request.max_visited_node_count > limits.max_visited_nodes_per_frame
                || !add_bounded(total_frames, 1, limits.max_frames)
                || !add_bounded(total_budget, frame_request.max_visited_node_count, request.total_visited_node_budget))
                return Error::from_string_literal("Form structure capture frame partition or budget is invalid");
            previous_ordinal = identity.traversal_ordinal;
            has_previous_ordinal = true;
            TRY(validate_identity(identity, limits));
            if (navigable_ids.contains_slow(identity.navigable_id) || document_ids.contains_slow(identity.document_id))
                return Error::from_string_literal("Form structure capture request contains duplicate frame identities");
            navigable_ids.append(identity.navigable_id);
            document_ids.append(identity.document_id);
            Frame identity_frame { .identity = identity };
            size_t ignored_visited_nodes = 0;
            size_t ignored_controls = 0;
            size_t ignored_options = 0;
            if (!account_frame_collection(identity_frame, ignored_visited_nodes, ignored_controls, ignored_options, total_path_components, total_string_code_units, estimated_wire_bytes, limits))
                return Error::from_string_literal("Form structure capture identity exceeds its wire bound");
            if (!add_bounded(estimated_wire_bytes, sizeof(size_t), limits.max_wire_bytes))
                return Error::from_string_literal("Form structure capture request exceeds its wire bound");
        }
    }
    if (total_budget > request.total_visited_node_budget)
        return Error::from_string_literal("Form structure capture frame budgets exceed the operation budget");
    for (size_t ordinal = 0; ordinal < total_frames; ++ordinal) {
        bool found = false;
        for (auto const& page : request.pages) {
            if (page.frames.find_if([&](auto const& candidate) { return candidate.identity.traversal_ordinal == ordinal; }) != page.frames.end()) {
                found = true;
                break;
            }
        }
        if (!found)
            return Error::from_string_literal("Form structure capture request ordinals are not globally contiguous");
    }
    return {};
}

ErrorOr<void> FormStructureObservation::validate_activity_page_request(ActivityPageRequest const& request, Limits limits)
{
    if (request.session_window_id <= 0 || request.session_scope_id == 0 || request.session_tab_id <= 0
        || request.host_generation == 0 || request.operation_nonce == 0 || request.source_page_id.value() == 0
        || !valid_limits(limits) || request.frames.is_empty() || request.frames.size() > limits.max_frames
        || request.total_visited_node_budget == 0 || request.total_visited_node_budget > limits.max_total_visited_nodes)
        return Error::from_string_literal("Form activity request identity or limits are invalid");

    size_t total_budget = 0;
    size_t estimated_wire_bytes = 128;
    Vector<CrossProcessId> navigable_ids;
    Vector<CrossProcessId> document_ids;
    for (size_t index = 0; index < request.frames.size(); ++index) {
        auto const& frame = request.frames[index];
        TRY(validate_identity(frame.identity, limits));
        if (frame.identity.page_id != request.source_page_id
            || (index > 0 && frame.identity.traversal_ordinal <= request.frames[index - 1].identity.traversal_ordinal)
            || frame.max_visited_node_count == 0 || frame.max_visited_node_count > limits.max_visited_nodes_per_frame
            || !add_bounded(total_budget, frame.max_visited_node_count, request.total_visited_node_budget)
            || navigable_ids.contains_slow(frame.identity.navigable_id) || document_ids.contains_slow(frame.identity.document_id))
            return Error::from_string_literal("Form activity frame partition or budget is invalid");
        navigable_ids.append(frame.identity.navigable_id);
        document_ids.append(frame.identity.document_id);
        Frame identity_frame { .identity = frame.identity };
        size_t ignored_visited_nodes = 0;
        size_t ignored_controls = 0;
        size_t ignored_options = 0;
        size_t ignored_paths = 0;
        size_t ignored_strings = 0;
        if (!account_frame_collection(identity_frame, ignored_visited_nodes, ignored_controls, ignored_options, ignored_paths, ignored_strings, estimated_wire_bytes, limits)
            || !add_bounded(estimated_wire_bytes, sizeof(size_t), limits.max_wire_bytes))
            return Error::from_string_literal("Form activity request exceeds its wire bound");
    }
    return {};
}

ErrorOr<void> FormStructureObservation::validate_activity_page_reply(ActivityPageReply const& reply, Limits limits)
{
    if (reply.session_window_id <= 0 || reply.session_scope_id == 0 || reply.session_tab_id <= 0
        || reply.host_generation == 0 || reply.operation_nonce == 0 || reply.source_page_id.value() == 0
        || !valid_limits(limits) || reply.frames.is_empty() || reply.frames.size() > limits.max_frames)
        return Error::from_string_literal("Form activity reply identity or limits are invalid");

    size_t estimated_wire_bytes = 128;
    u32 previous_ordinal = 0;
    bool has_previous = false;
    Vector<CrossProcessId> navigable_ids;
    Vector<CrossProcessId> document_ids;
    for (auto const& frame : reply.frames) {
        TRY(validate_identity(frame.identity, limits));
        if (frame.identity.page_id != reply.source_page_id
            || (has_previous && frame.identity.traversal_ordinal <= previous_ordinal)
            || !valid_status(frame.status) || !valid_unsupported_reason(frame.unsupported_reason)
            || navigable_ids.contains_slow(frame.identity.navigable_id) || document_ids.contains_slow(frame.identity.document_id))
            return Error::from_string_literal("Form activity reply has an invalid frame identity or status");
        if ((frame.status == Status::Complete && frame.unsupported_reason != UnsupportedReason::None)
            || (frame.status == Status::Unsupported && frame.unsupported_reason == UnsupportedReason::None)
            || ((frame.status == Status::DocumentMismatch || frame.status == Status::LimitExceeded) && frame.unsupported_reason != UnsupportedReason::None)
            || (frame.status != Status::Complete && frame.has_dirty_fields))
            return Error::from_string_literal("Form activity status and unsupported reason are inconsistent");
        previous_ordinal = frame.identity.traversal_ordinal;
        has_previous = true;
        navigable_ids.append(frame.identity.navigable_id);
        document_ids.append(frame.identity.document_id);
        Frame identity_frame { .identity = frame.identity };
        size_t ignored_visited_nodes = 0;
        size_t ignored_controls = 0;
        size_t ignored_options = 0;
        size_t ignored_paths = 0;
        size_t ignored_strings = 0;
        if (!account_frame_collection(identity_frame, ignored_visited_nodes, ignored_controls, ignored_options, ignored_paths, ignored_strings, estimated_wire_bytes, limits)
            || !add_bounded(estimated_wire_bytes, 8, limits.max_wire_bytes))
            return Error::from_string_literal("Form activity reply exceeds its wire bound");
    }
    return {};
}

static ErrorOr<void> validate_shared_control_witness(FormControlWitness const& control, Limits limits, size_t& path_components, size_t& string_code_units, size_t& options_count, size_t& estimated_wire_bytes)
{
    if (to_underlying(control.kind) > to_underlying(FormControlKind::SelectMultiple)
        || control.element.child_node_path.is_empty() || control.element.child_node_path.size() > limits.max_path_depth
        || !add_bounded(path_components, control.element.child_node_path.size(), limits.max_total_path_components)
        || control.element.local_name.is_empty())
        return Error::from_string_literal("Structural form control witness is invalid or over its path bound");
    if (!account_string_size(control.element.local_name.length_in_code_units(), string_code_units, estimated_wire_bytes, limits)
        || (control.element.namespace_uri.has_value() && !account_string_size(control.element.namespace_uri->length_in_code_units(), string_code_units, estimated_wire_bytes, limits)))
        return Error::from_string_literal("Structural form control strings exceed their bound");
    for (auto const* value : { &control.element.id_attribute, &control.element.name_attribute, &control.element.input_type, &control.element.autocomplete_attribute }) {
        if (value->has_value() && !account_string_size(value->value().length_in_code_units(), string_code_units, estimated_wire_bytes, limits))
            return Error::from_string_literal("Structural form control attributes exceed their bound");
    }
    if (control.element.autocomplete_attribute.has_value() && FormStructureObservation::has_sensitive_autocomplete_token(control.element.autocomplete_attribute->utf16_view()))
        return Error::from_string_literal("Structural form control has a sensitive autocomplete token");
    if (control.kind != FormControlKind::SelectOne && control.kind != FormControlKind::SelectMultiple && !control.options.is_empty())
        return Error::from_string_literal("Non-select structural control has options");
    if (control.kind != FormControlKind::Radio && (control.radio_group_first_member_tree_order_index.has_value() || control.radio_group_member_count != 0))
        return Error::from_string_literal("Non-radio structural control has radio-group metadata");
    if ((control.radio_group_member_count == 0) != !control.radio_group_first_member_tree_order_index.has_value()
        || (control.radio_group_member_count > 0 && control.radio_group_first_member_tree_order_index.value() > control.tree_order_index))
        return Error::from_string_literal("Structural radio-group metadata is inconsistent");
    if (control.options.size() > limits.max_options_per_select || !add_bounded(options_count, control.options.size(), limits.max_total_options))
        return Error::from_string_literal("Structural form options exceed their bounds");
    Optional<Vector<u32>> previous_option_path;
    for (auto const& option : control.options) {
        if (option.child_node_path.is_empty() || option.child_node_path.size() > limits.max_path_depth
            || !add_bounded(path_components, option.child_node_path.size(), limits.max_total_path_components)
            || !add_bounded(estimated_wire_bytes, 32 + option.child_node_path.size() * sizeof(u32), limits.max_wire_bytes)
            || (previous_option_path.has_value() && !structural_path_precedes(*previous_option_path, option.child_node_path)))
            return Error::from_string_literal("Structural option path exceeds its bound");
        previous_option_path = option.child_node_path;
        for (auto const* value : { &option.id_attribute, &option.value_attribute, &option.label_attribute }) {
            if (value->has_value() && !account_string_size(value->value().length_in_code_units(), string_code_units, estimated_wire_bytes, limits))
                return Error::from_string_literal("Structural option attributes exceed their bound");
        }
    }
    if (!add_bounded(estimated_wire_bytes, 160 + control.element.child_node_path.size() * sizeof(u32), limits.max_wire_bytes))
        return Error::from_string_literal("Structural control witness exceeds wire bounds");
    return {};
}

ErrorOr<void> FormStructureObservation::validate_structural_page_request(StructuralPageRequest const& request, Limits limits)
{
    if (request.session_window_id <= 0 || request.session_scope_id == 0 || request.session_tab_id <= 0
        || request.host_generation == 0 || request.operation_nonce == 0 || request.source_page_id.value() == 0
        || !valid_limits(limits) || request.frames.is_empty() || request.frames.size() > limits.max_frames
        || request.total_visited_node_budget == 0 || request.total_visited_node_budget > limits.max_total_visited_nodes)
        return Error::from_string_literal("Structural roster request identity or limits are invalid");
    size_t budget_total = 0;
    size_t estimated_wire_bytes = 128;
    Vector<CrossProcessId> navigable_ids;
    Vector<CrossProcessId> document_ids;
    for (size_t index = 0; index < request.frames.size(); ++index) {
        auto const& frame = request.frames[index];
        TRY(validate_identity(frame.identity, limits));
        if (frame.identity.page_id != request.source_page_id
            || (index > 0 && frame.identity.traversal_ordinal <= request.frames[index - 1].identity.traversal_ordinal)
            || frame.max_visited_node_count == 0 || frame.max_visited_node_count > limits.max_visited_nodes_per_frame
            || !add_bounded(budget_total, frame.max_visited_node_count, request.total_visited_node_budget)
            || navigable_ids.contains_slow(frame.identity.navigable_id) || document_ids.contains_slow(frame.identity.document_id))
            return Error::from_string_literal("Structural roster request partition or budget is invalid");
        navigable_ids.append(frame.identity.navigable_id);
        document_ids.append(frame.identity.document_id);
        Frame identity_frame { .identity = frame.identity };
        size_t visited = 0, controls = 0, options = 0, paths = 0, strings = 0;
        if (!account_frame_collection(identity_frame, visited, controls, options, paths, strings, estimated_wire_bytes, limits)
            || !add_bounded(estimated_wire_bytes, sizeof(size_t), limits.max_wire_bytes))
            return Error::from_string_literal("Structural roster request exceeds wire bounds");
    }
    if (budget_total != request.total_visited_node_budget)
        return Error::from_string_literal("Structural roster request total budget does not match its frame allocations");
    return {};
}

ErrorOr<void> FormStructureObservation::validate_structural_page_reply(StructuralPageReply const& reply, Limits limits)
{
    if (reply.session_window_id <= 0 || reply.session_scope_id == 0 || reply.session_tab_id <= 0
        || reply.host_generation == 0 || reply.operation_nonce == 0 || reply.source_page_id.value() == 0
        || !valid_limits(limits) || reply.frames.is_empty() || reply.frames.size() > limits.max_frames)
        return Error::from_string_literal("Structural roster reply identity or limits are invalid");

    size_t total_controls = 0, total_options = 0, total_nodes = 0, paths = 0, strings = 0, wire_bytes = 128;
    Vector<CrossProcessId> navigable_ids;
    Vector<CrossProcessId> document_ids;
    u32 previous_ordinal = 0;
    bool has_previous = false;
    for (auto const& frame : reply.frames) {
        TRY(validate_identity(frame.identity, limits));
        if (frame.identity.page_id != reply.source_page_id || (has_previous && frame.identity.traversal_ordinal <= previous_ordinal)
            || !valid_status(frame.status) || !valid_unsupported_reason(frame.unsupported_reason)
            || navigable_ids.contains_slow(frame.identity.navigable_id) || document_ids.contains_slow(frame.identity.document_id)
            || frame.visited_node_count > limits.max_visited_nodes_per_frame
            || (frame.status != Status::Complete && !frame.controls.is_empty())
            || (frame.status == Status::Complete && frame.unsupported_reason != UnsupportedReason::None)
            || (frame.status == Status::Unsupported && frame.unsupported_reason == UnsupportedReason::None)
            || ((frame.status == Status::DocumentMismatch || frame.status == Status::LimitExceeded) && frame.unsupported_reason != UnsupportedReason::None))
            return Error::from_string_literal("Structural roster frame identity, status, or contents are invalid");
        if (frame.controls.size() > limits.max_controls_per_frame
            || !add_bounded(total_controls, frame.controls.size(), limits.max_total_controls)
            || !add_bounded(total_nodes, frame.visited_node_count, limits.max_total_visited_nodes)
            || !add_bounded(wire_bytes, 256, limits.max_wire_bytes))
            return Error::from_string_literal("Structural roster aggregate exceeds its bounds");
        navigable_ids.append(frame.identity.navigable_id);
        document_ids.append(frame.identity.document_id);
        previous_ordinal = frame.identity.traversal_ordinal;
        has_previous = true;
        Frame identity_frame { .identity = frame.identity };
        size_t ignored_nodes = 0, ignored_controls = 0, ignored_options = 0, ignored_paths = 0, ignored_strings = 0;
        if (!account_frame_collection(identity_frame, ignored_nodes, ignored_controls, ignored_options, ignored_paths, ignored_strings, wire_bytes, limits))
            return Error::from_string_literal("Structural roster frame identity exceeds aggregate bounds");
        Optional<size_t> previous_order;
        Optional<Vector<u32>> previous_path;
        for (auto const& control : frame.controls) {
            TRY(validate_shared_control_witness(control, limits, paths, strings, total_options, wire_bytes));
            if (previous_order.has_value() && control.tree_order_index <= *previous_order)
                return Error::from_string_literal("Structural roster controls are duplicated or out of order");
            if (previous_path.has_value() && !structural_path_precedes(*previous_path, control.element.child_node_path))
                return Error::from_string_literal("Structural roster element paths are duplicated or out of order");
            previous_order = control.tree_order_index;
            previous_path = control.element.child_node_path;
        }
    }
    return {};
}

ErrorOr<void> FormStructureObservation::validate_form_state_page_reply(FormStatePageReply const& reply, Limits limits)
{
    if (reply.session_window_id <= 0 || reply.session_scope_id == 0 || reply.session_tab_id <= 0
        || reply.host_generation == 0 || reply.operation_nonce == 0 || reply.source_page_id.value() == 0
        || !valid_limits(limits) || reply.frames.is_empty() || reply.frames.size() > limits.max_frames)
        return Error::from_string_literal("Form-state capture reply identity or limits are invalid");

    TRY(preflight_form_state_reply_copy_bound(reply, limits));

    StructuralPageReply structural_reply {
        .session_window_id = reply.session_window_id,
        .session_scope_id = reply.session_scope_id,
        .session_tab_id = reply.session_tab_id,
        .host_generation = reply.host_generation,
        .operation_nonce = reply.operation_nonce,
        .source_page_id = reply.source_page_id,
        .frames = {},
    };
    TRY(structural_reply.frames.try_ensure_capacity(reply.frames.size()));
    auto component_wire_limit = limits.max_wire_bytes / 2;
    auto structural_limits = limits;
    structural_limits.max_wire_bytes = component_wire_limit;
    size_t total_saved_fields = 0;
    size_t total_value_code_units = 0;
    size_t estimated_state_wire_bytes = 128;
    for (auto const& frame : reply.frames) {
        if (!add_bounded(estimated_state_wire_bytes, 32, component_wire_limit))
            return Error::from_string_literal("Form-state frame metadata exceeds its wire bound");
        StructuralFrame structural_frame {
            .identity = frame.identity,
            .status = frame.status,
            .unsupported_reason = frame.unsupported_reason,
            .visited_node_count = frame.visited_node_count,
            .controls = {},
        };
        TRY(structural_frame.controls.try_ensure_capacity(frame.controls.size()));
        for (auto const& captured : frame.controls) {
            structural_frame.controls.append(captured.witness);
            if (captured.disposition != StateDisposition::DefaultState && captured.disposition != StateDisposition::SavedField)
                return Error::from_string_literal("Form-state disposition is invalid");
            if (!add_bounded(estimated_state_wire_bytes, 2, component_wire_limit))
                return Error::from_string_literal("Form-state disposition metadata exceeds its wire bound");
            if ((captured.disposition == StateDisposition::DefaultState) != !captured.state.has_value())
                return Error::from_string_literal("Form-state disposition and field payload are inconsistent");
            if (captured.disposition == StateDisposition::DefaultState)
                continue;

            if (!add_bounded(total_saved_fields, 1, limits.max_saved_fields)
                || !add_bounded(estimated_state_wire_bytes, 64, component_wire_limit))
                return Error::from_string_literal("Form-state saved-field count exceeds its bound");

            auto const& state = *captured.state;
            auto kind = captured.witness.kind;
            if (kind == FormControlKind::TextInput || kind == FormControlKind::TextArea) {
                if (!state.value.has_value() || state.checked || state.indeterminate || !state.selected_option_indexes.is_empty())
                    return Error::from_string_literal("Text form-state payload has incompatible fields");
                auto value_size = state.value->length_in_code_units();
                if (value_size > limits.max_value_code_units
                    || !add_bounded(total_value_code_units, value_size, limits.max_total_value_code_units))
                    return Error::from_string_literal("Form-state text value exceeds its code-unit bound");
                auto byte_size = Checked<size_t> { value_size } * Checked<size_t> { 2 };
                if (byte_size.has_overflow() || !add_bounded(estimated_state_wire_bytes, byte_size.value(), component_wire_limit))
                    return Error::from_string_literal("Form-state text value exceeds its wire bound");
            } else if (kind == FormControlKind::Checkbox || kind == FormControlKind::Radio) {
                if (state.value.has_value() || !state.selected_option_indexes.is_empty() || (kind == FormControlKind::Radio && state.indeterminate))
                    return Error::from_string_literal("Checkedness form-state payload has incompatible fields");
            } else if (kind == FormControlKind::SelectOne || kind == FormControlKind::SelectMultiple) {
                if (state.value.has_value() || state.checked || state.indeterminate)
                    return Error::from_string_literal("Select form-state payload has incompatible fields");
                Optional<u32> previous_index;
                for (auto option_index : state.selected_option_indexes) {
                    if (option_index >= captured.witness.options.size() || (previous_index.has_value() && option_index <= *previous_index))
                        return Error::from_string_literal("Select form-state option indexes are invalid or unordered");
                    previous_index = option_index;
                }
                auto indexes_size = Checked<size_t> { state.selected_option_indexes.size() } * Checked<size_t> { sizeof(u32) };
                if (indexes_size.has_overflow() || !add_bounded(estimated_state_wire_bytes, indexes_size.value(), component_wire_limit))
                    return Error::from_string_literal("Select form-state indexes exceed their wire bound");
            } else {
                return Error::from_string_literal("Form-state control kind is unsupported");
            }
        }
        structural_reply.frames.append(move(structural_frame));
    }
    TRY(validate_structural_page_reply(structural_reply, structural_limits));
    if (estimated_state_wire_bytes > component_wire_limit)
        return Error::from_string_literal("Form-state reply exceeds its wire bound");

    // If any radio in a named group carries state, every member must carry the
    // same snapshot epoch so the restored group cannot be internally partial.
    for (auto const& frame : reply.frames) {
        for (auto const& control : frame.controls) {
            auto const& witness = control.witness;
            if (witness.kind != FormControlKind::Radio || !witness.radio_group_first_member_tree_order_index.has_value())
                continue;
            bool group_has_saved_state = false;
            size_t group_members = 0;
            for (auto const& member : frame.controls) {
                if (member.witness.kind == FormControlKind::Radio
                    && member.witness.radio_group_first_member_tree_order_index == witness.radio_group_first_member_tree_order_index) {
                    ++group_members;
                    group_has_saved_state |= member.disposition == StateDisposition::SavedField;
                }
            }
            if (group_members != witness.radio_group_member_count)
                return Error::from_string_literal("Form-state radio group is incomplete");
            if (group_has_saved_state) {
                for (auto const& member : frame.controls) {
                    if (member.witness.kind == FormControlKind::Radio
                        && member.witness.radio_group_first_member_tree_order_index == witness.radio_group_first_member_tree_order_index
                        && member.disposition != StateDisposition::SavedField)
                        return Error::from_string_literal("Form-state radio group has a partial saved state");
                }
            }
        }
    }
    return {};
}

bool FormStructureObservation::all_controls_are_default_state(Vector<CapturedControl> const& controls)
{
    for (auto const& control : controls) {
        if (control.disposition != StateDisposition::DefaultState || control.state.has_value())
            return false;
    }
    return true;
}

static bool same_expected_partition(Vector<FormStructureObservationCollector::ExpectedParticipant> const& expected, FormStructureObservation::PageReply const& reply)
{
    size_t frame_index = 0;
    for (auto const& participant : expected) {
        if (participant.identity.page_id != reply.source_page_id)
            continue;
        if (frame_index >= reply.frames.size() || reply.frames[frame_index].identity != participant.identity)
            return false;
        ++frame_index;
    }
    return frame_index == reply.frames.size();
}

ErrorOr<FormStructureObservationCollector> FormStructureObservationCollector::create(Operation operation, Vector<ExpectedParticipant> expected, FormStructureObservation::Limits limits)
{
    if (operation.session_scope_id == 0 || operation.session_tab_id <= 0 || operation.host_generation == 0 || operation.operation_nonce == 0
        || expected.is_empty() || !valid_limits(limits) || expected.size() > limits.max_frames)
        return Error::from_string_literal("Form structure collection context is invalid");

    for (size_t index = 0; index < expected.size(); ++index) {
        TRY(FormStructureObservation::validate_frame({ .identity = expected[index].identity }, limits));
        if (expected[index].identity.traversal_ordinal != index)
            return Error::from_string_literal("Form structure expected ordinals must be globally contiguous");
        for (size_t previous = 0; previous < index; ++previous) {
            auto const& earlier = expected[previous].identity;
            auto const& current = expected[index].identity;
            if (earlier.navigable_id == current.navigable_id || earlier.document_id == current.document_id)
                return Error::from_string_literal("Form structure expected partition contains duplicate identities");
        }
    }
    return FormStructureObservationCollector { operation, move(expected), limits };
}

void FormStructureObservationCollector::fail()
{
    m_terminal = true;
    m_replies.clear();
}

ErrorOr<void> FormStructureObservationCollector::accept_page_reply(FormStructureObservation::PageReply reply)
{
    if (m_terminal)
        return Error::from_string_literal("Form structure collection is already terminal");
    if (reply.session_scope_id != m_operation.session_scope_id || reply.session_tab_id != m_operation.session_tab_id
        || reply.host_generation != m_operation.host_generation || reply.operation_nonce != m_operation.operation_nonce) {
        fail();
        return Error::from_string_literal("Form structure reply belongs to another or stale operation");
    }
    auto validation = FormStructureObservation::validate_page_reply(reply, m_limits);
    if (validation.is_error()) {
        fail();
        return validation.release_error();
    }
    if (!same_expected_partition(m_expected, reply)) {
        fail();
        return Error::from_string_literal("Form structure reply does not exactly cover its expected page partition");
    }
    if (reply.frames.find_if([](auto const& frame) { return frame.status != FormStructureObservation::Status::Complete; }) != reply.frames.end()) {
        fail();
        return Error::from_string_literal("Form structure page reported an incomplete or unsupported document");
    }
    if (m_replies.find_if([&](auto const& existing) { return existing.source_page_id == reply.source_page_id; }) != m_replies.end()) {
        fail();
        return Error::from_string_literal("Form structure page replied more than once");
    }
    size_t expected_page_count = 0;
    for (auto const& participant : m_expected) {
        if (participant.identity.page_id == reply.source_page_id)
            ++expected_page_count;
    }
    if (expected_page_count == 0) {
        fail();
        return Error::from_string_literal("Form structure reply came from an unexpected page");
    }

    size_t total_controls = 0;
    size_t total_options = 0;
    size_t total_visited_nodes = 0;
    size_t path_components = 0;
    size_t string_code_units = 0;
    size_t estimated_wire_bytes = 0;
    for (auto const& existing_reply : m_replies) {
        for (auto const& frame : existing_reply.frames) {
            if (!account_frame_collection(frame, total_visited_nodes, total_controls, total_options, path_components, string_code_units, estimated_wire_bytes, m_limits)) {
                fail();
                return Error::from_string_literal("Form structure collection aggregate exceeds its bound");
            }
        }
    }
    for (auto const& frame : reply.frames) {
        if (!account_frame_collection(frame, total_visited_nodes, total_controls, total_options, path_components, string_code_units, estimated_wire_bytes, m_limits)) {
            fail();
            return Error::from_string_literal("Form structure collection aggregate exceeds its bound");
        }
    }
    m_replies.append(move(reply));
    return {};
}

ErrorOr<Vector<FormStructureObservation::Frame>> FormStructureObservationCollector::finish(Vector<ExpectedParticipant> const& current_inventory)
{
    if (m_terminal)
        return Error::from_string_literal("Form structure collection is already terminal");
    if (current_inventory.size() != m_expected.size()) {
        fail();
        return Error::from_string_literal("Form structure inventory changed during collection");
    }
    for (size_t index = 0; index < m_expected.size(); ++index) {
        if (current_inventory[index].identity != m_expected[index].identity) {
            fail();
            return Error::from_string_literal("Form structure inventory changed during collection");
        }
    }

    size_t expected_page_count = 0;
    for (size_t index = 0; index < m_expected.size(); ++index) {
        bool seen = false;
        for (size_t previous = 0; previous < index; ++previous) {
            if (m_expected[previous].identity.page_id == m_expected[index].identity.page_id) {
                seen = true;
                break;
            }
        }
        if (!seen)
            ++expected_page_count;
    }
    if (m_replies.size() != expected_page_count) {
        fail();
        return Error::from_string_literal("Form structure collection is missing page replies");
    }

    Vector<FormStructureObservation::Frame> ordered_frames;
    ordered_frames.ensure_capacity(m_expected.size());
    for (auto const& participant : m_expected) {
        auto reply = m_replies.find_if([&](auto const& candidate) { return candidate.source_page_id == participant.identity.page_id; });
        if (reply == m_replies.end()) {
            fail();
            return Error::from_string_literal("Form structure collection is missing an expected page");
        }
        auto frame = reply->frames.find_if([&](auto const& candidate) { return candidate.identity.traversal_ordinal == participant.identity.traversal_ordinal; });
        if (frame == reply->frames.end() || frame->identity != participant.identity) {
            fail();
            return Error::from_string_literal("Form structure collection has a duplicate or missing global ordinal");
        }
        ordered_frames.append(*frame);
    }

    m_terminal = true;
    m_replies.clear();
    return ordered_frames;
}

void FormStructureObservationCollector::cancel()
{
    fail();
}

ErrorOr<FormActivityObservationCollector> FormActivityObservationCollector::create(FormStructureObservation::ActivityOperation operation, Vector<FormStructureObservation::ActivityExpectedPage> expected_pages, FormStructureObservation::Limits limits)
{
    using Observation = FormStructureObservation;
    if (operation.session_window_id <= 0 || operation.session_scope_id == 0 || operation.session_tab_id <= 0
        || operation.host_generation == 0 || operation.operation_nonce == 0 || !valid_limits(limits)
        || operation.total_visited_node_budget == 0 || operation.total_visited_node_budget > limits.max_total_visited_nodes
        || expected_pages.is_empty() || expected_pages.size() > limits.max_frames)
        return Error::from_string_literal("Form activity collection context is invalid");

    FormActivityObservationCollector collector { operation, limits };
    collector.m_pages.ensure_capacity(expected_pages.size());
    size_t total_frames = 0;
    size_t total_budget = 0;
    Vector<CrossProcessId> seen_navigables;
    Vector<CrossProcessId> seen_documents;
    Vector<u32> seen_ordinals;
    for (size_t page_index = 0; page_index < expected_pages.size(); ++page_index) {
        auto& page = expected_pages[page_index];
        if (page.page_id.value() == 0 || page.frames.is_empty())
            return Error::from_string_literal("Form activity expected page is invalid");
        for (size_t previous = 0; previous < page_index; ++previous) {
            if (expected_pages[previous].page_id == page.page_id)
                return Error::from_string_literal("Form activity expected page is duplicated");
        }
        Observation::ActivityPageRequest request {
            .session_window_id = operation.session_window_id,
            .session_scope_id = operation.session_scope_id,
            .session_tab_id = operation.session_tab_id,
            .host_generation = operation.host_generation,
            .operation_nonce = operation.operation_nonce,
            .source_page_id = page.page_id,
            .total_visited_node_budget = operation.total_visited_node_budget,
            .frames = page.frames,
        };
        TRY(Observation::validate_activity_page_request(request, limits));
        if (!add_bounded(total_frames, page.frames.size(), limits.max_frames))
            return Error::from_string_literal("Form activity frame count exceeds its bound");
        for (auto const& frame : page.frames) {
            if (!add_bounded(total_budget, frame.max_visited_node_count, operation.total_visited_node_budget))
                return Error::from_string_literal("Form activity page budgets exceed the operation bound");
            if (seen_navigables.contains_slow(frame.identity.navigable_id)
                || seen_documents.contains_slow(frame.identity.document_id)
                || seen_ordinals.contains_slow(frame.identity.traversal_ordinal))
                return Error::from_string_literal("Form activity inventory contains duplicate participants");
            seen_navigables.append(frame.identity.navigable_id);
            seen_documents.append(frame.identity.document_id);
            seen_ordinals.append(frame.identity.traversal_ordinal);
        }
        collector.m_pages.append({ .page = move(page), .replied = false });
    }

    Vector<Optional<Observation::FrameIdentity>> ordered;
    ordered.resize(total_frames);
    for (auto const& page : collector.m_pages) {
        for (auto const& frame : page.page.frames) {
            auto ordinal = frame.identity.traversal_ordinal;
            if (ordinal >= total_frames || ordered[ordinal].has_value())
                return Error::from_string_literal("Form activity traversal ordinals are not unique and contiguous");
            ordered[ordinal] = frame.identity;
        }
    }
    collector.m_expected_inventory.ensure_capacity(total_frames);
    for (auto& identity : ordered) {
        if (!identity.has_value())
            return Error::from_string_literal("Form activity traversal ordinals contain a gap");
        collector.m_expected_inventory.append(identity.release_value());
    }
    return collector;
}

void FormActivityObservationCollector::fail()
{
    m_terminal = true;
    m_pages.clear();
    m_expected_inventory.clear();
    m_results.clear();
}

ErrorOr<void> FormActivityObservationCollector::accept_page_reply(FormStructureObservation::ActivityPageReply reply)
{
    using Observation = FormStructureObservation;
    if (m_terminal)
        return Error::from_string_literal("Form activity collection is already terminal");
    if (reply.session_window_id != m_operation.session_window_id || reply.session_scope_id != m_operation.session_scope_id
        || reply.session_tab_id != m_operation.session_tab_id || reply.host_generation != m_operation.host_generation
        || reply.operation_nonce != m_operation.operation_nonce) {
        fail();
        return Error::from_string_literal("Form activity reply belongs to another or stale operation");
    }
    auto validation = Observation::validate_activity_page_reply(reply, m_limits);
    if (validation.is_error()) {
        fail();
        return validation.release_error();
    }
    auto expected = m_pages.find_if([&](auto const& page) { return page.page.page_id == reply.source_page_id; });
    if (expected == m_pages.end() || expected->replied || expected->page.frames.size() != reply.frames.size()) {
        fail();
        return Error::from_string_literal("Form activity reply has an unexpected, duplicate, or incomplete page partition");
    }
    for (size_t index = 0; index < reply.frames.size(); ++index) {
        if (reply.frames[index].identity != expected->page.frames[index].identity) {
            fail();
            return Error::from_string_literal("Form activity reply does not match its exact frame partition");
        }
    }
    expected->replied = true;
    for (auto& frame : reply.frames)
        m_results.append(move(frame));
    return {};
}

ErrorOr<FormStructureObservation::ActivityAggregate> FormActivityObservationCollector::finish(Vector<FormStructureObservation::FrameIdentity> const& current_inventory)
{
    using Observation = FormStructureObservation;
    if (m_terminal)
        return Error::from_string_literal("Form activity collection is already terminal");
    if (current_inventory != m_expected_inventory) {
        fail();
        return Error::from_string_literal("Form activity participant inventory changed during observation");
    }
    if (m_pages.find_if([](auto const& page) { return !page.replied; }) != m_pages.end()
        || m_results.size() != m_expected_inventory.size()) {
        fail();
        return Error::from_string_literal("Form activity collection is missing one or more page replies");
    }

    Observation::ActivityAggregate aggregate;
    aggregate.status = Observation::ActivityAggregate::Status::CompleteClean;
    aggregate.frames.ensure_capacity(m_expected_inventory.size());
    for (auto const& identity : m_expected_inventory) {
        auto result = m_results.find_if([&](auto const& frame) { return frame.identity == identity; });
        if (result == m_results.end()) {
            fail();
            return Error::from_string_literal("Form activity collection is missing a frame result");
        }
        if (result->status != Observation::Status::Complete)
            aggregate.status = Observation::ActivityAggregate::Status::Protected;
        else if (result->has_dirty_fields && aggregate.status == Observation::ActivityAggregate::Status::CompleteClean)
            aggregate.status = Observation::ActivityAggregate::Status::CompleteDirty;
        aggregate.frames.append(*result);
    }
    // The replies are sampled independently by their source page processes.
    // Without a shared activity epoch, two or more pages that each report clean
    // do not establish one coherent clean observation window.
    if (aggregate.status == Observation::ActivityAggregate::Status::CompleteClean && m_pages.size() > 1)
        aggregate.status = Observation::ActivityAggregate::Status::Protected;
    m_terminal = true;
    m_pages.clear();
    m_expected_inventory.clear();
    m_results.clear();
    return aggregate;
}

void FormActivityObservationCollector::cancel()
{
    fail();
}

}

namespace IPC {

static ErrorOr<void> encode_option(Encoder& encoder, Web::HTML::FormStructureObservation::Option const& option)
{
    TRY(encoder.encode(option.child_node_path));
    TRY(encoder.encode(option.id_attribute));
    TRY(encoder.encode(option.value_attribute));
    TRY(encoder.encode(option.label_attribute));
    return {};
}

static ErrorOr<Web::HTML::FormStructureObservation::Option> decode_option(Decoder& decoder, Web::HTML::FormStructureObservation::Limits limits)
{
    return Web::HTML::FormStructureObservation::Option {
        .child_node_path = TRY(decoder.decode_with_max_size<Vector<u32>>(limits.max_path_depth)),
        .id_attribute = TRY(decoder.decode_with_max_size<Optional<Utf16String>>(limits.max_total_string_code_units)),
        .value_attribute = TRY(decoder.decode_with_max_size<Optional<Utf16String>>(limits.max_total_string_code_units)),
        .label_attribute = TRY(decoder.decode_with_max_size<Optional<Utf16String>>(limits.max_total_string_code_units)),
    };
}

static ErrorOr<void> encode_frame_identity(Encoder& encoder, Web::HTML::FormStructureObservation::FrameIdentity const& identity)
{
    TRY(encoder.encode(identity.page_id));
    TRY(encoder.encode(identity.navigable_id));
    TRY(encoder.encode(identity.document_id));
    TRY(encoder.encode(identity.history_entry_identity.document_state_id));
    TRY(encoder.encode(identity.history_entry_identity.navigation_api_id));
    TRY(encoder.encode(identity.document_url));
    TRY(encoder.encode(identity.document_origin));
    TRY(encoder.encode(identity.traversal_ordinal));
    return {};
}

static ErrorOr<Web::HTML::FormStructureObservation::FrameIdentity> decode_frame_identity(Decoder& decoder, Web::HTML::FormStructureObservation::Limits limits)
{
    using FrameIdentity = Web::HTML::FormStructureObservation::FrameIdentity;
    FrameIdentity identity;
    identity.page_id = TRY(decoder.decode<Web::PageId>());
    identity.navigable_id = TRY(decoder.decode<Web::HTML::CrossProcessId>());
    identity.document_id = TRY(decoder.decode<Web::HTML::CrossProcessId>());
    auto document_state_id = decoder.decode<Web::HTML::CrossProcessId>();
    if (document_state_id.is_error())
        return Error::from_string_literal("Form structure history document-state ID failed to decode");
    auto navigation_api_id = decoder.decode_with_max_size<Utf16String>(limits.max_total_string_code_units);
    if (navigation_api_id.is_error())
        return Error::from_string_literal("Form structure navigation API ID exceeds its decode bound");
    identity.history_entry_identity = {
        .document_state_id = document_state_id.release_value(),
        .navigation_api_id = navigation_api_id.release_value(),
    };
    auto document_url = decoder.decode_with_max_size<URL::URL>(limits.max_url_bytes);
    if (document_url.is_error())
        return Error::from_string_literal("Form structure document URL failed to decode within its bound");
    identity.document_url = document_url.release_value();
    identity.document_origin = TRY(decoder.decode<URL::Origin>());
    identity.traversal_ordinal = TRY(decoder.decode<u32>());
    return identity;
}

static ErrorOr<void> encode_control(Encoder& encoder, Web::HTML::FormStructureObservation::Control const& control)
{
    TRY(encoder.encode(control.tree_order_index));
    TRY(encoder.encode(control.kind));
    TRY(encoder.encode(control.child_node_path));
    TRY(encoder.encode(control.namespace_uri));
    TRY(encoder.encode(control.local_name));
    TRY(encoder.encode(control.id_attribute));
    TRY(encoder.encode(control.name_attribute));
    TRY(encoder.encode(control.input_type));
    TRY(encoder.encode(control.radio_group_first_member_tree_order_index));
    TRY(encoder.encode(control.radio_group_member_count));
    TRY(encoder.encode(control.multiple_attribute));
    TRY(encoder.encode_size(control.options.size()));
    for (auto const& option : control.options)
        TRY(encode_option(encoder, option));
    return {};
}

static ErrorOr<Web::HTML::FormStructureObservation::Control> decode_control(Decoder& decoder, Web::HTML::FormStructureObservation::Limits limits, size_t& total_options)
{
    Web::HTML::FormStructureObservation::Control control;
    control.tree_order_index = TRY(decoder.decode<size_t>());
    control.kind = TRY(decoder.decode<Web::HTML::FormStructureObservation::Kind>());
    control.child_node_path = TRY(decoder.decode_with_max_size<Vector<u32>>(limits.max_path_depth));
    control.namespace_uri = TRY(decoder.decode_with_max_size<Optional<Utf16FlyString>>(limits.max_total_string_code_units));
    control.local_name = TRY(decoder.decode_with_max_size<Utf16FlyString>(limits.max_total_string_code_units));
    control.id_attribute = TRY(decoder.decode_with_max_size<Optional<Utf16String>>(limits.max_total_string_code_units));
    control.name_attribute = TRY(decoder.decode_with_max_size<Optional<Utf16String>>(limits.max_total_string_code_units));
    control.input_type = TRY(decoder.decode_with_max_size<Optional<Utf16FlyString>>(limits.max_total_string_code_units));
    control.radio_group_first_member_tree_order_index = TRY(decoder.decode<Optional<size_t>>());
    control.radio_group_member_count = TRY(decoder.decode<u32>());
    control.multiple_attribute = TRY(decoder.decode<bool>());
    auto option_count = TRY(decoder.decode_size());
    if (option_count > limits.max_options_per_select || option_count > limits.max_total_options - min(total_options, limits.max_total_options))
        return Error::from_string_literal("Form structure option count exceeds its decode bound");
    total_options += option_count;
    TRY(control.options.try_ensure_capacity(option_count));
    for (size_t index = 0; index < option_count; ++index)
        control.options.unchecked_append(TRY(decode_option(decoder, limits)));
    return control;
}

static ErrorOr<void> encode_frame(Encoder& encoder, Web::HTML::FormStructureObservation::Frame const& frame)
{
    TRY(encode_frame_identity(encoder, frame.identity));
    TRY(encoder.encode(frame.status));
    TRY(encoder.encode(frame.unsupported_reason));
    TRY(encoder.encode(frame.visited_node_count));
    TRY(encoder.encode_size(frame.controls.size()));
    for (auto const& control : frame.controls)
        TRY(encode_control(encoder, control));
    return {};
}

static ErrorOr<Web::HTML::FormStructureObservation::Frame> decode_frame(Decoder& decoder, Web::HTML::FormStructureObservation::Limits limits, size_t& total_controls, size_t& total_options)
{
    using Frame = Web::HTML::FormStructureObservation::Frame;
    Frame frame;
    frame.identity = TRY(decode_frame_identity(decoder, limits));
    frame.status = TRY(decoder.decode<Web::HTML::FormStructureObservation::Status>());
    frame.unsupported_reason = TRY(decoder.decode<Web::HTML::FormStructureObservation::UnsupportedReason>());
    frame.visited_node_count = TRY(decoder.decode<size_t>());
    auto control_count = TRY(decoder.decode_size());
    if (control_count > limits.max_controls_per_frame || control_count > limits.max_total_controls - min(total_controls, limits.max_total_controls))
        return Error::from_string_literal("Form structure control count exceeds its decode bound");
    total_controls += control_count;
    TRY(frame.controls.try_ensure_capacity(control_count));
    for (size_t index = 0; index < control_count; ++index)
        frame.controls.unchecked_append(TRY(decode_control(decoder, limits, total_options)));
    TRY(Web::HTML::FormStructureObservation::validate_frame(frame, limits));
    return frame;
}

static ErrorOr<void> encode_shared_control_witness(Encoder& encoder, Web::HTML::FormControlWitness const& control)
{
    TRY(encoder.encode(control.tree_order_index));
    TRY(encoder.encode(control.kind));
    TRY(encoder.encode(control.element.child_node_path));
    TRY(encoder.encode(control.element.namespace_uri));
    TRY(encoder.encode(control.element.local_name));
    TRY(encoder.encode(control.element.id_attribute));
    TRY(encoder.encode(control.element.name_attribute));
    TRY(encoder.encode(control.element.input_type));
    TRY(encoder.encode(control.element.autocomplete_attribute));
    TRY(encoder.encode(control.element.multiple_attribute));
    TRY(encoder.encode(control.radio_group_first_member_tree_order_index));
    TRY(encoder.encode(control.radio_group_member_count));
    TRY(encoder.encode_size(control.options.size()));
    for (auto const& option : control.options) {
        TRY(encoder.encode(option.child_node_path));
        TRY(encoder.encode(option.id_attribute));
        TRY(encoder.encode(option.value_attribute));
        TRY(encoder.encode(option.label_attribute));
    }
    return {};
}

static ErrorOr<Web::HTML::FormControlWitness> decode_shared_control_witness(Decoder& decoder, Web::HTML::FormStructureObservation::Limits limits, size_t& total_options)
{
    using Witness = Web::HTML::FormControlWitness;
    Witness control;
    control.tree_order_index = TRY(decoder.decode<size_t>());
    control.kind = TRY(decoder.decode<Web::HTML::FormControlKind>());
    control.element.child_node_path = TRY(decoder.decode_with_max_size<Vector<u32>>(limits.max_path_depth));
    control.element.namespace_uri = TRY(decoder.decode_with_max_size<Optional<Utf16String>>(limits.max_total_string_code_units));
    control.element.local_name = TRY(decoder.decode_with_max_size<Utf16String>(limits.max_total_string_code_units));
    control.element.id_attribute = TRY(decoder.decode_with_max_size<Optional<Utf16String>>(limits.max_total_string_code_units));
    control.element.name_attribute = TRY(decoder.decode_with_max_size<Optional<Utf16String>>(limits.max_total_string_code_units));
    control.element.input_type = TRY(decoder.decode_with_max_size<Optional<Utf16String>>(limits.max_total_string_code_units));
    control.element.autocomplete_attribute = TRY(decoder.decode_with_max_size<Optional<Utf16String>>(limits.max_total_string_code_units));
    control.element.multiple_attribute = TRY(decoder.decode<bool>());
    control.radio_group_first_member_tree_order_index = TRY(decoder.decode<Optional<size_t>>());
    control.radio_group_member_count = TRY(decoder.decode<u32>());
    auto option_count = TRY(decoder.decode_size());
    if (option_count > limits.max_options_per_select || option_count > limits.max_total_options - min(total_options, limits.max_total_options))
        return Error::from_string_literal("Structural form option count exceeds its decode bound");
    total_options += option_count;
    TRY(control.options.try_ensure_capacity(option_count));
    for (size_t index = 0; index < option_count; ++index) {
        control.options.unchecked_append({
            .child_node_path = TRY(decoder.decode_with_max_size<Vector<u32>>(limits.max_path_depth)),
            .id_attribute = TRY(decoder.decode_with_max_size<Optional<Utf16String>>(limits.max_total_string_code_units)),
            .value_attribute = TRY(decoder.decode_with_max_size<Optional<Utf16String>>(limits.max_total_string_code_units)),
            .label_attribute = TRY(decoder.decode_with_max_size<Optional<Utf16String>>(limits.max_total_string_code_units)),
        });
    }
    return control;
}

template<>
ErrorOr<void> encode(Encoder& encoder, Web::HTML::FormStructureObservation::PageReply const& reply)
{
    TRY(Web::HTML::FormStructureObservation::validate_page_reply(reply, {}));
    TRY(encoder.encode(reply.session_tab_id));
    TRY(encoder.encode(reply.session_scope_id));
    TRY(encoder.encode(reply.host_generation));
    TRY(encoder.encode(reply.operation_nonce));
    TRY(encoder.encode(reply.source_page_id));
    TRY(encoder.encode_size(reply.frames.size()));
    for (auto const& frame : reply.frames)
        TRY(encode_frame(encoder, frame));
    return {};
}

template<>
ErrorOr<Web::HTML::FormStructureObservation::PageReply> decode(Decoder& decoder)
{
    using Reply = Web::HTML::FormStructureObservation::PageReply;
    Web::HTML::FormStructureObservation::Limits limits;
    if (decoder.stream().remaining() > limits.max_wire_bytes)
        return Error::from_string_literal("Form structure reply exceeds its wire decode bound");
    Reply reply;
    reply.session_tab_id = TRY(decoder.decode<i64>());
    reply.session_scope_id = TRY(decoder.decode<u64>());
    reply.host_generation = TRY(decoder.decode<u64>());
    reply.operation_nonce = TRY(decoder.decode<u64>());
    reply.source_page_id = TRY(decoder.decode<Web::PageId>());
    auto frame_count = TRY(decoder.decode_size());
    if (frame_count > limits.max_frames)
        return Error::from_string_literal("Form structure frame count exceeds its decode bound");
    TRY(reply.frames.try_ensure_capacity(frame_count));
    size_t total_controls = 0;
    size_t total_options = 0;
    for (size_t index = 0; index < frame_count; ++index)
        reply.frames.unchecked_append(TRY(decode_frame(decoder, limits, total_controls, total_options)));
    TRY(Web::HTML::FormStructureObservation::validate_page_reply(reply, limits));
    return reply;
}

template<>
ErrorOr<void> encode(Encoder& encoder, Web::HTML::FormStructureObservation::CaptureRequest const& request)
{
    TRY(Web::HTML::FormStructureObservation::validate_capture_request(request, {}));
    TRY(encoder.encode(request.session_tab_id));
    TRY(encoder.encode(request.session_scope_id));
    TRY(encoder.encode(request.host_generation));
    TRY(encoder.encode(request.operation_nonce));
    TRY(encoder.encode(request.total_visited_node_budget));
    TRY(encoder.encode_size(request.pages.size()));
    for (auto const& page : request.pages) {
        TRY(encoder.encode(page.page_id));
        TRY(encoder.encode_size(page.frames.size()));
        for (auto const& frame : page.frames) {
            TRY(encode_frame_identity(encoder, frame.identity));
            TRY(encoder.encode(frame.max_visited_node_count));
        }
    }
    return {};
}

template<>
ErrorOr<Web::HTML::FormStructureObservation::CaptureRequest> decode(Decoder& decoder)
{
    using Request = Web::HTML::FormStructureObservation::CaptureRequest;
    using Page = Web::HTML::FormStructureObservation::PageRequest;
    using Frame = Web::HTML::FormStructureObservation::FrameRequest;
    Web::HTML::FormStructureObservation::Limits limits;
    if (decoder.stream().remaining() > limits.max_wire_bytes)
        return Error::from_string_literal("Form structure capture request exceeds its wire decode bound");

    Request request;
    request.session_tab_id = TRY(decoder.decode<i64>());
    request.session_scope_id = TRY(decoder.decode<u64>());
    request.host_generation = TRY(decoder.decode<u64>());
    request.operation_nonce = TRY(decoder.decode<u64>());
    request.total_visited_node_budget = TRY(decoder.decode<size_t>());
    if (request.total_visited_node_budget == 0 || request.total_visited_node_budget > limits.max_total_visited_nodes)
        return Error::from_string_literal("Form structure operation traversal budget exceeds its decode bound");

    auto page_count = TRY(decoder.decode_size());
    if (page_count == 0 || page_count > limits.max_frames)
        return Error::from_string_literal("Form structure capture page count exceeds its decode bound");
    TRY(request.pages.try_ensure_capacity(page_count));
    size_t total_frames = 0;
    size_t total_budget = 0;
    for (size_t page_index = 0; page_index < page_count; ++page_index) {
        Page page;
        page.page_id = TRY(decoder.decode<Web::PageId>());
        auto frame_count = TRY(decoder.decode_size());
        bool duplicate_page = request.pages.find_if([&](auto const& prior) { return prior.page_id == page.page_id; }) != request.pages.end();
        if (page.page_id.value() == 0 || duplicate_page || frame_count == 0 || frame_count > limits.max_frames
            || !Web::HTML::add_bounded(total_frames, frame_count, limits.max_frames))
            return Error::from_string_literal("Form structure page frame count exceeds its decode bound");
        TRY(page.frames.try_ensure_capacity(frame_count));
        for (size_t frame_index = 0; frame_index < frame_count; ++frame_index) {
            Frame frame;
            frame.identity = TRY(decode_frame_identity(decoder, limits));
            frame.max_visited_node_count = TRY(decoder.decode<size_t>());
            bool duplicate_identity = request.pages.find_if([&](auto const& prior_page) {
                return prior_page.frames.find_if([&](auto const& prior_frame) {
                    return prior_frame.identity.navigable_id == frame.identity.navigable_id
                        || prior_frame.identity.document_id == frame.identity.document_id
                        || prior_frame.identity.traversal_ordinal == frame.identity.traversal_ordinal;
                }) != prior_page.frames.end();
            }) != request.pages.end();
            duplicate_identity = duplicate_identity || page.frames.find_if([&](auto const& prior_frame) {
                return prior_frame.identity.navigable_id == frame.identity.navigable_id
                    || prior_frame.identity.document_id == frame.identity.document_id
                    || prior_frame.identity.traversal_ordinal == frame.identity.traversal_ordinal;
            }) != page.frames.end();
            bool wrong_page = frame.identity.page_id != page.page_id;
            bool unordered = !page.frames.is_empty() && frame.identity.traversal_ordinal <= page.frames.last().identity.traversal_ordinal;
            if (wrong_page || unordered || duplicate_identity || frame.identity.traversal_ordinal >= limits.max_frames
                || frame.max_visited_node_count == 0 || frame.max_visited_node_count > limits.max_visited_nodes_per_frame
                || !Web::HTML::add_bounded(total_budget, frame.max_visited_node_count, request.total_visited_node_budget))
                return Error::from_string_literal("Form structure frame traversal budget exceeds its decode bound");
            page.frames.unchecked_append(move(frame));
        }
        request.pages.unchecked_append(move(page));
    }
    TRY(Web::HTML::FormStructureObservation::validate_capture_request(request, limits));
    return request;
}

template<>
ErrorOr<void> encode(Encoder& encoder, Web::HTML::FormStructureObservation::ActivityPageRequest const& request)
{
    TRY(Web::HTML::FormStructureObservation::validate_activity_page_request(request, {}));
    TRY(encoder.encode(request.session_window_id));
    TRY(encoder.encode(request.session_scope_id));
    TRY(encoder.encode(request.session_tab_id));
    TRY(encoder.encode(request.host_generation));
    TRY(encoder.encode(request.operation_nonce));
    TRY(encoder.encode(request.source_page_id));
    TRY(encoder.encode(request.total_visited_node_budget));
    TRY(encoder.encode_size(request.frames.size()));
    for (auto const& frame : request.frames) {
        TRY(encode_frame_identity(encoder, frame.identity));
        TRY(encoder.encode(frame.max_visited_node_count));
    }
    return {};
}

template<>
ErrorOr<Web::HTML::FormStructureObservation::ActivityPageRequest> decode(Decoder& decoder)
{
    using Request = Web::HTML::FormStructureObservation::ActivityPageRequest;
    using Frame = Web::HTML::FormStructureObservation::FrameRequest;
    Web::HTML::FormStructureObservation::Limits limits;
    if (decoder.stream().remaining() > limits.max_wire_bytes)
        return Error::from_string_literal("Form activity request exceeds its wire decode bound");
    Request request;
    request.session_window_id = TRY(decoder.decode<i64>());
    request.session_scope_id = TRY(decoder.decode<u64>());
    request.session_tab_id = TRY(decoder.decode<i64>());
    request.host_generation = TRY(decoder.decode<u64>());
    request.operation_nonce = TRY(decoder.decode<u64>());
    request.source_page_id = TRY(decoder.decode<Web::PageId>());
    request.total_visited_node_budget = TRY(decoder.decode<size_t>());
    auto frame_count = TRY(decoder.decode_size());
    if (frame_count == 0 || frame_count > limits.max_frames)
        return Error::from_string_literal("Form activity request frame count exceeds its decode bound");
    TRY(request.frames.try_ensure_capacity(frame_count));
    for (size_t index = 0; index < frame_count; ++index) {
        Frame frame {
            .identity = TRY(decode_frame_identity(decoder, limits)),
            .max_visited_node_count = TRY(decoder.decode<size_t>()),
        };
        request.frames.unchecked_append(move(frame));
    }
    TRY(Web::HTML::FormStructureObservation::validate_activity_page_request(request, limits));
    return request;
}

template<>
ErrorOr<void> encode(Encoder& encoder, Web::HTML::FormStructureObservation::ActivityPageReply const& reply)
{
    TRY(Web::HTML::FormStructureObservation::validate_activity_page_reply(reply, {}));
    TRY(encoder.encode(reply.session_window_id));
    TRY(encoder.encode(reply.session_scope_id));
    TRY(encoder.encode(reply.session_tab_id));
    TRY(encoder.encode(reply.host_generation));
    TRY(encoder.encode(reply.operation_nonce));
    TRY(encoder.encode(reply.source_page_id));
    TRY(encoder.encode_size(reply.frames.size()));
    for (auto const& frame : reply.frames) {
        TRY(encode_frame_identity(encoder, frame.identity));
        TRY(encoder.encode(frame.status));
        TRY(encoder.encode(frame.unsupported_reason));
        TRY(encoder.encode(frame.has_dirty_fields));
    }
    return {};
}

template<>
ErrorOr<Web::HTML::FormStructureObservation::ActivityPageReply> decode(Decoder& decoder)
{
    using Reply = Web::HTML::FormStructureObservation::ActivityPageReply;
    using Frame = Web::HTML::FormStructureObservation::ActivityFrameResult;
    Web::HTML::FormStructureObservation::Limits limits;
    if (decoder.stream().remaining() > limits.max_wire_bytes)
        return Error::from_string_literal("Form activity reply exceeds its wire decode bound");
    Reply reply;
    reply.session_window_id = TRY(decoder.decode<i64>());
    reply.session_scope_id = TRY(decoder.decode<u64>());
    reply.session_tab_id = TRY(decoder.decode<i64>());
    reply.host_generation = TRY(decoder.decode<u64>());
    reply.operation_nonce = TRY(decoder.decode<u64>());
    reply.source_page_id = TRY(decoder.decode<Web::PageId>());
    auto frame_count = TRY(decoder.decode_size());
    if (frame_count == 0 || frame_count > limits.max_frames)
        return Error::from_string_literal("Form activity reply frame count exceeds its decode bound");
    TRY(reply.frames.try_ensure_capacity(frame_count));
    for (size_t index = 0; index < frame_count; ++index) {
        Frame frame;
        frame.identity = TRY(decode_frame_identity(decoder, limits));
        frame.status = TRY(decoder.decode<Web::HTML::FormStructureObservation::Status>());
        frame.unsupported_reason = TRY(decoder.decode<Web::HTML::FormStructureObservation::UnsupportedReason>());
        frame.has_dirty_fields = TRY(decoder.decode<bool>());
        reply.frames.unchecked_append(move(frame));
    }
    TRY(Web::HTML::FormStructureObservation::validate_activity_page_reply(reply, limits));
    return reply;
}

template<>
ErrorOr<void> encode(Encoder& encoder, Web::HTML::FormStructureObservation::StructuralPageRequest const& request)
{
    TRY(Web::HTML::FormStructureObservation::validate_structural_page_request(request, {}));
    TRY(encoder.encode(request.session_window_id));
    TRY(encoder.encode(request.session_scope_id));
    TRY(encoder.encode(request.session_tab_id));
    TRY(encoder.encode(request.host_generation));
    TRY(encoder.encode(request.operation_nonce));
    TRY(encoder.encode(request.source_page_id));
    TRY(encoder.encode(request.total_visited_node_budget));
    TRY(encoder.encode_size(request.frames.size()));
    for (auto const& frame : request.frames) {
        TRY(encode_frame_identity(encoder, frame.identity));
        TRY(encoder.encode(frame.max_visited_node_count));
    }
    return {};
}

template<>
ErrorOr<Web::HTML::FormStructureObservation::StructuralPageRequest> decode(Decoder& decoder)
{
    using Request = Web::HTML::FormStructureObservation::StructuralPageRequest;
    using Frame = Web::HTML::FormStructureObservation::FrameRequest;
    Web::HTML::FormStructureObservation::Limits limits;
    if (decoder.stream().remaining() > limits.max_wire_bytes)
        return Error::from_string_literal("Structural form request exceeds its wire decode bound");
    Request request;
    request.session_window_id = TRY(decoder.decode<i64>());
    request.session_scope_id = TRY(decoder.decode<u64>());
    request.session_tab_id = TRY(decoder.decode<i64>());
    request.host_generation = TRY(decoder.decode<u64>());
    request.operation_nonce = TRY(decoder.decode<u64>());
    request.source_page_id = TRY(decoder.decode<Web::PageId>());
    request.total_visited_node_budget = TRY(decoder.decode<size_t>());
    auto frame_count = TRY(decoder.decode_size());
    if (frame_count == 0 || frame_count > limits.max_frames)
        return Error::from_string_literal("Structural form request frame count exceeds its decode bound");
    TRY(request.frames.try_ensure_capacity(frame_count));
    for (size_t index = 0; index < frame_count; ++index) {
        Frame frame {
            .identity = TRY(decode_frame_identity(decoder, limits)),
            .max_visited_node_count = TRY(decoder.decode<size_t>()),
        };
        request.frames.unchecked_append(move(frame));
    }
    TRY(Web::HTML::FormStructureObservation::validate_structural_page_request(request, limits));
    return request;
}

template<>
ErrorOr<void> encode(Encoder& encoder, Web::HTML::FormStructureObservation::StructuralPageReply const& reply)
{
    TRY(Web::HTML::FormStructureObservation::validate_structural_page_reply(reply, {}));
    TRY(encoder.encode(reply.session_window_id));
    TRY(encoder.encode(reply.session_scope_id));
    TRY(encoder.encode(reply.session_tab_id));
    TRY(encoder.encode(reply.host_generation));
    TRY(encoder.encode(reply.operation_nonce));
    TRY(encoder.encode(reply.source_page_id));
    TRY(encoder.encode_size(reply.frames.size()));
    for (auto const& frame : reply.frames) {
        TRY(encode_frame_identity(encoder, frame.identity));
        TRY(encoder.encode(frame.status));
        TRY(encoder.encode(frame.unsupported_reason));
        TRY(encoder.encode(frame.visited_node_count));
        TRY(encoder.encode_size(frame.controls.size()));
        for (auto const& control : frame.controls)
            TRY(encode_shared_control_witness(encoder, control));
    }
    return {};
}

template<>
ErrorOr<Web::HTML::FormStructureObservation::StructuralPageReply> decode(Decoder& decoder)
{
    using Reply = Web::HTML::FormStructureObservation::StructuralPageReply;
    using Frame = Web::HTML::FormStructureObservation::StructuralFrame;
    Web::HTML::FormStructureObservation::Limits limits;
    if (decoder.stream().remaining() > limits.max_wire_bytes)
        return Error::from_string_literal("Structural form reply exceeds its wire decode bound");
    Reply reply;
    reply.session_window_id = TRY(decoder.decode<i64>());
    reply.session_scope_id = TRY(decoder.decode<u64>());
    reply.session_tab_id = TRY(decoder.decode<i64>());
    reply.host_generation = TRY(decoder.decode<u64>());
    reply.operation_nonce = TRY(decoder.decode<u64>());
    reply.source_page_id = TRY(decoder.decode<Web::PageId>());
    auto frame_count = TRY(decoder.decode_size());
    if (frame_count == 0 || frame_count > limits.max_frames)
        return Error::from_string_literal("Structural form reply frame count exceeds its decode bound");
    TRY(reply.frames.try_ensure_capacity(frame_count));
    size_t total_controls = 0;
    size_t total_options = 0;
    for (size_t index = 0; index < frame_count; ++index) {
        Frame frame;
        frame.identity = TRY(decode_frame_identity(decoder, limits));
        frame.status = TRY(decoder.decode<Web::HTML::FormStructureObservation::Status>());
        frame.unsupported_reason = TRY(decoder.decode<Web::HTML::FormStructureObservation::UnsupportedReason>());
        frame.visited_node_count = TRY(decoder.decode<size_t>());
        auto control_count = TRY(decoder.decode_size());
        if (control_count > limits.max_controls_per_frame || control_count > limits.max_total_controls - min(total_controls, limits.max_total_controls))
            return Error::from_string_literal("Structural form control count exceeds its decode bound");
        total_controls += control_count;
        TRY(frame.controls.try_ensure_capacity(control_count));
        for (size_t control_index = 0; control_index < control_count; ++control_index)
            frame.controls.unchecked_append(TRY(decode_shared_control_witness(decoder, limits, total_options)));
        reply.frames.unchecked_append(move(frame));
    }
    TRY(Web::HTML::FormStructureObservation::validate_structural_page_reply(reply, limits));
    return reply;
}

template<>
ErrorOr<void> encode(Encoder& encoder, Web::HTML::FormStructureObservation::FormStatePageReply const& reply)
{
    using Observation = Web::HTML::FormStructureObservation;
    TRY(Observation::validate_form_state_page_reply(reply, {}));
    TRY(encoder.encode(reply.session_window_id));
    TRY(encoder.encode(reply.session_scope_id));
    TRY(encoder.encode(reply.session_tab_id));
    TRY(encoder.encode(reply.host_generation));
    TRY(encoder.encode(reply.operation_nonce));
    TRY(encoder.encode(reply.source_page_id));
    TRY(encoder.encode_size(reply.frames.size()));
    for (auto const& frame : reply.frames) {
        TRY(encode_frame_identity(encoder, frame.identity));
        TRY(encoder.encode(frame.status));
        TRY(encoder.encode(frame.unsupported_reason));
        TRY(encoder.encode(frame.visited_node_count));
        TRY(encoder.encode_size(frame.controls.size()));
        for (auto const& control : frame.controls) {
            TRY(encode_shared_control_witness(encoder, control.witness));
            TRY(encoder.encode(control.disposition));
            if (!control.state.has_value())
                continue;
            TRY(encoder.encode(control.state->value));
            TRY(encoder.encode(control.state->checked));
            TRY(encoder.encode(control.state->indeterminate));
            TRY(encoder.encode(control.state->selected_option_indexes));
        }
    }
    return {};
}

template<>
ErrorOr<Web::HTML::FormStructureObservation::FormStatePageReply> decode(Decoder& decoder)
{
    using Observation = Web::HTML::FormStructureObservation;
    using Reply = Observation::FormStatePageReply;
    using Frame = Observation::CapturedFrame;
    using Control = Observation::CapturedControl;
    using State = Observation::CapturedFieldState;
    Observation::Limits limits;
    if (decoder.stream().remaining() > limits.max_wire_bytes)
        return Error::from_string_literal("Form-state reply exceeds its wire decode bound");
    Reply reply;
    reply.session_window_id = TRY(decoder.decode<i64>());
    reply.session_scope_id = TRY(decoder.decode<u64>());
    reply.session_tab_id = TRY(decoder.decode<i64>());
    reply.host_generation = TRY(decoder.decode<u64>());
    reply.operation_nonce = TRY(decoder.decode<u64>());
    reply.source_page_id = TRY(decoder.decode<Web::PageId>());
    auto frame_count = TRY(decoder.decode_size());
    if (frame_count == 0 || frame_count > limits.max_frames)
        return Error::from_string_literal("Form-state frame count exceeds its decode bound");
    TRY(reply.frames.try_ensure_capacity(frame_count));
    size_t total_controls = 0;
    size_t total_options = 0;
    size_t total_values = 0;
    size_t total_saved_fields = 0;
    size_t total_selected_indexes = 0;
    for (size_t frame_index = 0; frame_index < frame_count; ++frame_index) {
        Frame frame;
        frame.identity = TRY(decode_frame_identity(decoder, limits));
        frame.status = TRY(decoder.decode<Observation::Status>());
        frame.unsupported_reason = TRY(decoder.decode<Observation::UnsupportedReason>());
        frame.visited_node_count = TRY(decoder.decode<size_t>());
        auto control_count = TRY(decoder.decode_size());
        if (control_count > limits.max_controls_per_frame || control_count > limits.max_total_controls - min(total_controls, limits.max_total_controls))
            return Error::from_string_literal("Form-state control count exceeds its decode bound");
        total_controls += control_count;
        TRY(frame.controls.try_ensure_capacity(control_count));
        for (size_t control_index = 0; control_index < control_count; ++control_index) {
            Control control;
            control.witness = TRY(decode_shared_control_witness(decoder, limits, total_options));
            control.disposition = TRY(decoder.decode<Observation::StateDisposition>());
            if (control.disposition == Observation::StateDisposition::SavedField) {
                if (++total_saved_fields > limits.max_saved_fields)
                    return Error::from_string_literal("Form-state field count exceeds its decode bound");
                State state;
                state.value = TRY(decoder.decode_with_max_size<Optional<Utf16String>>(limits.max_value_code_units));
                state.checked = TRY(decoder.decode<bool>());
                state.indeterminate = TRY(decoder.decode<bool>());
                auto selected_count = TRY(decoder.decode_size());
                if (selected_count > limits.max_options_per_select || selected_count > control.witness.options.size()
                    || selected_count > limits.max_total_options - min(total_selected_indexes, limits.max_total_options))
                    return Error::from_string_literal("Form-state selected option count exceeds its decode bound");
                total_selected_indexes += selected_count;
                TRY(state.selected_option_indexes.try_ensure_capacity(selected_count));
                for (size_t index = 0; index < selected_count; ++index)
                    state.selected_option_indexes.unchecked_append(TRY(decoder.decode<u32>()));
                if (state.value.has_value()) {
                    auto value_units = state.value->length_in_code_units();
                    if (value_units > limits.max_value_code_units || value_units > limits.max_total_value_code_units - min(total_values, limits.max_total_value_code_units))
                        return Error::from_string_literal("Form-state value exceeds its decode bound");
                    total_values += value_units;
                }
                control.state = move(state);
            } else if (control.disposition != Observation::StateDisposition::DefaultState) {
                return Error::from_string_literal("Form-state disposition is invalid");
            }
            frame.controls.unchecked_append(move(control));
        }
        reply.frames.unchecked_append(move(frame));
    }
    TRY(Observation::validate_form_state_page_reply(reply, limits));
    return reply;
}

}
