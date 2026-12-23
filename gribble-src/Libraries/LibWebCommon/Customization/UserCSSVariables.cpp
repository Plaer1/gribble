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
#include <LibWebCommon/Customization/UserCSSResourcePolicy.h>
#include <LibWebCommon/Customization/UserCSSSections.h>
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
static constexpr size_t MAX_USO_SOURCE_BYTES = UserCSSSectionSet::maximum_source_bytes;
static constexpr size_t MAX_USO_OUTPUT_BYTES = UserCSSSectionSet::maximum_source_bytes;
static constexpr size_t MAX_USO_EXPANDED_CACHE_BYTES = 8 * 1024 * 1024;
static constexpr size_t MAX_USO_PLACEHOLDER_WORK = 65'536;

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
            // CSS escapes can spell a resource-bearing function such as `url()` while hiding its
            // name from the conservative raw-text checks above. Quoted strings handle their own
            // escapes in the branch above; outside a string, fail closed.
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

static ErrorOr<String> resolve_value(UserCSSVariable const& variable, Optional<UserCSSVariableOverride const&> override, bool allow_uso_snippets = false)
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
    case UserCSSVariableType::Select:
    case UserCSSVariableType::Image: {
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

    if (variable.type == UserCSSVariableType::Image) {
        if (!is_safe_user_css_png_image_component_value(resolved.bytes_as_string_view()))
            return invalid_variables("UserCSS image option must be one safe PNG data URL"sv);
    } else if (!(allow_uso_snippets && (variable.type == UserCSSVariableType::Text || variable.type == UserCSSVariableType::Select)) && !safe_css_component_value(resolved.bytes_as_string_view()))
        return invalid_variables("UserCSS value uses unsupported or unsafe CSS component syntax"sv);
    return resolved;
}

static ErrorOr<UserCSSResolvedVariables> resolve_usercss_variable_values_impl(ReadonlySpan<UserCSSVariable> variables, ReadonlySpan<UserCSSVariableOverride> overrides, bool allow_uso_snippets)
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
        bool is_option_backed = variable.type == UserCSSVariableType::Select || variable.type == UserCSSVariableType::Image;
        if (is_option_backed != !variable.options.is_empty())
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
        auto value = TRY(resolve_value(variable, find_override(overrides, variable.name), allow_uso_snippets));
        if (!allow_uso_snippets) {
            declarations.append("  --"sv);
            declarations.append(variable.name);
            declarations.append(": "sv);
            declarations.append(value);
            declarations.append(";\n"sv);
            if (declarations.length() > MAX_DECLARATIONS_BYTES)
                return invalid_variables("Generated UserCSS declarations exceed 256 KiB"sv);
        }
        result.variables.append({ variable.name, move(value), variable.type == UserCSSVariableType::Image });
    }
    if (!allow_uso_snippets) {
        declarations.append("}\n"sv);
        if (declarations.length() > MAX_DECLARATIONS_BYTES)
            return invalid_variables("Generated UserCSS declarations exceed 256 KiB"sv);
        result.css_custom_properties = TRY(declarations.to_string());
    }
    return result;
}

ErrorOr<UserCSSResolvedVariables> resolve_usercss_variable_values(ReadonlySpan<UserCSSVariable> variables, ReadonlySpan<UserCSSVariableOverride> overrides)
{
    return resolve_usercss_variable_values_impl(variables, overrides, false);
}

struct UsoExpansionContext {
    ReadonlySpan<UserCSSVariable const> variables;
    ReadonlySpan<UserCSSResolvedVariable const> resolved_values;
    Vector<Optional<String>> expanded_values;
    Vector<size_t> active_variables;
    size_t cached_expansion_bytes { 0 };
    size_t placeholder_work { 0 };

    Optional<size_t> find_variable(StringView name) const
    {
        for (size_t index = 0; index < variables.size(); ++index) {
            if (variables[index].name == name)
                return index;
        }
        return {};
    }

