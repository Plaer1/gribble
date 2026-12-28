/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/Checked.h>
#include <LibURL/Host.h>
#include <LibWeb/DOM/Document.h>
#include <LibWeb/DOM/Element.h>
#include <LibWeb/DOM/Node.h>
#include <LibWeb/DOM/ShadowRoot.h>
#include <LibWeb/HTML/AttributeNames.h>
#include <LibWeb/HTML/FormStateObservation.h>
#include <LibWeb/HTML/HTMLDataListElement.h>
#include <LibWeb/HTML/HTMLElement.h>
#include <LibWeb/HTML/HTMLHRElement.h>
#include <LibWeb/HTML/HTMLInputElement.h>
#include <LibWeb/HTML/HTMLImageElement.h>
#include <LibWeb/HTML/HTMLOptGroupElement.h>
#include <LibWeb/HTML/HTMLOptionElement.h>
#include <LibWeb/HTML/HTMLSelectElement.h>
#include <LibWeb/HTML/HTMLTextAreaElement.h>
#include <LibWebCommon/Infra/CharacterTypes.h>

namespace Web::HTML {

static bool has_control_flag(FormAssociatedTextControlElement const& control, u16 flag)
{
    return (text_control_core(control).flags & flag) != 0;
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
    size_t size = 3;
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

    size_t size = 2;
    bool ignore_compressed_zeroes = false;
    for (size_t index = 0; index < 8; ++index) {
        if (ignore_compressed_zeroes && address[index] == 0)
            continue;
        if (ignore_compressed_zeroes)
            ignore_compressed_zeroes = false;
        if (compressed_start == index) {
            size += index == 0 ? 2 : 1;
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

static size_t serialized_host_size(URL::Host const& host)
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
    auto scheme_size = origin.scheme().has_value() ? origin.scheme()->bytes().size() : 0;
    auto size = Checked<size_t> { scheme_size } + Checked<size_t> { 3 } + Checked<size_t> { host_size };
    if (origin.port().has_value())
        size += Checked<size_t> { 1 + decimal_digit_count(*origin.port()) };
    if (size.has_overflow())
        return {};
    return size.value();
}

enum class AutocompleteSafety {
    Safe,
    Sensitive,
    TooLarge,
};

static Optional<size_t> attribute_length_in_code_units(DOM::Element const& element, Utf16FlyString const& name)
{
    for (auto const& attribute : element.attribute_list()) {
        if (attribute.name.local_name() == name)
            return attribute.value.length_in_code_units();
    }
    return {};
}

static bool attribute_fits_remaining_budget(DOM::Element const& element, Utf16FlyString const& name, size_t used_code_units, size_t maximum_code_units)
{
    auto length = attribute_length_in_code_units(element, name);
    if (!length.has_value())
        return true;
    auto remaining = maximum_code_units - min(used_code_units, maximum_code_units);
    return *length <= remaining;
}

static AutocompleteSafety check_autocomplete_tokens(DOM::Element const& html_element, size_t maximum_code_units)
{
    if (!attribute_fits_remaining_budget(html_element, AttributeNames::autocomplete, 0, maximum_code_units))
        return AutocompleteSafety::TooLarge;
    auto value = html_element.get_attribute(AttributeNames::autocomplete);
    if (!value.has_value())
        return AutocompleteSafety::Safe;
    auto view = value->utf16_view();
    if (view.length_in_code_units() > maximum_code_units)
        return AutocompleteSafety::TooLarge;

    return FormStructureObservation::has_sensitive_autocomplete_token(view) ? AutocompleteSafety::Sensitive : AutocompleteSafety::Safe;
}

FormStateObservation FormStateObservation::observe(DOM::Document const& document, CrossProcessId expected_document_id)
{
    return observe(document, expected_document_id, Limits {});
}

FormStateObservation FormStateObservation::observe(DOM::Document const& document, CrossProcessId expected_document_id, Limits limits)
{
    return observe_impl(document, expected_document_id, limits, false);
}

FormStateObservation FormStateObservation::observe_impl(DOM::Document const& document, CrossProcessId expected_document_id, Limits limits, bool activity_only)
{
    FormStateObservation result;
    result.document_id = document.id();
    if (result.document_id != expected_document_id) {
        result.status = Status::DocumentMismatch;
        return result;
    }

    GC::RootVector<GC::Ref<DOM::Node>> pending_nodes;
    Vector<size_t> pending_depths;
    pending_nodes.append(GC::Ref<DOM::Node>(const_cast<DOM::Document&>(document)));
    pending_depths.append(0);
    size_t total_value_code_units = 0;
    size_t total_work_nodes = 0;

    auto mark_unsupported = [&](UnsupportedReason reason) {
        result.status = Status::Unsupported;
        result.unsupported_reason = reason;
        result.fields.clear();
    };

    while (!pending_nodes.is_empty()) {
        auto node_root = pending_nodes.take_last();
        auto depth = pending_depths.take_last();
        ++result.visited_node_count;
        if (++total_work_nodes > limits.max_nodes || result.visited_node_count > limits.max_nodes || depth > limits.max_depth) {
            result.status = Status::LimitExceeded;
            result.fields.clear();
            return result;
        }

        auto& node = *node_root;
        if (auto* element = as_if<DOM::Element>(&node)) {
            if (auto* html_element = as_if<HTMLElement>(element)) {
                if (is_form_associated_custom_element(*html_element)) {
                    mark_unsupported(UnsupportedReason::FormAssociatedCustomElement);
                    return result;
                }
                if (node.is_editable_or_editing_host()) {
                    mark_unsupported(UnsupportedReason::EditableContent);
                    return result;
                }
            }
            if (auto shadow_root = element->shadow_root(); shadow_root && !DOM::is_user_agent_internal(*shadow_root)) {
                mark_unsupported(UnsupportedReason::AuthorShadowTree);
                return result;
            }

            Optional<Field> field;
            if (auto* input = as_if<HTMLInputElement>(element)) {
                auto autocomplete_safety = check_autocomplete_tokens(*input, limits.max_value_code_units);
                if (autocomplete_safety == AutocompleteSafety::Sensitive) {
                    mark_unsupported(UnsupportedReason::SensitiveAutocomplete);
                    return result;
                }
                if (autocomplete_safety == AutocompleteSafety::TooLarge) {
                    result.status = Status::LimitExceeded;
                    result.fields.clear();
                    return result;
                }
                // File selections can remain associated with an input after changing its type.
                if (DOM::RustFFI::rust_html_snapshot_has_files(input)) {
                    mark_unsupported(UnsupportedReason::FileSelection);
                    return result;
                }
                // Do not allow a password value to become serializable by changing the type later.
                if (has_control_flag(*input, DOM::RustFFI::INPUT_PASSWORD_WAS_DIRTY)) {
                    mark_unsupported(UnsupportedReason::PasswordChanged);
                    return result;
                }
                switch (input_type_state(*input)) {
                case InputTypeState::Password:
                    if (has_control_flag(*input, DOM::RustFFI::TEXT_CONTROL_DIRTY_VALUE)) {
                        mark_unsupported(UnsupportedReason::PasswordChanged);
                        return result;
                    }
                    break;
                case InputTypeState::FileUpload:
                    if (DOM::RustFFI::rust_html_snapshot_has_files(input) || has_control_flag(*input, DOM::RustFFI::TEXT_CONTROL_DIRTY_VALUE)) {
                        mark_unsupported(UnsupportedReason::FileSelection);
                        return result;
                    }
                    break;
                case InputTypeState::Checkbox:
                case InputTypeState::RadioButton:
                    if (has_control_flag(*input, DOM::RustFFI::INPUT_DIRTY_CHECKEDNESS)) {
                        result.has_dirty_fields = true;
                        if (!activity_only) {
                            field = Field {
                                .tree_order_index = result.visited_node_count - 1,
                                .kind = Kind::Checkedness,
                                .checked = has_control_flag(*input, DOM::RustFFI::INPUT_CHECKED),
                                .indeterminate = has_control_flag(*input, DOM::RustFFI::INPUT_INDETERMINATE),
                            };
                        }
                    }
                    break;
                case InputTypeState::Hidden:
                case InputTypeState::SubmitButton:
                case InputTypeState::ImageButton:
                case InputTypeState::ResetButton:
                case InputTypeState::Button:
                    mark_unsupported(UnsupportedReason::UnsupportedInputType);
                    return result;
                case InputTypeState::Text:
                case InputTypeState::Search:
                case InputTypeState::Telephone:
                case InputTypeState::URL:
                case InputTypeState::Email:
                case InputTypeState::Date:
                case InputTypeState::Month:
                case InputTypeState::Week:
                case InputTypeState::Time:
                case InputTypeState::LocalDateAndTime:
                case InputTypeState::Number:
                case InputTypeState::Range:
                case InputTypeState::Color:
                    if (has_control_flag(*input, DOM::RustFFI::TEXT_CONTROL_DIRTY_VALUE)) {
                        result.has_dirty_fields = true;
                        if (activity_only)
                            break;
                        auto value = text_control_relevant_value(*input);
                        if (value.length_in_code_units() > limits.max_value_code_units - min(total_value_code_units, limits.max_value_code_units)) {
                            result.status = Status::LimitExceeded;
                            result.fields.clear();
                            return result;
                        }
                        total_value_code_units += value.length_in_code_units();
                        field = Field {
                            .tree_order_index = result.visited_node_count - 1,
                            .kind = Kind::TextValue,
                            .value = move(value),
                        };
                    }
                    break;
                default:
                    mark_unsupported(UnsupportedReason::UnsupportedInputType);
                    return result;
                }
            } else if (auto* textarea = as_if<HTMLTextAreaElement>(element)) {
                auto autocomplete_safety = check_autocomplete_tokens(*textarea, limits.max_value_code_units);
                if (autocomplete_safety == AutocompleteSafety::Sensitive) {
                    mark_unsupported(UnsupportedReason::SensitiveAutocomplete);
                    return result;
                }
                if (autocomplete_safety == AutocompleteSafety::TooLarge) {
                    result.status = Status::LimitExceeded;
                    result.fields.clear();
                    return result;
                }
                if (has_control_flag(*textarea, DOM::RustFFI::TEXT_CONTROL_DIRTY_VALUE)) {
                    result.has_dirty_fields = true;
                    if (!activity_only) {
                        auto value = text_control_relevant_value(*textarea);
                        if (value.length_in_code_units() > limits.max_value_code_units - min(total_value_code_units, limits.max_value_code_units)) {
                            result.status = Status::LimitExceeded;
                            result.fields.clear();
                            return result;
                        }
                        total_value_code_units += value.length_in_code_units();
                        field = Field {
                            .tree_order_index = result.visited_node_count - 1,
                            .kind = Kind::TextValue,
                            .value = move(value),
                        };
                    }
                }
            } else if (auto* select = as_if<HTMLSelectElement>(element)) {
                auto autocomplete_safety = check_autocomplete_tokens(*select, limits.max_value_code_units);
                if (autocomplete_safety == AutocompleteSafety::Sensitive) {
                    mark_unsupported(UnsupportedReason::SensitiveAutocomplete);
                    return result;
                }
                if (autocomplete_safety == AutocompleteSafety::TooLarge) {
                    result.status = Status::LimitExceeded;
                    result.fields.clear();
                    return result;
                }
                bool selection_is_dirty = false;
                Vector<size_t> selected_option_indexes;
                GC::RootVector<GC::Ref<DOM::Node>> select_pending;
                Vector<size_t> select_depths;
                auto initial_remaining_capacity = limits.max_nodes - min(total_work_nodes, limits.max_nodes);
                for (auto* child = select->last_child(); child; child = child->previous_sibling()) {
                    if (select_pending.size() >= initial_remaining_capacity) {
                        result.status = Status::LimitExceeded;
                        result.fields.clear();
                        return result;
                    }
                    select_pending.append(GC::Ref<DOM::Node>(*child));
                    select_depths.append(depth + 1);
                }
                size_t option_index = 0;
                while (!select_pending.is_empty()) {
                    auto select_node_root = select_pending.take_last();
                    auto select_node_depth = select_depths.take_last();
                    if (++total_work_nodes > limits.max_nodes || select_node_depth > limits.max_depth) {
                        result.status = Status::LimitExceeded;
                        result.fields.clear();
                        return result;
                    }
                    auto& select_node = *select_node_root;
                    if (auto* option = as_if<HTMLOptionElement>(&select_node)) {
                        if (option->class_state() & DOM::RustFFI::OPTION_DIRTINESS)
                            selection_is_dirty = true;
                        if (!activity_only && (option->class_state() & DOM::RustFFI::OPTION_SELECTEDNESS))
                            selected_option_indexes.append(option_index);
                        ++option_index;
                    }

                    bool skip_children = is<HTMLSelectElement>(select_node)
                        || is<HTMLHRElement>(select_node)
                        || is<HTMLOptionElement>(select_node)
                        || is<HTMLDataListElement>(select_node);
                    if (is<HTMLOptGroupElement>(select_node)) {
                        for (auto const* ancestor = select_node.parent(); ancestor && ancestor != select; ancestor = ancestor->parent()) {
                            if (is<HTMLOptGroupElement>(*ancestor)) {
                                skip_children = true;
                                break;
                            }
                        }
                    }
                    if (skip_children)
                        continue;

                    auto remaining_capacity = limits.max_nodes - min(total_work_nodes, limits.max_nodes);
                    for (auto* child = select_node.last_child(); child; child = child->previous_sibling()) {
                        if (select_pending.size() >= remaining_capacity) {
                            result.status = Status::LimitExceeded;
                            result.fields.clear();
                            return result;
                        }
                        select_pending.append(GC::Ref<DOM::Node>(*child));
                        select_depths.append(select_node_depth + 1);
                    }
                }
                if (selection_is_dirty) {
                    result.has_dirty_fields = true;
                    if (!activity_only) {
                        Field select_field {
                            .tree_order_index = result.visited_node_count - 1,
                            .kind = Kind::SelectSelection,
                        };
                        select_field.selected_option_indexes = move(selected_option_indexes);
                        field = move(select_field);
                    }
                }
            }

            if (field.has_value()) {
                if (result.fields.size() >= limits.max_fields) {
                    result.status = Status::LimitExceeded;
                    result.fields.clear();
                    return result;
                }
                result.fields.append(field.release_value());
            }
        }

        GC::RootVector<GC::Ref<DOM::Node>> children;
        for (auto* child = node.first_child(); child; child = child->next_sibling()) {
            auto remaining_capacity = limits.max_nodes - min(result.visited_node_count, limits.max_nodes);
            if (pending_nodes.size() >= remaining_capacity || children.size() >= remaining_capacity - pending_nodes.size()) {
                result.status = Status::LimitExceeded;
                result.fields.clear();
                return result;
            }
            children.append(GC::Ref<DOM::Node>(*child));
        }
        for (auto it = children.rbegin(); it != children.rend(); ++it) {
            pending_nodes.append(*it);
            pending_depths.append(depth + 1);
        }
    }

    return result;
}

FormStateObservation::ActivitySummary FormStateObservation::observe_activity(DOM::Document const& document, CrossProcessId expected_document_id, Limits limits)
{
    auto observation = observe_impl(document, expected_document_id, limits, true);
    ActivitySummary summary {
        .status = observation.status,
        .unsupported_reason = observation.unsupported_reason,
        .document_id = observation.document_id,
        .has_dirty_fields = observation.status == Status::Complete && observation.has_dirty_fields,
    };
    VERIFY(observation.fields.is_empty());
    return summary;
}

FormStateObservation::StructuralRoster FormStateObservation::observe_structure(DOM::Document const& document, ExpectedDocument const& expected)
{
    return observe_structure(document, expected, Limits {});
}

FormStateObservation::StructuralRoster FormStateObservation::observe_structure(DOM::Document const& document, ExpectedDocument const& expected, Limits limits)
{
    return observe_structure_impl(document, expected, limits, nullptr);
}

FormStateObservation::CaptureRoster FormStateObservation::capture_state(DOM::Document const& document, ExpectedDocument const& expected, Limits limits)
{
    Vector<Web::HTML::FormStructureObservation::CapturedControl> captured_controls;
    auto structural = observe_structure_impl(document, expected, limits, &captured_controls);
    return {
        .status = structural.status,
        .unsupported_reason = structural.unsupported_reason,
        .document_id = structural.document_id,
        .document_url = move(structural.document_url),
        .document_origin = move(structural.document_origin),
        .visited_node_count = structural.visited_node_count,
        .controls = move(captured_controls),
    };
}

FormStateObservation::StructuralRoster FormStateObservation::observe_structure_impl(DOM::Document const& document, ExpectedDocument const& expected, Limits limits, Vector<Web::HTML::FormStructureObservation::CapturedControl>* captured_controls)
{
    if (captured_controls)
        captured_controls->clear();
    StructuralRoster result {
        .document_id = document.id(),
    };
    auto document_url = document.url();
    auto document_origin = document.origin();
    auto serialized_url = document.serialized_url();
    if (expected.id.namespace_id == 0 || expected.id.local_id == 0 || expected.url.serialize().is_empty()
        || result.document_id != expected.id || document_url != expected.url || document_origin != expected.origin) {
        result.status = Status::DocumentMismatch;
        return result;
    }
    auto origin_size_bound = origin_serialization_size(document_origin);
    if (!origin_size_bound.has_value() || *origin_size_bound > limits.max_identity_bytes
        || serialized_url.bytes().size() > limits.max_identity_bytes) {
        result.status = Status::LimitExceeded;
        return result;
    }
    auto serialized_origin = document_origin.serialize();
    if (serialized_origin.bytes().size() > limits.max_identity_bytes) {
        result.status = Status::LimitExceeded;
        return result;
    }
    result.document_url = move(document_url);
    result.document_origin = move(document_origin);

    struct PathEntry {
        size_t parent_index { SIZE_MAX };
        u32 child_index { 0 };
    };
    struct PendingMetadata {
        size_t parent_index { SIZE_MAX };
        u32 child_index { 0 };
        size_t depth { 0 };
        size_t nearest_select_control { SIZE_MAX };
    };

    GC::RootVector<GC::Ref<DOM::Node>> pending_nodes;
    Vector<PendingMetadata> pending_metadata;
    pending_nodes.append(GC::Ref<DOM::Node>(const_cast<DOM::Document&>(document)));
    pending_metadata.append({});
    Vector<PathEntry> path_entries;
    Vector<size_t> control_path_entries;
    GC::RootVector<GC::Ref<HTMLSelectElement>> select_elements;
    Vector<size_t> control_select_slots;
    GC::RootVector<GC::Ref<HTMLInputElement>> radio_inputs;
    Vector<size_t> radio_control_indices;
    Vector<Optional<Web::HTML::FormStructureObservation::CapturedFieldState>> captured_states;
    Vector<u8> select_has_dirty_option;
    Vector<Vector<u32>> selected_indexes_by_control;
    size_t total_structural_code_units = 0;
    size_t total_structural_options = 0;
    size_t total_locator_components = 0;
    size_t total_captured_value_code_units = 0;

    auto clear_and_fail = [&](Status status, UnsupportedReason reason = UnsupportedReason::None) {
        result.status = status;
        result.unsupported_reason = reason;
        result.controls.clear();
        if (captured_controls)
            captured_controls->clear();
    };
    auto account_string = [&](Optional<Utf16String> const& value) {
        if (!value.has_value())
            return true;
        auto length = value->length_in_code_units();
        if (length > limits.max_total_structural_code_units - min(total_structural_code_units, limits.max_total_structural_code_units))
            return false;
        total_structural_code_units += length;
        return true;
    };
    auto account_fly_string = [&](Optional<Utf16FlyString> const& value) {
        if (!value.has_value())
            return true;
        auto length = value->length_in_code_units();
        if (length > limits.max_total_structural_code_units - min(total_structural_code_units, limits.max_total_structural_code_units))
            return false;
        total_structural_code_units += length;
        return true;
    };
    auto path_for = [&](size_t path_entry_index) {
        Vector<u32> path;
        while (path_entry_index != SIZE_MAX) {
            auto const& entry = path_entries[path_entry_index];
            if (entry.parent_index == SIZE_MAX)
                break;
            path.append(entry.child_index);
            path_entry_index = entry.parent_index;
        }
        path.reverse();
        return path;
    };

    while (!pending_nodes.is_empty()) {
        auto node_root = pending_nodes.take_last();
        auto metadata = pending_metadata.take_last();
        ++result.visited_node_count;
        if (result.visited_node_count > limits.max_nodes || metadata.depth > limits.max_depth) {
            clear_and_fail(Status::LimitExceeded);
            return result;
        }
        auto current_path_index = path_entries.size();
        path_entries.append({ .parent_index = metadata.parent_index, .child_index = metadata.child_index });
        size_t nearest_select_control = metadata.nearest_select_control;

        auto& node = *node_root;
        if (auto* element = as_if<DOM::Element>(&node)) {
            if (auto* html_element = as_if<HTMLElement>(element)) {
                if (is_form_associated_custom_element(*html_element)) {
                    clear_and_fail(Status::Unsupported, UnsupportedReason::FormAssociatedCustomElement);
                    return result;
                }
                if (node.is_editable_or_editing_host()) {
                    clear_and_fail(Status::Unsupported, UnsupportedReason::EditableContent);
                    return result;
                }
            }
            if (auto shadow_root = element->shadow_root(); shadow_root && !DOM::is_user_agent_internal(*shadow_root)) {
                clear_and_fail(Status::Unsupported, UnsupportedReason::AuthorShadowTree);
                return result;
            }

            Optional<StructuralControl> structural_control;
            Optional<Web::HTML::FormStructureObservation::CapturedFieldState> pending_state;
            if (auto* input = as_if<HTMLInputElement>(element)) {
                if (has_control_flag(*input, DOM::RustFFI::INPUT_PASSWORD_WAS_DIRTY)) {
                    clear_and_fail(Status::Unsupported, UnsupportedReason::PasswordChanged);
                    return result;
                }
                if (DOM::RustFFI::rust_html_snapshot_has_files(input)) {
                    clear_and_fail(Status::Unsupported, UnsupportedReason::FileSelection);
                    return result;
                }
                auto remaining_structural_code_units = limits.max_total_structural_code_units - min(total_structural_code_units, limits.max_total_structural_code_units);
                auto autocomplete_safety = check_autocomplete_tokens(*input, remaining_structural_code_units);
                if (autocomplete_safety == AutocompleteSafety::Sensitive) {
                    clear_and_fail(Status::Unsupported, UnsupportedReason::SensitiveAutocomplete);
                    return result;
                }
                if (autocomplete_safety == AutocompleteSafety::TooLarge) {
                    clear_and_fail(Status::LimitExceeded);
                    return result;
                }
                switch (input_type_state(*input)) {
                case InputTypeState::Password:
                    clear_and_fail(Status::Unsupported, UnsupportedReason::PasswordControl);
                    return result;
                case InputTypeState::FileUpload:
                    clear_and_fail(Status::Unsupported, UnsupportedReason::FileControl);
                    return result;
                case InputTypeState::Checkbox:
                    structural_control = StructuralControl { .kind = FormControlKind::Checkbox };
                    if (captured_controls && has_control_flag(*input, DOM::RustFFI::INPUT_DIRTY_CHECKEDNESS))
                        pending_state = Web::HTML::FormStructureObservation::CapturedFieldState { .checked = has_control_flag(*input, DOM::RustFFI::INPUT_CHECKED), .indeterminate = has_control_flag(*input, DOM::RustFFI::INPUT_INDETERMINATE) };
                    break;
                case InputTypeState::RadioButton:
                    structural_control = StructuralControl { .kind = FormControlKind::Radio };
                    if (captured_controls && has_control_flag(*input, DOM::RustFFI::INPUT_DIRTY_CHECKEDNESS))
                        pending_state = Web::HTML::FormStructureObservation::CapturedFieldState { .checked = has_control_flag(*input, DOM::RustFFI::INPUT_CHECKED) };
                    break;
                case InputTypeState::Hidden:
                case InputTypeState::SubmitButton:
                case InputTypeState::ImageButton:
                case InputTypeState::ResetButton:
                case InputTypeState::Button:
                    clear_and_fail(Status::Unsupported, UnsupportedReason::UnsupportedInputType);
                    return result;
                case InputTypeState::Text:
                case InputTypeState::Search:
                case InputTypeState::Telephone:
                case InputTypeState::URL:
                case InputTypeState::Email:
                case InputTypeState::Date:
                case InputTypeState::Month:
                case InputTypeState::Week:
                case InputTypeState::Time:
                case InputTypeState::LocalDateAndTime:
                case InputTypeState::Number:
                case InputTypeState::Range:
                case InputTypeState::Color:
                    structural_control = StructuralControl { .kind = FormControlKind::TextInput };
                    if (captured_controls && has_control_flag(*input, DOM::RustFFI::TEXT_CONTROL_DIRTY_VALUE)) {
                        auto remaining_value_budget = limits.max_value_code_units - min(total_captured_value_code_units, limits.max_value_code_units);
                        auto preflight_value_length = DOM::RustFFI::rust_html_snapshot_value_length(input);
                        if (preflight_value_length > remaining_value_budget) {
                            clear_and_fail(Status::LimitExceeded);
                            return result;
                        }
                        auto value = text_control_relevant_value(*input);
                        auto value_length = value.length_in_code_units();
                        if (value_length != preflight_value_length || value_length > remaining_value_budget) {
                            clear_and_fail(Status::LimitExceeded);
                            return result;
                        }
                        total_captured_value_code_units += value_length;
                        pending_state = Web::HTML::FormStructureObservation::CapturedFieldState { .value = move(value) };
                    }
                    break;
                default:
                    clear_and_fail(Status::Unsupported, UnsupportedReason::UnsupportedInputType);
                    return result;
                }
                if (structural_control.has_value())
                    structural_control->element.input_type = input_type_keyword(*input).to_utf16_string();
            } else if (is<HTMLTextAreaElement>(element)) {
                auto remaining_structural_code_units = limits.max_total_structural_code_units - min(total_structural_code_units, limits.max_total_structural_code_units);
                auto autocomplete_safety = check_autocomplete_tokens(as<HTMLTextAreaElement>(*element), remaining_structural_code_units);
                if (autocomplete_safety == AutocompleteSafety::Sensitive) {
                    clear_and_fail(Status::Unsupported, UnsupportedReason::SensitiveAutocomplete);
                    return result;
                }
                if (autocomplete_safety == AutocompleteSafety::TooLarge) {
                    clear_and_fail(Status::LimitExceeded);
                    return result;
                }
                structural_control = StructuralControl { .kind = FormControlKind::TextArea };
                auto& textarea = as<HTMLTextAreaElement>(*element);
                if (captured_controls && has_control_flag(textarea, DOM::RustFFI::TEXT_CONTROL_DIRTY_VALUE)) {
                    auto remaining_value_budget = limits.max_value_code_units - min(total_captured_value_code_units, limits.max_value_code_units);
                    auto preflight_value_length = DOM::RustFFI::rust_html_snapshot_value_length(&textarea);
                    if (preflight_value_length > remaining_value_budget) {
                        clear_and_fail(Status::LimitExceeded);
                        return result;
                    }
                    auto value = text_control_relevant_value(textarea);
                    auto value_length = value.length_in_code_units();
                    if (value_length != preflight_value_length || value_length > remaining_value_budget) {
                        clear_and_fail(Status::LimitExceeded);
                        return result;
                    }
                    total_captured_value_code_units += value_length;
                    pending_state = Web::HTML::FormStructureObservation::CapturedFieldState { .value = move(value) };
                }
            } else if (auto* select = as_if<HTMLSelectElement>(element)) {
                auto remaining_structural_code_units = limits.max_total_structural_code_units - min(total_structural_code_units, limits.max_total_structural_code_units);
                auto autocomplete_safety = check_autocomplete_tokens(*select, remaining_structural_code_units);
                if (autocomplete_safety == AutocompleteSafety::Sensitive) {
                    clear_and_fail(Status::Unsupported, UnsupportedReason::SensitiveAutocomplete);
                    return result;
                }
                if (autocomplete_safety == AutocompleteSafety::TooLarge) {
                    clear_and_fail(Status::LimitExceeded);
                    return result;
                }
                structural_control = StructuralControl { .kind = select->has_attribute("multiple"_utf16_fly_string) ? FormControlKind::SelectMultiple : FormControlKind::SelectOne };
            } else if (is<HTMLImageElement>(*element)) {
                // Images participate in legacy form named access but have no user-editable control state to capture.
            } else if (auto* html_element = as_if<HTMLElement>(element); html_element && is_form_associated_element(*html_element)) {
                // Controls with state models outside the explicitly supported set cannot
                // silently disappear from a purported complete structural target.
                clear_and_fail(Status::Unsupported, UnsupportedReason::UnsupportedFormControl);
                return result;
            }

            if (structural_control.has_value()) {
                if (result.controls.size() >= limits.max_structural_controls) {
                    clear_and_fail(Status::LimitExceeded);
                    return result;
                }
                auto path = path_for(current_path_index);
                if (path.size() > limits.max_depth || path.size() > limits.max_total_locator_components - min(total_locator_components, limits.max_total_locator_components)) {
                    clear_and_fail(Status::LimitExceeded);
                    return result;
                }
                total_locator_components += path.size();
                if (!attribute_fits_remaining_budget(*element, "id"_utf16_fly_string, total_structural_code_units, limits.max_total_structural_code_units)) {
                    clear_and_fail(Status::LimitExceeded);
                    return result;
                }
                auto id_attribute = element->get_attribute("id"_utf16_fly_string);
                if (!account_string(id_attribute)) {
                    clear_and_fail(Status::LimitExceeded);
                    return result;
                }
                if (!attribute_fits_remaining_budget(*element, "name"_utf16_fly_string, total_structural_code_units, limits.max_total_structural_code_units)) {
                    clear_and_fail(Status::LimitExceeded);
                    return result;
                }
                auto name_attribute = element->get_attribute("name"_utf16_fly_string);
                if (!account_string(name_attribute)) {
                    clear_and_fail(Status::LimitExceeded);
                    return result;
                }
                auto local_name = element->local_name();
                auto namespace_uri = element->namespace_uri();
                auto& control = structural_control.value();
                if (!account_fly_string(namespace_uri) || !account_fly_string(Optional<Utf16FlyString> { local_name })) {
                    clear_and_fail(Status::LimitExceeded);
                    return result;
                }
                control.tree_order_index = result.visited_node_count - 1;
                control.element.child_node_path = move(path);
                control.element.namespace_uri = namespace_uri.has_value() ? Optional<Utf16String> { namespace_uri->to_utf16_string() } : Optional<Utf16String> {};
                control.element.local_name = local_name.to_utf16_string();
                control.element.id_attribute = move(id_attribute);
                control.element.name_attribute = move(name_attribute);
                if (!attribute_fits_remaining_budget(*element, AttributeNames::autocomplete, total_structural_code_units, limits.max_total_structural_code_units)) {
                    clear_and_fail(Status::LimitExceeded);
                    return result;
                }
                if (auto autocomplete = element->get_attribute(AttributeNames::autocomplete); autocomplete.has_value()) {
                    if (FormStructureObservation::has_sensitive_autocomplete_token(autocomplete->utf16_view())) {
                        clear_and_fail(Status::Unsupported, UnsupportedReason::SensitiveAutocomplete);
                        return result;
                    }
                    if (!account_string(autocomplete)) {
                        clear_and_fail(Status::LimitExceeded);
                        return result;
                    }
                    control.element.autocomplete_attribute = move(autocomplete);
                }
                control.element.multiple_attribute = control.kind == FormControlKind::SelectMultiple;
                if (!account_string(control.element.input_type)) {
                    clear_and_fail(Status::LimitExceeded);
                    return result;
                }
                result.controls.append(structural_control.release_value());
                if (captured_controls) {
                    captured_states.append(move(pending_state));
                    select_has_dirty_option.append(0);
                    selected_indexes_by_control.append({});
                }
                control_path_entries.append(current_path_index);
                control_select_slots.append(SIZE_MAX);
                if (auto* input = as_if<HTMLInputElement>(element); input && input_type_state(*input) == InputTypeState::RadioButton) {
                    radio_inputs.append(GC::Ref<HTMLInputElement>(*input));
                    radio_control_indices.append(result.controls.size() - 1);
                }
                if (is<HTMLSelectElement>(*element))
                    nearest_select_control = result.controls.size() - 1;
                if (auto* select = as_if<HTMLSelectElement>(element)) {
                    select_elements.append(GC::Ref<HTMLSelectElement>(*select));
                    control_select_slots.last() = select_elements.size() - 1;
                }
            }

            if (auto* option = as_if<HTMLOptionElement>(element); option && nearest_select_control != SIZE_MAX) {
                auto select_slot = control_select_slots[nearest_select_control];
                if (select_slot == SIZE_MAX || !DOM::RustFFI::rust_html_option_belongs_to_select(option, select_elements[select_slot].ptr())) {
                    clear_and_fail(Status::Unsupported, UnsupportedReason::UnsupportedFormControl);
                    return result;
                }
                auto& select_control = result.controls[nearest_select_control];
                if (select_control.options.size() >= limits.max_options_per_select) {
                    clear_and_fail(Status::LimitExceeded);
                    return result;
                }
                if (total_structural_options >= limits.max_total_structural_options) {
                    clear_and_fail(Status::LimitExceeded);
                    return result;
                }
                if (captured_controls) {
                    auto option_index = select_control.options.size();
                    if ((option->class_state() & DOM::RustFFI::OPTION_SELECTEDNESS))
                        selected_indexes_by_control[nearest_select_control].append(option_index);
                    if (option->class_state() & DOM::RustFFI::OPTION_DIRTINESS)
                        select_has_dirty_option[nearest_select_control] = 1;
                }
                auto option_path = path_for(current_path_index);
                auto select_path = path_for(control_path_entries[nearest_select_control]);
                if (option_path.size() < select_path.size()) {
                    clear_and_fail(Status::Unsupported, UnsupportedReason::UnsupportedFormControl);
                    return result;
                }
                for (size_t path_index = 0; path_index < select_path.size(); ++path_index) {
                    if (option_path[path_index] != select_path[path_index]) {
                        clear_and_fail(Status::Unsupported, UnsupportedReason::UnsupportedFormControl);
                        return result;
                    }
                }
                Vector<u32> relative_path;
                for (size_t path_index = select_path.size(); path_index < option_path.size(); ++path_index)
                    relative_path.append(option_path[path_index]);
                if (relative_path.size() > limits.max_depth || relative_path.size() > limits.max_total_locator_components - min(total_locator_components, limits.max_total_locator_components)) {
                    clear_and_fail(Status::LimitExceeded);
                    return result;
                }
                total_locator_components += relative_path.size();
                if (!attribute_fits_remaining_budget(*option, "id"_utf16_fly_string, total_structural_code_units, limits.max_total_structural_code_units)) {
                    clear_and_fail(Status::LimitExceeded);
                    return result;
                }
                auto option_id = option->get_attribute("id"_utf16_fly_string);
                if (!account_string(option_id)
                    || !attribute_fits_remaining_budget(*option, "value"_utf16_fly_string, total_structural_code_units, limits.max_total_structural_code_units)) {
                    clear_and_fail(Status::LimitExceeded);
                    return result;
                }
                auto option_value = option->get_attribute("value"_utf16_fly_string);
                if (!account_string(option_value)
                    || !attribute_fits_remaining_budget(*option, "label"_utf16_fly_string, total_structural_code_units, limits.max_total_structural_code_units)) {
                    clear_and_fail(Status::LimitExceeded);
                    return result;
                }
                auto option_label = option->get_attribute("label"_utf16_fly_string);
                if (!account_string(option_label)) {
                    clear_and_fail(Status::LimitExceeded);
                    return result;
                }
                select_control.options.append({
                    .child_node_path = move(relative_path),
                    .id_attribute = move(option_id),
                    .value_attribute = move(option_value),
                    .label_attribute = move(option_label),
                });
                ++total_structural_options;
            }
        }

        GC::RootVector<GC::Ref<DOM::Node>> children;
        u32 child_index = 0;
        for (auto* child = node.first_child(); child; child = child->next_sibling()) {
            auto remaining_capacity = limits.max_nodes - min(result.visited_node_count, limits.max_nodes);
            if (pending_nodes.size() >= remaining_capacity || children.size() >= remaining_capacity - pending_nodes.size() || child_index == NumericLimits<u32>::max()) {
                clear_and_fail(Status::LimitExceeded);
                return result;
            }
            children.append(GC::Ref<DOM::Node>(*child));
            ++child_index;
        }
        auto next_child_index = child_index;
        for (auto it = children.rbegin(); it != children.rend(); ++it) {
            pending_nodes.append(*it);
            pending_metadata.append({
                .parent_index = current_path_index,
                .child_index = --next_child_index,
                .depth = metadata.depth + 1,
                .nearest_select_control = nearest_select_control,
            });
        }
    }

    // Radio membership is scoped by the actual tree root, form owner, and nonempty
    // name, matching HTML's radio-button-group definition. Store only deterministic
    // structural metadata, never checkedness.
    for (size_t radio_index = 0; radio_index < radio_inputs.size(); ++radio_index) {
        auto& input = *radio_inputs[radio_index];
        auto name = input.get_attribute("name"_utf16_fly_string);
        if (!name.has_value() || name->is_empty())
            continue;
        size_t first_member_tree_order = NumericLimits<size_t>::max();
        u32 member_count = 0;
        for (size_t other_index = 0; other_index < radio_inputs.size(); ++other_index) {
            auto& other = *radio_inputs[other_index];
            if (&input.root() != &other.root() || form_owner(input) != form_owner(other))
                continue;
            auto other_name = other.get_attribute("name"_utf16_fly_string);
            if (!other_name.has_value() || *other_name != *name)
                continue;
            first_member_tree_order = min(first_member_tree_order, result.controls[radio_control_indices[other_index]].tree_order_index);
            if (member_count == NumericLimits<u32>::max()) {
                clear_and_fail(Status::LimitExceeded);
                return result;
            }
            ++member_count;
        }
        auto& control = result.controls[radio_control_indices[radio_index]];
        control.radio_group_first_member_tree_order_index = first_member_tree_order;
        control.radio_group_member_count = member_count;
    }

    if (captured_controls) {
        using CapturedControl = Web::HTML::FormStructureObservation::CapturedControl;
        using CapturedFieldState = Web::HTML::FormStructureObservation::CapturedFieldState;

        for (size_t control_index = 0; control_index < result.controls.size(); ++control_index) {
            if (result.controls[control_index].kind == FormControlKind::SelectOne || result.controls[control_index].kind == FormControlKind::SelectMultiple) {
                if (select_has_dirty_option[control_index]) {
                    captured_states[control_index] = CapturedFieldState {};
                    for (auto index : selected_indexes_by_control[control_index])
                        captured_states[control_index]->selected_option_indexes.append(index);
                }
            }
        }

        // A named radio group is one state unit. If any member became dirty,
        // capture every current member's checkedness, including reverted state.
        for (size_t radio_index = 0; radio_index < radio_inputs.size(); ++radio_index) {
            auto control_index = radio_control_indices[radio_index];
            auto const& control = result.controls[control_index];
            auto group_first = control.radio_group_first_member_tree_order_index;
            if (!group_first.has_value())
                continue;
            bool group_is_dirty = false;
            for (size_t other_index = 0; other_index < radio_inputs.size(); ++other_index) {
                auto other_control_index = radio_control_indices[other_index];
                if (result.controls[other_control_index].radio_group_first_member_tree_order_index == group_first)
                    group_is_dirty |= has_control_flag(*radio_inputs[other_index], DOM::RustFFI::INPUT_DIRTY_CHECKEDNESS);
            }
            if (!group_is_dirty)
                continue;
            for (size_t other_index = 0; other_index < radio_inputs.size(); ++other_index) {
                auto other_control_index = radio_control_indices[other_index];
                if (result.controls[other_control_index].radio_group_first_member_tree_order_index == group_first)
                    captured_states[other_control_index] = CapturedFieldState { .checked = has_control_flag(*radio_inputs[other_index], DOM::RustFFI::INPUT_CHECKED) };
            }
        }

        for (size_t control_index = 0; control_index < result.controls.size(); ++control_index) {
            auto disposition = captured_states[control_index].has_value()
                ? Web::HTML::FormStructureObservation::StateDisposition::SavedField
                : Web::HTML::FormStructureObservation::StateDisposition::DefaultState;
            captured_controls->append(CapturedControl {
                .witness = result.controls[control_index],
                .disposition = disposition,
                .state = move(captured_states[control_index]),
            });
        }
    }

    return result;
}

}
