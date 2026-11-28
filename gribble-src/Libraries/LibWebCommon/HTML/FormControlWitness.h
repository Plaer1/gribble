/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Optional.h>
#include <AK/Utf16String.h>
#include <AK/Vector.h>
#include <LibWebCommon/Export.h>

namespace Web::HTML {

// Value-free, lossless structural description shared by observation and restore
// validation. Attribute presence is represented separately from its value.
enum class FormControlKind : u8 {
    TextInput,
    TextArea,
    Checkbox,
    Radio,
    SelectOne,
    SelectMultiple,
};

struct WEBCOMMON_API FormElementWitness {
    Vector<u32> child_node_path {};
    Optional<Utf16String> namespace_uri {};
    Utf16String local_name {};
    Optional<Utf16String> id_attribute {};
    Optional<Utf16String> name_attribute {};
    Optional<Utf16String> input_type {};
    Optional<Utf16String> autocomplete_attribute {};
    bool multiple_attribute { false };

    bool operator==(FormElementWitness const&) const = default;
};

struct WEBCOMMON_API FormOptionWitness {
    Vector<u32> child_node_path {};
    Optional<Utf16String> id_attribute {};
    Optional<Utf16String> value_attribute {};
    Optional<Utf16String> label_attribute {};

    bool operator==(FormOptionWitness const&) const = default;
};

struct WEBCOMMON_API FormControlWitness {
    size_t tree_order_index { 0 };
    FormControlKind kind { FormControlKind::TextInput };
    FormElementWitness element {};
    Vector<FormOptionWitness> options {};
    // Numeric first-member tree-order index avoids lossy string IDs and preserves
    // radio grouping semantics for unnamed controls (which remain ungrouped).
    Optional<size_t> radio_group_first_member_tree_order_index {};
    u32 radio_group_member_count { 0 };

    bool operator==(FormControlWitness const&) const = default;
};

}
