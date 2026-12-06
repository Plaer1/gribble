/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/CharacterTypes.h>
#include <AK/StringUtils.h>
#include <LibWebView/Customization/DependencyPlan.h>

namespace WebView::Customization {

static constexpr size_t maximum_dependency_count = 256;
static constexpr size_t maximum_dependency_url_bytes = 8 * 1024;
static constexpr size_t maximum_resource_name_bytes = 1024;
static constexpr size_t maximum_dependency_metadata_bytes = 64 * 1024;
static constexpr size_t maximum_raw_directives = 4096;
static constexpr size_t maximum_diagnostics = 64;

static void add_error(DependencyPlanResult& result, StringView code, StringView message, size_t line)
{
    result.valid = false;
    if (result.diagnostics.size() >= maximum_diagnostics)
        return;
    result.diagnostics.append({ MUST(String::from_utf8(code)), MUST(String::from_utf8(message)), line });
}

static bool has_ascii_whitespace(StringView input)
{
    return input.find_any_of(" \t\r\n\f"sv).has_value();
}

static bool is_safe_dependency_url(URL::URL const& url)
{
    if (!url.scheme().is_one_of("http"sv, "https"sv) || url.includes_credentials())
        return false;
    auto host = url.host();
    return host.has_value() && !host->is_empty_host();
}

static bool add_bounded_bytes(size_t& total, size_t amount)
{
    if (amount > maximum_dependency_metadata_bytes - min(total, maximum_dependency_metadata_bytes))
        return false;
    total += amount;
    return true;
}

DependencyPlanResult build_dependency_plan(Metadata const& metadata)
{
    DependencyPlanResult result;
    result.valid = true;

    if (metadata.raw_directives.size() > maximum_raw_directives) {
        add_error(result, "too-many-directives"sv, "Dependency metadata exceeds the directive limit"sv, 0);
        return result;
    }

    size_t raw_require_count = 0;
    size_t raw_resource_count = 0;
    size_t total_bytes = 0;
    size_t dependency_index = 0;
    size_t require_index = 0;
    size_t resource_index = 0;
    auto expected_capacity = min(maximum_dependency_count, metadata.require_urls.size());
    auto additional_resources = min(maximum_dependency_count - expected_capacity, metadata.resources.size());
    result.dependencies.ensure_capacity(expected_capacity + additional_resources);

    for (auto const& directive : metadata.raw_directives) {
        auto name = directive.name.bytes_as_string_view();
        if (name != "require"sv && name != "resource"sv)
            continue;

        auto is_resource = name == "resource"sv;
        if (is_resource)
            ++raw_resource_count;
        else
            ++raw_require_count;

        if (result.dependencies.size() >= maximum_dependency_count) {
            add_error(result, "too-many-dependencies"sv, "Dependency plan exceeds 256 entries"sv, directive.line);
            continue;
        }

        auto raw_value = directive.value.bytes_as_string_view();
        if (!add_bounded_bytes(total_bytes, raw_value.bytes().size())) {
            add_error(result, "dependency-metadata-too-large"sv, "Dependency declarations exceed the aggregate byte limit"sv, directive.line);
            continue;
        }

        URL::URL const* resolved_url = nullptr;
        Optional<String> resource_name;
        StringView raw_url;

        if (is_resource) {
            auto separator = raw_value.find_any_of(" \t"sv);
            if (!separator.has_value()) {
                add_error(result, "malformed-resource"sv, "Resource declaration must contain a name and URL"sv, directive.line);
                ++resource_index;
                continue;
            }
            auto name_view = raw_value.substring_view(0, *separator);
            raw_url = raw_value.substring_view(*separator).trim_whitespace();
            if (name_view.is_empty() || raw_url.is_empty() || has_ascii_whitespace(raw_url)) {
                add_error(result, "malformed-resource"sv, "Resource name and URL must be unambiguous single tokens"sv, directive.line);
                ++resource_index;
                continue;
            }
            if (name_view.bytes().size() > maximum_resource_name_bytes) {
                add_error(result, "resource-name-too-large"sv, "Resource name exceeds the 1 KiB limit"sv, directive.line);
                ++resource_index;
                continue;
            }
            if (resource_index >= metadata.resources.size()) {
                add_error(result, "resource-metadata-mismatch"sv, "Raw resource declarations do not match parsed metadata"sv, directive.line);
                ++resource_index;
                continue;
            }
            auto const& resource = metadata.resources[resource_index++];
            if (resource.name != name_view) {
                add_error(result, "resource-metadata-mismatch"sv, "Resource name does not match parsed metadata"sv, directive.line);
                continue;
            }
            resource_name = resource.name;
            resolved_url = &resource.url;
        } else {
            raw_url = raw_value;
            if (raw_url.is_empty() || has_ascii_whitespace(raw_url)) {
                add_error(result, "ambiguous-require"sv, "@require must contain one URL token; extra or integrity-like tokens are unsupported"sv, directive.line);
                ++require_index;
                continue;
            }
            if (require_index >= metadata.require_urls.size()) {
                add_error(result, "require-metadata-mismatch"sv, "Raw @require declarations do not match parsed metadata"sv, directive.line);
                ++require_index;
                continue;
            }
            resolved_url = &metadata.require_urls[require_index++];
        }

        auto serialized_url = resolved_url->serialize().bytes_as_string_view();
        if (raw_url.bytes().size() > maximum_dependency_url_bytes || serialized_url.bytes().size() > maximum_dependency_url_bytes) {
            add_error(result, "dependency-url-too-large"sv, "Dependency URL exceeds the 8 KiB limit"sv, directive.line);
            continue;
        }
        if (!add_bounded_bytes(total_bytes, serialized_url.bytes().size()) || (resource_name.has_value() && !add_bounded_bytes(total_bytes, resource_name->bytes().size()))) {
            add_error(result, "dependency-metadata-too-large"sv, "Dependency plan exceeds the aggregate byte limit"sv, directive.line);
            continue;
        }
        if (!is_safe_dependency_url(*resolved_url)) {
            add_error(result, "unsafe-dependency-url"sv, "Dependency URLs must be credential-free HTTP or HTTPS URLs with a host"sv, directive.line);
            continue;
        }

        result.dependencies.append({
            .kind = is_resource ? DependencyKind::Resource : DependencyKind::Require,
            .declaration_index = dependency_index++,
            .source_line = directive.line,
            .resource_name = move(resource_name),
            .url = *resolved_url,
            .integrity = {},
        });
    }

    if (raw_require_count != metadata.require_urls.size())
        add_error(result, "require-metadata-mismatch"sv, "Raw @require declarations do not match parsed metadata"sv, 0);
    if (raw_resource_count != metadata.resources.size())
        add_error(result, "resource-metadata-mismatch"sv, "Raw resource declarations do not match parsed metadata"sv, 0);

    if (!result.valid)
        result.dependencies.clear();
    return result;
}

}
