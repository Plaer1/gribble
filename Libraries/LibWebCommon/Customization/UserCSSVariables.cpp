/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/CharacterTypes.h>
#include <AK/HashTable.h>
#include <AK/StdLibExtras.h>
#include <AK/StringBuilder.h>
#include <LibGfx/Color.h>
#include <LibWebCommon/Customization/UserCSSVariables.h>

#include <cmath>

namespace Web::Customization {

static constexpr size_t MAX_VARIABLES = 256;
static constexpr size_t MAX_OPTIONS = 128;
static constexpr size_t MAX_NAME_BYTES = 128;
static constexpr size_t MAX_VALUE_BYTES = 8192;
static constexpr size_t MAX_OVERRIDE_BYTES = 128 * 1024;
static constexpr size_t MAX_VARIABLE_METADATA_BYTES = 256 * 1024;
static constexpr size_t MAX_DECLARATIONS_BYTES = 256 * 1024;

static Error invalid_variables(StringView message = "Invalid UserCSS variable settings"sv)
{
    return Error::from_string_view(message);
}

static bool valid_name(StringView name)
{
    if (name.is_empty() || name.bytes().size() > MAX_NAME_BYTES)
        return false;
    for (auto byte : name.bytes()) {
        if (!is_ascii_alphanumeric(byte) && byte != '_' && byte != '-')
            return false;
    }
    return true;
}

static bool is_known_unit(StringView unit)
{
    static constexpr StringView units[] = {
        "em"sv,
        "ex"sv,
        "cap"sv,
        "ch"sv,
        "ic"sv,
        "rem"sv,
        "lh"sv,
        "rlh"sv,
        "vw"sv,
        "vh"sv,
        "vi"sv,
        "vb"sv,
        "vmin"sv,
        "vmax"sv,
        "cm"sv,
        "mm"sv,
        "Q"sv,
        "in"sv,
        "pt"sv,
        "pc"sv,
        "px"sv,
        "deg"sv,
        "grad"sv,
        "rad"sv,
        "turn"sv,
        "s"sv,
        "ms"sv,
        "Hz"sv,
        "kHz"sv,
        "dpi"sv,
        "dpcm"sv,
        "dppx"sv,
        "%"sv,
    };
    for (auto candidate : units) {
        if (candidate == unit)
            return true;
    }
    return false;
}

static bool safe_css_component_value(StringView value)
{
    if (value.bytes().size() > MAX_VALUE_BYTES)
        return false;
    char quote = 0;
    bool escaped = false;
    size_t parentheses = 0;
    size_t brackets = 0;
    auto has_unsupported_function = [&](StringView function_name) {
        if (value.length() < function_name.length() + 1)
            return false;
        for (size_t start = 0; start + function_name.length() < value.length(); ++start) {
            bool same_name = true;
            for (size_t offset = 0; offset < function_name.length(); ++offset) {
                auto left = to_ascii_lowercase(static_cast<u8>(value[start + offset]));
                auto right = static_cast<u8>(function_name[offset]);
                if (left != right) {
                    same_name = false;
                    break;
                }
            }
            if (same_name && value[start + function_name.length()] == '(')
                return true;
        }
        return false;
    };
    if (has_unsupported_function("url"sv) || has_unsupported_function("image"sv) || has_unsupported_function("image-set"sv))
        return false;

    for (size_t index = 0; index < value.bytes().size(); ++index) {
        auto byte = static_cast<u8>(value.bytes()[index]);
        if (byte < 0x20 && byte != '\t')
            return false;
        if (quote) {
            if (escaped) {
                escaped = false;
                continue;
            }
            if (byte == '\\') {
                escaped = true;
                continue;
            }
            if (byte == static_cast<u8>(quote))
                quote = 0;
            continue;
        }
        if (byte == '\'' || byte == '"') {
            quote = static_cast<char>(byte);
            continue;
        }
        if ((byte == '/' && index + 1 < value.bytes().size() && value.bytes()[index + 1] == '*')
            || (byte == '*' && index + 1 < value.bytes().size() && value.bytes()[index + 1] == '/'))
            return false;
        if (byte == '{' || byte == '}' || byte == ';')
            return false;
        if (byte == '(') {
            if (++parentheses > 64)
                return false;
        } else if (byte == ')') {
            if (parentheses == 0)
                return false;
            --parentheses;
        } else if (byte == '[') {
            if (++brackets > 64)
                return false;
        } else if (byte == ']') {
            if (brackets == 0)
                return false;
            --brackets;
        } else if (byte == '\\') {
            if (++index >= value.bytes().size())
                return false;
        }
    }
    return !quote && !escaped && parentheses == 0 && brackets == 0;
}

static Optional<UserCSSVariableOverride const&> find_override(ReadonlySpan<UserCSSVariableOverride> overrides, StringView name)
{
    for (auto const& override : overrides) {
        if (override.name == name)
            return override;
    }
    return {};
}

static Optional<UserCSSSelectOption const&> find_option(ReadonlySpan<UserCSSSelectOption> options, StringView name)
{
    for (auto const& option : options) {
        if (option.name == name)
            return option;
    }
    return {};
}

static bool is_valid_number(StringView text, UserCSSVariable const& variable, double& value)
{
    auto parsed = text.trim_whitespace().to_number<double>();
    if (!parsed.has_value() || !std::isfinite(*parsed))
        return false;
    value = *parsed;
    if ((variable.minimum.has_value() && value < *variable.minimum)
        || (variable.maximum.has_value() && value > *variable.maximum))
        return false;
    if (variable.step.has_value()) {
        auto step = *variable.step;
        if (step <= 0)
            return false;
        auto quotient = value / step;
        if (!std::isfinite(quotient) || std::fabs(quotient - round(quotient)) >= 1e-9)
            return false;
    }
    return true;
}

static ErrorOr<String> resolve_value(UserCSSVariable const& variable, Optional<UserCSSVariableOverride const&> override)
{
    auto selected = override.has_value() ? override->value.bytes_as_string_view() : variable.default_value.bytes_as_string_view();
    if (selected.bytes().size() > MAX_VALUE_BYTES)
        return invalid_variables("UserCSS variable value exceeds 8 KiB"sv);

    String resolved;
    switch (variable.type) {
    case UserCSSVariableType::Text:
        resolved = MUST(String::from_utf8(selected));
        break;
    case UserCSSVariableType::Color:
        if (!Gfx::Color::from_string(selected).has_value())
            return invalid_variables("UserCSS color setting is invalid"sv);
        resolved = MUST(String::from_utf8(selected));
        break;
    case UserCSSVariableType::Checkbox:
        if (selected != "0"sv && selected != "1"sv)
            return invalid_variables("UserCSS checkbox setting must be 0 or 1"sv);
        resolved = MUST(String::from_utf8(selected));
        break;
    case UserCSSVariableType::Select: {
        if (variable.options.is_empty() || variable.options.size() > MAX_OPTIONS)
            return invalid_variables("UserCSS select options are invalid"sv);
        auto option = find_option(variable.options, selected);
        if (!option.has_value())
            return invalid_variables("UserCSS select setting does not name an available option"sv);
        resolved = option->value;
        break;
    }
    case UserCSSVariableType::Number:
    case UserCSSVariableType::Range: {
        double numeric_value = 0;
        if (!is_valid_number(selected, variable, numeric_value))
            return invalid_variables("UserCSS numeric setting violates its syntax, bounds, or step"sv);
        resolved = MUST(String::from_utf8(selected.trim_whitespace()));
        if (variable.unit.has_value()) {
            if (!is_known_unit(*variable.unit))
                return invalid_variables("UserCSS numeric unit is unsupported"sv);
            resolved = MUST(String::formatted("{}{}", resolved, *variable.unit));
        }
        break;
    }
    default:
        return invalid_variables("UserCSS variable type is unsupported"sv);
    }

    if (!safe_css_component_value(resolved.bytes_as_string_view()))
        return invalid_variables("UserCSS value uses unsupported or unsafe CSS component syntax"sv);
    return resolved;
}

ErrorOr<UserCSSResolvedVariables> resolve_usercss_variable_values(ReadonlySpan<UserCSSVariable> variables, ReadonlySpan<UserCSSVariableOverride> overrides)
{
    if (variables.size() > MAX_VARIABLES || overrides.size() > MAX_VARIABLES)
        return invalid_variables("UserCSS variable count exceeds 256"sv);

    HashTable<String> variable_names;
    HashTable<String> override_names;
    size_t total_override_bytes = 0;
    for (auto const& override : overrides) {
        if (!valid_name(override.name.bytes_as_string_view()))
            return invalid_variables("UserCSS override name is invalid"sv);
        if (override_names.set(override.name) != AK::HashSetResult::InsertedNewEntry)
            return invalid_variables("Duplicate UserCSS override name"sv);
        if (override.name.bytes().size() > MAX_OVERRIDE_BYTES - min(total_override_bytes, MAX_OVERRIDE_BYTES))
            return invalid_variables("UserCSS override data exceeds 128 KiB"sv);
        total_override_bytes += override.name.bytes().size();
        if (override.value.bytes().size() > MAX_OVERRIDE_BYTES - min(total_override_bytes, MAX_OVERRIDE_BYTES))
            return invalid_variables("UserCSS override data exceeds 128 KiB"sv);
        total_override_bytes += override.value.bytes().size();
    }

    size_t total_variable_metadata_bytes = 0;
    auto account_metadata_string = [&](StringView value) {
        if (value.bytes().size() > MAX_VARIABLE_METADATA_BYTES - min(total_variable_metadata_bytes, MAX_VARIABLE_METADATA_BYTES))
            return false;
        total_variable_metadata_bytes += value.bytes().size();
        return true;
    };
    for (auto const& variable : variables) {
        if (!valid_name(variable.name.bytes_as_string_view()))
            return invalid_variables("UserCSS variable name is invalid"sv);
        if (variable_names.set(variable.name) != AK::HashSetResult::InsertedNewEntry)
            return invalid_variables("Duplicate UserCSS variable name"sv);
        if (variable.options.size() > MAX_OPTIONS)
            return invalid_variables("UserCSS variable has too many options"sv);
        if ((variable.type == UserCSSVariableType::Select) != !variable.options.is_empty())
            return invalid_variables("UserCSS select options do not match its variable type"sv);
        bool is_numeric = variable.type == UserCSSVariableType::Number || variable.type == UserCSSVariableType::Range;
        if (!is_numeric && (variable.minimum.has_value() || variable.maximum.has_value() || variable.step.has_value() || variable.unit.has_value()))
            return invalid_variables("Numeric constraints are attached to a non-numeric UserCSS variable"sv);
        if (variable.unit.has_value() && !is_known_unit(*variable.unit))
            return invalid_variables("UserCSS variable unit is unsupported"sv);
        if ((variable.minimum.has_value() && !std::isfinite(*variable.minimum))
            || (variable.maximum.has_value() && !std::isfinite(*variable.maximum))
            || (variable.minimum.has_value() && variable.maximum.has_value() && *variable.minimum > *variable.maximum)
            || (variable.step.has_value() && (!std::isfinite(*variable.step) || *variable.step <= 0)))
            return invalid_variables("UserCSS numeric constraints are invalid"sv);
        if (!account_metadata_string(variable.name.bytes_as_string_view())
            || !account_metadata_string(variable.label.bytes_as_string_view())
            || !account_metadata_string(variable.default_value.bytes_as_string_view()))
            return invalid_variables("UserCSS variable metadata exceeds 256 KiB"sv);
        if (variable.unit.has_value() && !account_metadata_string(*variable.unit))
            return invalid_variables("UserCSS variable metadata exceeds 256 KiB"sv);
        HashTable<String> option_names;
        for (auto const& option : variable.options) {
            if (option.name.is_empty() || option.name.bytes().size() > MAX_VALUE_BYTES || option.label.is_empty() || option.label.bytes().size() > MAX_VALUE_BYTES || option.value.bytes().size() > MAX_VALUE_BYTES)
                return invalid_variables("UserCSS select option is invalid"sv);
            if (option_names.set(option.name) != AK::HashSetResult::InsertedNewEntry)
                return invalid_variables("Duplicate UserCSS select option name"sv);
            if (!account_metadata_string(option.name.bytes_as_string_view())
                || !account_metadata_string(option.label.bytes_as_string_view())
                || !account_metadata_string(option.value.bytes_as_string_view()))
                return invalid_variables("UserCSS variable metadata exceeds 256 KiB"sv);
        }
    }

    for (auto const& override : overrides) {
        if (!variable_names.contains(override.name))
            return invalid_variables("UserCSS override names an unknown variable"sv);
    }

    UserCSSResolvedVariables result;
    result.variables.ensure_capacity(variables.size());
    StringBuilder declarations;
    declarations.append(":root {\n"sv);
    for (auto const& variable : variables) {
        auto value = TRY(resolve_value(variable, find_override(overrides, variable.name)));
        declarations.append("  --"sv);
        declarations.append(variable.name);
        declarations.append(": "sv);
        declarations.append(value);
        declarations.append(";\n"sv);
        if (declarations.length() > MAX_DECLARATIONS_BYTES)
            return invalid_variables("Generated UserCSS declarations exceed 256 KiB"sv);
        result.variables.append({ variable.name, move(value) });
    }
    declarations.append("}\n"sv);
    if (declarations.length() > MAX_DECLARATIONS_BYTES)
        return invalid_variables("Generated UserCSS declarations exceed 256 KiB"sv);
    result.css_custom_properties = TRY(declarations.to_string());
    return result;
}

}