    ErrorOr<String> expand_variable(size_t index)
    {
        // The pinned USO preprocessor recursively expands select/dropdown snippets. Other types
        // are values, even when their literal text happens to contain placeholder syntax.
        if (variables[index].type != UserCSSVariableType::Select)
            return resolved_values[index].value;
        if (expanded_values[index].has_value())
            return *expanded_values[index];
        if (active_variables.contains([&](size_t active_index) { return active_index == index; }))
            return String {};

        active_variables.append(index);
        auto expanded = expand(resolved_values[index].value.bytes_as_string_view(), MAX_USO_EXPANDED_CACHE_BYTES);
        active_variables.take_last();
        if (expanded.is_error())
            return expanded.release_error();
        if (expanded.value().bytes().size() > MAX_USO_EXPANDED_CACHE_BYTES - min(cached_expansion_bytes, MAX_USO_EXPANDED_CACHE_BYTES))
            return invalid_variables("USO expanded variable cache exceeds 8 MiB"sv);
        cached_expansion_bytes += expanded.value().bytes().size();
        expanded_values[index] = expanded.value();
        return expanded.release_value();
    }

    static bool is_hex_digit(u8 byte)
    {
        return (byte >= '0' && byte <= '9') || (byte >= 'a' && byte <= 'f') || (byte >= 'A' && byte <= 'F');
    }

    static u8 hex_value(u8 byte)
    {
        if (byte >= '0' && byte <= '9')
            return byte - '0';
        return to_ascii_lowercase(byte) - 'a' + 10;
    }

    static bool is_token_name_byte(u8 byte)
    {
        return is_ascii_alphanumeric(byte) || byte == '_' || byte == '-';
    }

    ErrorOr<String> expand(StringView input, size_t output_limit = MAX_USO_OUTPUT_BYTES)
    {
        StringBuilder output;
        auto output_limit_error = [&] {
            return invalid_variables(output_limit == MAX_USO_OUTPUT_BYTES ? "USO output exceeds 2 MiB"sv : "USO expanded variable exceeds 8 MiB"sv);
        };
        size_t cursor = 0;
        while (cursor < input.length()) {
            auto token_start = input.find("/*[["sv, cursor);
            if (!token_start.has_value()) {
                auto tail = input.substring_view(cursor);
                if (tail.bytes().size() > output_limit - min(output.length(), output_limit))
                    return output_limit_error();
                output.append(tail);
                break;
            }

            auto prefix = input.substring_view(cursor, *token_start - cursor);
            if (prefix.bytes().size() > output_limit - min(output.length(), output_limit))
                return output_limit_error();
            output.append(prefix);
            auto name_start = *token_start + 4;
            if (++placeholder_work > MAX_USO_PLACEHOLDER_WORK)
                return invalid_variables("USO placeholder work exceeds 65,536 tokens"sv);

            auto name_end = name_start;
            while (name_end < input.length() && name_end - name_start < MAX_NAME_BYTES && is_token_name_byte(static_cast<u8>(input[name_end])))
                ++name_end;
            bool has_valid_name = name_end > name_start
                && name_end - name_start <= MAX_NAME_BYTES
                && input.substring_view(name_end).starts_with("]]*/"sv);
            if (!has_valid_name) {
                auto literal_open = input.substring_view(*token_start, 4);
                if (literal_open.bytes().size() > output_limit - min(output.length(), output_limit))
                    return output_limit_error();
                output.append(literal_open);
                cursor = name_start;
                continue;
            }

            auto name = input.substring_view(name_start, name_end - name_start);
            auto token_end = name_end;
            auto complete_token = input.substring_view(*token_start, token_end + 4 - *token_start);

            Optional<size_t> variable_index;
            bool rgb_fallback = false;
            variable_index = find_variable(name);
            if (!variable_index.has_value() && name.ends_with("-rgb"sv)) {
                auto base_name = name.substring_view(0, name.length() - 4);
                auto base_index = find_variable(base_name);
                if (base_index.has_value() && variables[*base_index].type == UserCSSVariableType::Color) {
                    variable_index = base_index;
                    rgb_fallback = true;
                }
            }

            if (!variable_index.has_value()) {
                if (complete_token.bytes().size() > output_limit - min(output.length(), output_limit))
                    return output_limit_error();
                output.append(complete_token);
                cursor = token_end + 4;
                continue;
            }

            auto suffix_start = token_end + 4;
            bool has_alpha_suffix = suffix_start + 2 <= input.length()
                && is_hex_digit(static_cast<u8>(input[suffix_start]))
                && is_hex_digit(static_cast<u8>(input[suffix_start + 1]))
                && (suffix_start + 2 == input.length() || (!is_ascii_alphanumeric(input[suffix_start + 2]) && input[suffix_start + 2] != '_'));
            if (rgb_fallback && has_alpha_suffix)
                return invalid_variables("USO color-rgb fallback cannot be combined with an alpha suffix"sv);

            String replacement;
            if (rgb_fallback) {
                auto color_value = TRY(expand_variable(*variable_index));
                auto color = Gfx::Color::from_string(color_value.bytes_as_string_view());
                if (!color.has_value())
                    return invalid_variables("USO color-rgb fallback requires a supported color"sv);
                replacement = MUST(String::formatted("{}, {}, {}", color->red(), color->green(), color->blue()));
            } else if (has_alpha_suffix && variables[*variable_index].type == UserCSSVariableType::Color) {
                auto color_value = TRY(expand_variable(*variable_index));
                auto color = Gfx::Color::from_string(color_value.bytes_as_string_view());
                if (!color.has_value())
                    return invalid_variables("USO alpha suffix requires a supported color"sv);
                // USO replaces the original alpha and needs literal hex even when CSS serializes the color as rgb().
                replacement = TRY(String::formatted("#{:02x}{:02x}{:02x}{}", color->red(), color->green(), color->blue(), input.substring_view(suffix_start, 2)));
                suffix_start += 2;
            } else {
                replacement = TRY(expand_variable(*variable_index));
                if (has_alpha_suffix && variables[*variable_index].type != UserCSSVariableType::Color)
                    suffix_start += 2;
            }

            if (replacement.bytes().size() > output_limit - min(output.length(), output_limit))
                return output_limit_error();
            output.append(replacement);
            cursor = suffix_start;
        }
        return output.to_string();
    }
};

