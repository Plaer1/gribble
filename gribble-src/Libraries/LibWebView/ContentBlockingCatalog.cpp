/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/JsonArray.h>
#include <AK/JsonObject.h>
#include <AK/JsonParser.h>
#include <AK/QuickSort.h>
#include <AK/StdLibExtras.h>
#include <AK/StringBuilder.h>
#include <LibURL/Parser.h>
#include <LibWebView/ContentBlockingCatalog.h>

namespace WebView {

static constexpr size_t MAX_CATALOG_BYTES = 4 * 1024 * 1024;
static constexpr size_t MAX_ENTRIES = 4096;
static constexpr size_t MAX_TITLE_BYTES = 512;
static constexpr size_t MAX_URL_BYTES = 8192;
static constexpr size_t MAX_SOURCE_ID_BYTES = MAX_URL_BYTES + MAX_TITLE_BYTES + 16;
static constexpr size_t MAX_LOCAL_PATH_BYTES = 4096;
static constexpr size_t MAX_MIRRORS_PER_ENTRY = 32;
static constexpr size_t MAX_PROVENANCE_PER_ENTRY = 64;
static constexpr size_t MAX_URL_ALTERNATIVES_PER_SOURCE = 64;

static Error invalid_catalog_input()
{
    return Error::from_string_literal("Invalid content blocking catalog input");
}

static bool has_forbidden_control_characters(StringView value)
{
    for (auto byte : value.bytes()) {
        if (byte == 0 || byte < 0x20 || byte == 0x7f)
            return true;
    }
    return false;
}

static Optional<URL::URL> parse_network_url(StringView value)
{
    if (value.is_empty() || value.length() > MAX_URL_BYTES || has_forbidden_control_characters(value))
        return {};

    auto parsed_url = URL::Parser::basic_parse(value);
    if (!parsed_url.has_value())
        return {};

    auto url = parsed_url.release_value();
    if (!url.scheme().is_one_of("http"sv, "https"sv) || url.includes_credentials())
        return {};

    auto default_port = URL::default_port_for_scheme(url.scheme());
    if (url.port().has_value() && default_port.has_value() && *url.port() == *default_port)
        url.set_port({});
    url.set_fragment({});
    return url;
}

static String canonical_url(URL::URL const& url)
{
    return url.serialize();
}

static String stable_id_for(StringView canonical_primary_url)
{
    StringBuilder builder;
    builder.append("url:"sv);
    builder.append(canonical_primary_url);
    return MUST(builder.to_string());
}

static Optional<URL::URL> reviewed_upstream_alias(StringView asset_id, Vector<URL::URL> const& urls)
{
    // uAssets assembles this distribution from the same EasyList template inputs.
    // See uBlockOrigin/uAssets tools/make-easylist.sh and templates/easylist.template.
    // Keep this mapping narrow: matching titles or homepages do not establish list identity.
    if (asset_id == "easylist"sv && any_of(urls, [](auto const& url) {
            return url.serialize() == "https://ublockorigin.github.io/uAssets/thirdparties/easylist.txt"sv;
        }))
        return parse_network_url("https://easylist.to/easylist/easylist.txt"sv);
    return {};
}

static void add_url_if_missing(ContentBlockingCatalogEntry& entry, URL::URL const& url)
{
    auto text = canonical_url(url);
    if (canonical_url(entry.url) == text || any_of(entry.mirrors, [&](auto const& mirror) { return canonical_url(mirror) == text; }))
        return;
    entry.mirrors.append(url);
}

static void add_provenance_if_missing(ContentBlockingCatalogEntry& entry, ContentBlockingCatalogProvenance provenance)
{
    bool const already_present = any_of(entry.provenance, [&](auto const& existing) {
        if (existing.ecosystem != provenance.ecosystem || existing.source_id != provenance.source_id
            || existing.display_name != provenance.display_name || existing.urls.size() != provenance.urls.size())
            return false;
        return all_of(existing.urls, [&](auto const& url) {
            return any_of(provenance.urls, [&](auto const& other) { return canonical_url(url) == canonical_url(other); });
        });
    });
    if (!already_present)
        entry.provenance.append(move(provenance));
}

static void normalize_entry(ContentBlockingCatalogEntry& entry)
{
    Vector<URL::URL> urls;
    urls.append(entry.url);
    for (auto const& mirror : entry.mirrors)
        urls.append(mirror);

    String stable_primary_url = canonical_url(urls[0]);
    for (auto const& url : urls) {
        if (canonical_url(url) < stable_primary_url)
            stable_primary_url = canonical_url(url);
    }
    quick_sort(urls, [](auto const& left, auto const& right) {
        bool const left_is_https = left.scheme() == "https"sv;
        bool const right_is_https = right.scheme() == "https"sv;
        if (left_is_https != right_is_https)
            return left_is_https;
        return canonical_url(left) < canonical_url(right);
    });

    entry.url = urls.take(0);
    entry.mirrors.clear();
    for (auto& url : urls)
        entry.mirrors.append(move(url));
    entry.stable_id = stable_id_for(stable_primary_url);
}

static void merge_entry(ContentBlockingCatalogEntry& target, ContentBlockingCatalogEntry source)
{
    add_url_if_missing(target, source.url);
    for (auto const& mirror : source.mirrors)
        add_url_if_missing(target, mirror);

    if (source.category != target.category)
        target.category = ContentBlockingCategory::Multipurpose;
    target.recommended_by_upstream = target.recommended_by_upstream || source.recommended_by_upstream;
    for (auto& provenance : source.provenance)
        add_provenance_if_missing(target, move(provenance));

    if (source.title < target.title)
        target.title = move(source.title);
    normalize_entry(target);
}

static bool has_text(StringView text, StringView sought)
{
    if (sought.length() > text.length())
        return false;
    for (size_t index = 0; index + sought.length() <= text.length(); ++index) {
        if (text.substring_view(index, sought.length()).equals_ignoring_ascii_case(sought))
            return true;
    }
    return false;
}

static ContentBlockingCategory brave_category(StringView title, StringView description, bool has_languages)
{
    if (has_languages)
        return ContentBlockingCategory::Language;
    if (has_text(title, "cookie"sv) || has_text(description, "cookie"sv))
        return ContentBlockingCategory::Cookies;
    if (has_text(title, "social"sv) || has_text(description, "social"sv))
        return ContentBlockingCategory::Social;
    if (has_text(title, "privacy"sv) || has_text(description, "privacy"sv))
        return ContentBlockingCategory::Privacy;
    if (has_text(title, "malware"sv) || has_text(title, "malicious"sv) || has_text(description, "malware"sv))
        return ContentBlockingCategory::Malware;
    if (has_text(title, "unbreak"sv) || has_text(description, "unbreak"sv))
        return ContentBlockingCategory::Unbreak;
    if (has_text(title, "annoyance"sv) || has_text(description, "annoyance"sv))
        return ContentBlockingCategory::Annoyances;
    if (has_text(title, "ad"sv) || has_text(description, "advertising"sv))
        return ContentBlockingCategory::Ads;
    return ContentBlockingCategory::Other;
}

static ContentBlockingCategory ublock_category(StringView asset_id, StringView group, StringView group2, bool has_language)
{
    if (has_language || group == "regions"sv)
        return ContentBlockingCategory::Language;
    if (group2 == "cookies"sv || has_text(asset_id, "cookie"sv))
        return ContentBlockingCategory::Cookies;
    if (group2 == "social"sv || has_text(asset_id, "social"sv))
        return ContentBlockingCategory::Social;
    if (asset_id == "ublock-unbreak"sv || asset_id == "ublock-quick-fixes"sv)
        return ContentBlockingCategory::Unbreak;
    if (group == "ads"sv || asset_id == "ublock-filters"sv)
        return ContentBlockingCategory::Ads;
    if (group == "privacy"sv || asset_id == "ublock-privacy"sv)
        return ContentBlockingCategory::Privacy;
    if (group == "malware"sv || asset_id == "ublock-badware"sv)
        return ContentBlockingCategory::Malware;
    if (group == "annoyances"sv)
        return ContentBlockingCategory::Annoyances;
    if (group == "multipurpose"sv)
        return ContentBlockingCategory::Multipurpose;
    return ContentBlockingCategory::Other;
}

static String string_or_empty(Optional<String const&> value)
{
    return value.has_value() ? *value : String {};
}

static ErrorOr<ContentBlockingCatalogEntry> make_entry(String title, ContentBlockingCategory category, bool recommended, ContentBlockingCatalogProvenance provenance)
{
    if (provenance.urls.is_empty())
        return invalid_catalog_input();

    ContentBlockingCatalogEntry entry;
    entry.title = move(title);
    entry.category = category;
    entry.recommended_by_upstream = recommended;
    entry.enabled_by_default = false;
    entry.trust_tier = ContentBlockingTrustTier::Ordinary;
    entry.url = provenance.urls[0];
    for (size_t index = 1; index < provenance.urls.size(); ++index)
        entry.mirrors.append(provenance.urls[index]);
    entry.provenance.append(move(provenance));
    normalize_entry(entry);
    return entry;
}

ErrorOr<void> ContentBlockingCatalog::add_diagnostic(ContentBlockingCatalogDiagnosticKind kind, StringView source_id, StringView message)
{
    if (m_diagnostics.size() >= MAX_ENTRIES * 4)
        return invalid_catalog_input();
    TRY(m_diagnostics.try_append({ kind, TRY(String::from_utf8(source_id)), TRY(String::from_utf8(message)) }));
    return {};
}

static size_t root_index(Vector<size_t>& parents, size_t index)
{
    auto root = index;
    while (parents[root] != root)
        root = parents[root];
    while (parents[index] != index) {
        auto parent = parents[index];
        parents[index] = root;
        index = parent;
    }
    return root;
}

ErrorOr<void> ContentBlockingCatalog::add_entry(ContentBlockingCatalogEntry entry)
{
    if (entry.mirrors.size() > MAX_MIRRORS_PER_ENTRY || entry.provenance.size() > MAX_PROVENANCE_PER_ENTRY) {
        TRY(add_diagnostic(ContentBlockingCatalogDiagnosticKind::ResourceLimit, entry.stable_id, "Catalog entry exceeds the mirror or provenance limit"sv));
        return invalid_catalog_input();
    }

    Vector<String> candidate_urls;
    TRY(candidate_urls.try_append(canonical_url(entry.url)));
    for (auto const& mirror : entry.mirrors)
        TRY(candidate_urls.try_append(canonical_url(mirror)));

    Vector<size_t> overlapping_entries;
    for (auto const& url : candidate_urls) {
        auto mapped_index = m_url_to_entry_index.get(url);
        if (!mapped_index.has_value())
            continue;
        auto root = root_index(m_parent_indices, *mapped_index);
        if (!overlapping_entries.contains_slow(root))
            overlapping_entries.append(root);
    }

    if (overlapping_entries.is_empty()) {
        if (m_entries.size() >= MAX_ENTRIES)
            return invalid_catalog_input();
        auto index = m_entries.size();
        TRY(m_entries.try_append(move(entry)));
        TRY(m_parent_indices.try_append(index));
        for (auto const& url : candidate_urls) {
            if (!m_url_to_entry_index.contains(url))
                TRY(m_url_to_entry_index.try_set(url, index));
        }
        return {};
    }

    auto target_index = overlapping_entries[0];
    merge_entry(m_entries[target_index], move(entry));
    for (size_t index = 1; index < overlapping_entries.size(); ++index) {
        auto source_index = overlapping_entries[index];
        merge_entry(m_entries[target_index], move(m_entries[source_index]));
        m_parent_indices[source_index] = target_index;
    }
    if (m_entries[target_index].mirrors.size() > MAX_MIRRORS_PER_ENTRY || m_entries[target_index].provenance.size() > MAX_PROVENANCE_PER_ENTRY) {
        TRY(add_diagnostic(ContentBlockingCatalogDiagnosticKind::ResourceLimit, m_entries[target_index].stable_id, "Merged entry exceeds the mirror or provenance limit"sv));
        return invalid_catalog_input();
    }
    for (auto const& url : candidate_urls) {
        if (!m_url_to_entry_index.contains(url))
            TRY(m_url_to_entry_index.try_set(url, target_index));
    }
    return {};
}

static Optional<String> required_string(JsonObject const& object, StringView key)
{
    auto value = object.get_string(key);
    if (!value.has_value() || value->is_empty() || value->bytes().size() > MAX_TITLE_BYTES || has_forbidden_control_characters(*value))
        return {};
    return *value;
}

ErrorOr<ContentBlockingCatalog> ContentBlockingCatalog::from_upstream_json(StringView brave_catalog, StringView ublock_assets)
{
    if (brave_catalog.bytes().size() > MAX_CATALOG_BYTES || ublock_assets.bytes().size() > MAX_CATALOG_BYTES)
        return invalid_catalog_input();

    ContentBlockingCatalog catalog;

    auto brave_json = TRY(JsonParser::parse(brave_catalog));
    if (!brave_json.is_array() || brave_json.as_array().size() > MAX_ENTRIES)
        return invalid_catalog_input();

    HashTable<String> seen_brave_ids;
    for (auto const& item : brave_json.as_array().values()) {
        if (!item.is_object()) {
            TRY(catalog.add_diagnostic(ContentBlockingCatalogDiagnosticKind::MalformedCatalog, "brave"sv, "Brave catalog record is not an object"sv));
            continue;
        }
        auto const& object = item.as_object();
        auto id = required_string(object, "uuid"sv);
        auto title = required_string(object, "title"sv);
        auto sources = object.get_array("sources"sv);
        if (!id.has_value() || !title.has_value() || !sources.has_value()) {
            TRY(catalog.add_diagnostic(ContentBlockingCatalogDiagnosticKind::MissingField, "brave"sv, "Brave record requires uuid, title, and sources"sv));
            continue;
        }
        if (id->bytes().size() > MAX_SOURCE_ID_BYTES || seen_brave_ids.contains(*id)) {
            TRY(catalog.add_diagnostic(ContentBlockingCatalogDiagnosticKind::DuplicateId, *id, "Duplicate or overlong Brave UUID"sv));
            continue;
        }
        TRY(seen_brave_ids.try_set(*id));

        auto description = string_or_empty(object.get_string("desc"sv));
        bool const has_languages = object.get_array("langs"sv).has_value() && !object.get_array("langs"sv)->is_empty();
        Optional<bool> upstream_enabled = object.get_bool("default_enabled"sv);

        for (auto const& source_value : sources->values()) {
            if (!source_value.is_object()) {
                TRY(catalog.add_diagnostic(ContentBlockingCatalogDiagnosticKind::MalformedCatalog, *id, "Brave source is not an object"sv));
                continue;
            }
            auto const& source = source_value.as_object();
            auto source_url_text = source.get_string("url"sv);
            if (!source_url_text.has_value()) {
                TRY(catalog.add_diagnostic(ContentBlockingCatalogDiagnosticKind::MissingField, *id, "Brave source is missing url"sv));
                continue;
            }
            auto source_title = required_string(source, "title"sv).value_or(*title);
            auto format = source.get_string("format"sv);
            if (!format.has_value()) {
                TRY(catalog.add_diagnostic(ContentBlockingCatalogDiagnosticKind::MissingField, *id, "Brave source is missing format"sv));
                continue;
            }
            if (*format != "Standard"sv) {
                TRY(catalog.add_diagnostic(ContentBlockingCatalogDiagnosticKind::UnsupportedFormat, *id, TRY(String::formatted("Unsupported Brave source format: {}", *format))));
                continue;
            }
            auto parsed_url = parse_network_url(*source_url_text);
            if (!parsed_url.has_value()) {
                TRY(catalog.add_diagnostic(ContentBlockingCatalogDiagnosticKind::InvalidUrl, *id, "Brave source URL is invalid, non-HTTP(S), credentialed, or too long"sv));
                continue;
            }

            auto source_id = TRY(String::formatted("brave:{}:{}", *id, canonical_url(*parsed_url)));
            auto category = brave_category(source_title, description, has_languages);

            ContentBlockingCatalogProvenance provenance {
                .source_id = move(source_id),
                .display_name = source_title,
                .ecosystem = ContentBlockingEcosystem::Brave,
                .category = category,
                .urls = { parsed_url.release_value() },
                .license = {},
                .upstream_default_enabled = upstream_enabled,
                .upstream_disabled = {},
                .preferred_by_upstream = false,
            };
            bool const recommended = upstream_enabled.value_or(false);
            auto entry = TRY(make_entry(move(source_title), category, recommended, move(provenance)));
            TRY(catalog.add_entry(move(entry)));
        }
    }

    auto ublock_json = TRY(JsonParser::parse(ublock_assets));
    if (!ublock_json.is_object() || ublock_json.as_object().size() > MAX_ENTRIES)
        return invalid_catalog_input();

    HashTable<String> seen_ublock_ids;
    TRY(ublock_json.as_object().try_for_each_member([&](String const& asset_id, JsonValue const& value) -> ErrorOr<void> {
        if (catalog.m_entries.size() >= MAX_ENTRIES)
            return invalid_catalog_input();
        if (asset_id.bytes().size() > MAX_SOURCE_ID_BYTES || seen_ublock_ids.contains(asset_id)) {
            TRY(catalog.add_diagnostic(ContentBlockingCatalogDiagnosticKind::DuplicateId, asset_id, "Duplicate or overlong uBO asset ID"sv));
            return {};
        }
        TRY(seen_ublock_ids.try_set(asset_id));
        if (!value.is_object()) {
            TRY(catalog.add_diagnostic(ContentBlockingCatalogDiagnosticKind::MalformedCatalog, asset_id, "uBO asset record is not an object"sv));
            return {};
        }
        auto const& asset = value.as_object();
        auto content_type = asset.get_string("content"sv);
        if (!content_type.has_value()) {
            TRY(catalog.add_diagnostic(ContentBlockingCatalogDiagnosticKind::MissingField, asset_id, "uBO asset is missing content type"sv));
            return {};
        }
        if (*content_type != "filters"sv) {
            TRY(catalog.add_diagnostic(ContentBlockingCatalogDiagnosticKind::UnsupportedAsset, asset_id, TRY(String::formatted("Skipped non-filter uBO asset category: {}", *content_type))));
            return {};
        }
        auto title = required_string(asset, "title"sv);
        auto content_urls = asset.get("contentURL"sv);
        auto cdn_urls = asset.get("cdnURLs"sv);
        if (!title.has_value() || !content_urls.has_value()) {
            TRY(catalog.add_diagnostic(ContentBlockingCatalogDiagnosticKind::MissingField, asset_id, "uBO filter asset requires title and contentURL"sv));
            return {};
        }

        auto alternative_count = [](JsonValue const& value) -> size_t {
            if (value.is_array())
                return value.as_array().size();
            return 1;
        };
        if (alternative_count(*content_urls) + (cdn_urls.has_value() ? alternative_count(*cdn_urls) : 0) > MAX_URL_ALTERNATIVES_PER_SOURCE) {
            TRY(catalog.add_diagnostic(ContentBlockingCatalogDiagnosticKind::ResourceLimit, asset_id, "uBO source has too many full-list URL alternatives"sv));
            return {};
        }

        Vector<URL::URL> urls;
        auto append_url = [&](StringView candidate) -> ErrorOr<void> {
            auto parsed_url = parse_network_url(candidate);
            if (!parsed_url.has_value()) {
                TRY(catalog.add_diagnostic(ContentBlockingCatalogDiagnosticKind::InvalidUrl, asset_id, "Ignored invalid, credentialed, non-HTTP(S), or overlong uBO contentURL alternative"sv));
                return {};
            }
            auto canonical = canonical_url(*parsed_url);
            if (!any_of(urls, [&](auto const& existing) { return canonical_url(existing) == canonical; }))
                TRY(urls.try_append(parsed_url.release_value()));
            return {};
        };
        if (content_urls->is_string()) {
            TRY(append_url(content_urls->as_string()));
        } else if (content_urls->is_array()) {
            for (auto const& alternative : content_urls->as_array().values()) {
                if (alternative.is_string())
                    TRY(append_url(alternative.as_string()));
                else
                    TRY(catalog.add_diagnostic(ContentBlockingCatalogDiagnosticKind::InvalidUrl, asset_id, "uBO contentURL alternative is not a string"sv));
            }
        } else {
            TRY(catalog.add_diagnostic(ContentBlockingCatalogDiagnosticKind::MalformedCatalog, asset_id, "uBO contentURL must be a string or string array"sv));
            return {};
        }
        if (cdn_urls.has_value()) {
            if (cdn_urls->is_string()) {
                TRY(append_url(cdn_urls->as_string()));
            } else if (cdn_urls->is_array()) {
                for (auto const& alternative : cdn_urls->as_array().values()) {
                    if (alternative.is_string())
                        TRY(append_url(alternative.as_string()));
                    else
                        TRY(catalog.add_diagnostic(ContentBlockingCatalogDiagnosticKind::InvalidUrl, asset_id, "uBO cdnURLs alternative is not a string"sv));
                }
            } else {
                TRY(catalog.add_diagnostic(ContentBlockingCatalogDiagnosticKind::MalformedCatalog, asset_id, "uBO cdnURLs must be a string or string array"sv));
            }
        }
        if (urls.is_empty()) {
            TRY(catalog.add_diagnostic(ContentBlockingCatalogDiagnosticKind::NoNetworkUrl, asset_id, "uBO filter asset has no usable HTTP(S) contentURL; local packaged paths are not imported"sv));
            return {};
        }

        auto group = string_or_empty(asset.get_string("group"sv));
        auto group2 = string_or_empty(asset.get_string("group2"sv));
        bool const has_language = asset.get_string("lang"sv).has_value();
        auto category = ublock_category(asset_id, group, group2, has_language);
        if (category == ContentBlockingCategory::Other)
            TRY(catalog.add_diagnostic(ContentBlockingCatalogDiagnosticKind::UnknownCategory, asset_id, "uBO filter category is not mapped; retained as Other"sv));

        auto off = asset.get_bool("off"sv);
        bool const preferred = asset.get_bool("preferred"sv).value_or(false);
        bool const recommended = !off.value_or(false) && ((group == "default"sv) || preferred);
        ContentBlockingCatalogProvenance provenance {
            .source_id = asset_id,
            .display_name = *title,
            .ecosystem = ContentBlockingEcosystem::UBlockOrigin,
            .category = category,
            .urls = move(urls),
            .license = {},
            .upstream_default_enabled = group == "default"sv ? Optional<bool>(!off.value_or(false)) : Optional<bool> {},
            .upstream_disabled = off,
            .preferred_by_upstream = preferred,
        };
        auto upstream_alias = reviewed_upstream_alias(asset_id, provenance.urls);
        auto entry = make_entry(*title, category, recommended, move(provenance));
        if (entry.is_error()) {
            TRY(catalog.add_diagnostic(ContentBlockingCatalogDiagnosticKind::MalformedCatalog, asset_id, "Failed to form uBO catalog entry"sv));
            return {};
        }
        auto catalog_entry = entry.release_value();
        if (upstream_alias.has_value()) {
            add_url_if_missing(catalog_entry, *upstream_alias);
            normalize_entry(catalog_entry);
        }
        TRY(catalog.add_entry(move(catalog_entry)));
        return {};
    }));

    Vector<ContentBlockingCatalogEntry> root_entries;
    TRY(root_entries.try_ensure_capacity(catalog.m_entries.size()));
    for (size_t index = 0; index < catalog.m_entries.size(); ++index) {
        if (root_index(catalog.m_parent_indices, index) == index)
            TRY(root_entries.try_append(move(catalog.m_entries[index])));
    }
    catalog.m_entries = move(root_entries);
    catalog.m_url_to_entry_index.clear();
    catalog.m_parent_indices.clear();
    quick_sort(catalog.m_entries, [](auto const& left, auto const& right) { return left.stable_id < right.stable_id; });
    return catalog;
}

ErrorOr<ContentBlockingCatalogEntry> ContentBlockingCatalog::make_custom_url_entry(StringView title, StringView url_text)
{
    if (title.is_empty() || title.bytes().size() > MAX_TITLE_BYTES || has_forbidden_control_characters(title))
        return invalid_catalog_input();
    auto url = parse_network_url(url_text);
    if (!url.has_value())
        return invalid_catalog_input();

    ContentBlockingCatalogProvenance provenance {
        .source_id = TRY(String::formatted("custom:{}", canonical_url(*url))),
        .display_name = TRY(String::from_utf8(title)),
        .ecosystem = ContentBlockingEcosystem::Custom,
        .category = ContentBlockingCategory::Other,
        .urls = { *url },
        .license = {},
        .upstream_default_enabled = {},
        .upstream_disabled = {},
        .preferred_by_upstream = false,
    };
    return make_entry(TRY(String::from_utf8(title)), ContentBlockingCategory::Other, false, move(provenance));
}

ErrorOr<ContentBlockingLocalListMetadata> ContentBlockingCatalog::make_local_file_metadata(StringView path, StringView display_name)
{
    if (path.is_empty() || path.bytes().size() > MAX_LOCAL_PATH_BYTES || has_forbidden_control_characters(path)
        || display_name.bytes().size() > MAX_TITLE_BYTES || has_forbidden_control_characters(display_name))
        return invalid_catalog_input();

    String name;
    if (display_name.is_empty()) {
        auto last_slash = path.find_last('/');
        auto last_backslash = path.find_last('\\');
        size_t basename_start = 0;
        if (last_slash.has_value())
            basename_start = *last_slash + 1;
        if (last_backslash.has_value())
            basename_start = max(basename_start, *last_backslash + 1);
        name = TRY(String::from_utf8(path.substring_view(basename_start)));
        if (name.is_empty())
            name = TRY(String::from_utf8(path));
    } else {
        name = TRY(String::from_utf8(display_name));
    }
    return ContentBlockingLocalListMetadata { TRY(String::from_utf8(path)), move(name) };
}

}