ErrorOr<String> preprocess_usercss_uso(StringView original_source, ReadonlySpan<UserCSSVariableOverride> overrides)
{
    if (original_source.bytes().size() > MAX_USO_SOURCE_BYTES)
        return invalid_variables("USO source exceeds 2 MiB"sv);

    auto parsed = parse_usercss_metadata(original_source);
    if (!parsed.is_valid() || !parsed.metadata.has_value() || parsed.metadata->preprocessor != UserCSSPreprocessor::Uso)
        return invalid_variables("USO preprocessing requires valid metadata with @preprocessor uso"sv);

    auto resolved = TRY(resolve_usercss_variable_values_impl(parsed.metadata->variables, overrides, true));
    auto const& metadata_range = parsed.metadata->metadata_comment_range;
    StringBuilder source_body;
    source_body.append(original_source.substring_view(0, metadata_range.start));
    source_body.append(original_source.substring_view(metadata_range.end));
    auto body = TRY(source_body.to_string());

    UsoExpansionContext context {
        .variables = parsed.metadata->variables,
        .resolved_values = resolved.variables,
        .expanded_values = {},
        .active_variables = {},
        .cached_expansion_bytes = 0,
        .placeholder_work = 0,
    };
    context.expanded_values.resize(parsed.metadata->variables.size());
    auto cooked_css = TRY(context.expand(body.bytes_as_string_view()));
    if (cooked_css.bytes().size() > MAX_USO_OUTPUT_BYTES)
        return invalid_variables("USO output exceeds 2 MiB"sv);

    if (check_user_css_resource_policy(cooked_css.bytes_as_string_view()).is_error())
        return invalid_variables("USO output violates the final CSS resource policy"sv);
    auto sections = UserCSSSectionSet::parse(cooked_css);
    if (sections.is_error() || !sections.value().is_valid())
        return invalid_variables("USO output has invalid document sections"sv);
    return cooked_css;
}

}
