/*
 * Copyright (c) 2023-2025, Tim Flynn <trflynn89@ladybird.org>
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/CharacterTypes.h>
#include <AK/Utf8View.h>
#include <AK/Random.h>
#include <AK/AllOf.h>
#include <AK/Base64.h>
#include <LibWebCommon/HTML/POSTResource.h>
#include <AK/StringBuilder.h>
#include <LibWebCommon/HTML/NavigationSourceSnapshot.h>
#include <LibWebCommon/HTML/PreparedNavigationDescriptor.h>
#include <LibWebCommon/ContentSecurityPolicy/Directives/NavigationType.h>
#include <LibWebCommon/ReferrerPolicy/ReferrerPolicy.h>
#include <LibURL/Parser.h>
#include <LibURL/URL.h>
#include <LibWebView/SearchEngine.h>

namespace WebView {

static constexpr size_t MAX_FORM_BODY_BYTES = 4 * 1024 * 1024;

static auto const& s_builtin_search_engines = *new auto([] {
    auto engines = to_array<SearchEngine>({
        { .name = "Bing"_string, .query_url = "https://www.bing.com/search?q=%s"_string, .suggestions = SearchSuggestions { "https://www.bing.com/osjson.aspx?query=%s"_string }, .id = "builtin:bing"_string, .nickname = "bing"_string },
        { .name = "Brave"_string, .query_url = "https://search.brave.com/search?q=%s"_string, .suggestions = SearchSuggestions { "https://search.brave.com/api/suggest?q=%s"_string }, .id = "builtin:brave"_string, .nickname = "brave"_string },
        { .name = "DuckDuckGo"_string, .query_url = "https://duckduckgo.com/?q=%s"_string, .suggestions = SearchSuggestions { "https://duckduckgo.com/ac/?q=%s"_string, SearchSuggestionsFormat::DuckDuckGo }, .id = "builtin:duckduckgo"_string, .nickname = "ddg"_string },
        { .name = "Ecosia"_string, .query_url = "https://ecosia.org/search?q=%s"_string, .suggestions = SearchSuggestions { "https://ac.ecosia.org/autocomplete?q=%s&type=list"_string }, .id = "builtin:ecosia"_string, .nickname = "ecosia"_string },
        { .name = "Google"_string, .query_url = "https://www.google.com/search?q=%s"_string, .suggestions = SearchSuggestions { "https://www.google.com/complete/search?client=chrome&q=%s"_string }, .id = "builtin:google"_string, .nickname = "google"_string },
        { .name = "Kagi"_string, .query_url = "https://kagi.com/search?q=%s"_string, .suggestions = SearchSuggestions { "https://kagisuggest.com/api/autosuggest?q=%s"_string }, .id = "builtin:kagi"_string, .nickname = "kagi"_string },
        { .name = "Mojeek"_string, .query_url = "https://www.mojeek.com/search?q=%s"_string, .id = "builtin:mojeek"_string, .nickname = "mojeek"_string },
        { .name = "Qwant"_string, .query_url = "https://www.qwant.com/?q=%s&t=web"_string, .suggestions = SearchSuggestions { "https://api.qwant.com/api/suggest/?client=opensearch&q=%s"_string }, .id = "builtin:qwant"_string, .nickname = "qwant"_string },
        { .name = "Startpage"_string, .query_url = "https://startpage.com/search?q=%s"_string, .suggestions = SearchSuggestions { "https://www.startpage.com/osuggestions?q=%s"_string }, .id = "builtin:startpage"_string, .nickname = "startpage"_string },
        { .name = "Yahoo"_string, .query_url = "https://search.yahoo.com/search?p=%s"_string, .suggestions = SearchSuggestions { "https://search.yahoo.com/sugg/gossip/gossip-us-ura/?output=sd1&command=%s"_string, SearchSuggestionsFormat::Yahoo }, .id = "builtin:yahoo"_string, .nickname = "yahoo"_string },
        { .name = "Yandex"_string, .query_url = "https://yandex.com/search/?text=%s"_string, .suggestions = SearchSuggestions { "https://suggest.yandex.com/suggest-ff.cgi?part=%s&uil=en&v=3"_string }, .id = "builtin:yandex"_string, .nickname = "yandex"_string },
        { .name = "YouTube"_string, .query_url = "https://www.youtube.com/results?search_query=%s"_string, .id = "builtin:youtube"_string, .nickname = "yt"_string },
        { .name = "ChatGPT"_string, .query_url = "https://chatgpt.com/?q=%s&hints=search"_string, .id = "builtin:chatgpt"_string, .nickname = "gpt"_string },
        { .name = "Gemini"_string, .query_url = "https://gemini.google.com/app?q=%s"_string, .id = "builtin:gemini"_string, .nickname = "gemini"_string },
        { .name = "Steam Store"_string, .query_url = "https://store.steampowered.com/search/?term=%s"_string, .id = "builtin:steam"_string, .nickname = "steam"_string },
        { .name = "Wikipedia"_string, .query_url = "https://en.wikipedia.org/w/index.php?search=%s"_string, .id = "builtin:wikipedia"_string, .nickname = "wiki"_string },
    });
    for (size_t i = 0; i < engines.size(); ++i)
        engines[i].order = static_cast<u32>(i);
    return engines;
}());

bool is_valid_search_engine_nickname(StringView nickname)
{
    return !nickname.is_empty() && nickname.length() <= 32
        && all_of(nickname.bytes(), [](u8 byte) { return is_ascii_alphanumeric(byte) || byte == '.' || byte == '_' || byte == '-'; });
}

ReadonlySpan<SearchEngine> builtin_search_engines()
{
    return s_builtin_search_engines;
}

Optional<SearchEngine> find_builtin_search_engine_by_id(StringView id)
{
    for (auto const& engine : builtin_search_engines()) {
        if (engine.id == id)
            return engine;
    }
    return {};
}

String SearchEngine::format_search_query_for_display(StringView query) const
{
    static constexpr auto MAX_SEARCH_STRING_LENGTH = 32;

    Utf8View query_view { query };
    auto is_truncated = query_view.length() > MAX_SEARCH_STRING_LENGTH;
    if (is_truncated)
        query_view = query_view.unicode_substring_view(0, MAX_SEARCH_STRING_LENGTH);

    return MUST(String::formatted("Search {} for “{}{}”", name, query_view.as_string(), is_truncated ? "…"sv : ""sv));
}

String SearchEngine::format_search_query_for_navigation(StringView query) const
{
    auto encoded = URL::percent_encode(query, URL::PercentEncodeSet::Component);
    auto raw = MUST(String::from_utf8(query));
    auto result = MUST(query_url.replace("%s"sv, encoded, ReplaceMode::All));
    return MUST(result.replace("%S"sv, raw, ReplaceMode::All));
}

static String expand_template(StringView value, StringView query, Optional<StringView> image_url = {}, Optional<StringView> image_data_base64 = {})
{
    auto expanded = MUST(String::from_utf8(value));
    expanded = MUST(expanded.replace("{{searchTerms}}"sv, query, ReplaceMode::All));
    if (image_url.has_value())
        expanded = MUST(expanded.replace("{{imageUrl}}"sv, *image_url, ReplaceMode::All));
    if (image_data_base64.has_value())
        expanded = MUST(expanded.replace("{{imageDataBase64}}"sv, *image_data_base64, ReplaceMode::All));
    return expanded;
}

static ErrorOr<Web::HTML::PreparedNavigationDescriptor> make_search_navigation(URL::URL url, Web::HTML::DocumentResource resource, bool is_post)
{
    auto navigation_id = Utf16String::from_utf8(generate_random_uuid());
    return Web::HTML::PreparedNavigationDescriptor {
        .url = move(url),
        .document_resource = move(resource),
        .history_handling = Web::Bindings::NavigationHistoryBehavior::Auto,
        .navigation_api_state = {},
        .referrer_policy = Web::ReferrerPolicy::ReferrerPolicy::EmptyString,
        .user_involvement = Web::HTML::UserNavigationInvolvement::BrowserUI,
        .navigation_id = move(navigation_id),
        .initial_insertion = Web::HTML::InitialInsertion::No,
        .csp_navigation_type = is_post ? Web::ContentSecurityPolicy::Directives::NavigationType::FormSubmission : Web::ContentSecurityPolicy::Directives::NavigationType::Other,
        .source_snapshot_params = Web::HTML::create_navigation_source_snapshot_without_a_source_document(),
        .initiator_origin_snapshot = URL::Origin::create_opaque(),
        .initiator_base_url_snapshot = URL::about_blank(),
    };
}

static ErrorOr<ByteBuffer> encode_form_parameters(ReadonlySpan<SearchParameter> parameters, StringView query, Optional<StringView> image_url, Optional<StringView> image_data_base64)
{
    static constexpr size_t MAX_QUERY_BYTES = 64 * 1024;
    if (query.bytes().size() > MAX_QUERY_BYTES)
        return Error::from_string_literal("Search text exceeds the request size limit");
    StringBuilder body;
    for (size_t i = 0; i < parameters.size(); ++i) {
        auto const& parameter = parameters[i];
        if (parameter.name.is_empty())
            return Error::from_string_literal("Search form field names must not be empty");
        if (i)
            body.append('&');
        body.append(URL::percent_encode(parameter.name, URL::PercentEncodeSet::ApplicationXWWWFormUrlencoded, URL::SpaceAsPlus::Yes));
        body.append('=');
        auto expanded = expand_template(parameter.value_template, query, image_url, image_data_base64);
        body.append(URL::percent_encode(expanded, URL::PercentEncodeSet::ApplicationXWWWFormUrlencoded, URL::SpaceAsPlus::Yes));
        if (body.length() > MAX_FORM_BODY_BYTES)
            return Error::from_string_literal("Search form fields exceed the request size limit");
    }
    return ByteBuffer::copy(body.string_view().bytes());
}

ErrorOr<Web::HTML::PreparedNavigationDescriptor> prepare_search_navigation(SearchEngine const& engine, StringView query)
{
    auto action = URL::Parser::basic_parse(engine.query_url);
    if (!action.has_value() || !action->scheme().is_one_of("http"sv, "https"sv) || !action->username().is_empty() || !action->password().is_empty())
        return Error::from_string_literal("Search URL must be credential-free HTTP or HTTPS");
    if (engine.query_method == SearchRequestMethod::Get) {
        auto target = URL::Parser::basic_parse(engine.format_search_query_for_navigation(query));
        if (!target.has_value())
            return Error::from_string_literal("Search URL template is invalid");
        if (!target->scheme().is_one_of("http"sv, "https"sv) || !target->username().is_empty() || !target->password().is_empty())
            return Error::from_string_literal("Expanded search URL must use credential-free HTTP or HTTPS");
        return make_search_navigation(target.release_value(), {}, false);
    }

    auto body = TRY(encode_form_parameters(engine.query_parameters, query, {}, {}));
    if (body.size() > 4 * 1024 * 1024)
        return Error::from_string_literal("The search form request is too large");
    return make_search_navigation(action.release_value(), Web::HTML::POSTResource { .request_body = body, .request_content_type = Web::HTML::POSTResource::RequestContentType::ApplicationXWWWFormUrlencoded }, true);
}

ErrorOr<Web::HTML::PreparedNavigationDescriptor> prepare_image_search_navigation(SearchEngine const& engine, URL::URL const& image_url, Optional<ByteBuffer> const& png_image)
{
    if (!engine.image_search.has_value())
        return Error::from_string_literal("No image search template is configured");
    if (!image_url.scheme().is_one_of("http"sv, "https"sv) || !image_url.username().is_empty() || !image_url.password().is_empty())
        return Error::from_string_literal("Image search only accepts credential-free HTTP(S) image URLs");
    auto image_url_text = image_url.serialize();
    if (image_url_text.bytes().size() > 4096)
        return Error::from_string_literal("The image URL is too long for this search");
    auto const& image_search = *engine.image_search;
    auto action = URL::Parser::basic_parse(image_search.action_url);
    if (!action.has_value() || !action->scheme().is_one_of("http"sv, "https"sv) || !action->username().is_empty() || !action->password().is_empty())
        return Error::from_string_literal("Image search action must use credential-free HTTP or HTTPS");

    Optional<String> encoded_image;
    static constexpr size_t MAX_PNG_IMAGE_BYTES = 2 * 1024 * 1024;
    if (png_image.has_value()) {
        if (png_image->size() > MAX_PNG_IMAGE_BYTES)
            return Error::from_string_literal("The selected image is too large for the configured image search");
        encoded_image = TRY(encode_base64(png_image->bytes()));
    }
    auto requires_image_data = image_search.action_url.contains("{{imageDataBase64}}"sv)
        || any_of(image_search.parameters, [](auto const& parameter) { return parameter.value_template.contains("{{imageDataBase64}}"sv); });
    if (requires_image_data && !encoded_image.has_value())
        return Error::from_string_literal("This image search engine requires image data, which is unavailable");
    if (image_search.method == SearchRequestMethod::Get) {
        // GET templates treat {{imageUrl}} as one query-component value. POST templates pass the original URL
        // to encode_form_parameters(), which applies application/x-www-form-urlencoded escaping exactly once.
        auto encoded_image_url = URL::percent_encode(image_url_text, URL::PercentEncodeSet::Component);
        auto expanded = expand_template(image_search.action_url, {}, encoded_image_url, encoded_image.has_value() ? Optional<StringView> { *encoded_image } : Optional<StringView> {});
        auto target = URL::Parser::basic_parse(expanded);
        if (!target.has_value())
            return Error::from_string_literal("Image search URL template is invalid");
        if (!target->scheme().is_one_of("http"sv, "https"sv) || !target->username().is_empty() || !target->password().is_empty())
            return Error::from_string_literal("Expanded image search URL must use credential-free HTTP or HTTPS");
        return make_search_navigation(target.release_value(), {}, false);
    }
    auto body = TRY(encode_form_parameters(image_search.parameters, {}, image_url_text, encoded_image.has_value() ? Optional<StringView> { *encoded_image } : Optional<StringView> {}));
    if (body.size() > MAX_FORM_BODY_BYTES)
        return Error::from_string_literal("The selected image search request is too large");
    return make_search_navigation(action.release_value(), Web::HTML::POSTResource { .request_body = body, .request_content_type = Web::HTML::POSTResource::RequestContentType::ApplicationXWWWFormUrlencoded }, true);
}

Optional<URL::URL> SearchEngine::suggestions_url_for_query(StringView query) const
{
    // The flat upstream field and the fork's format-aware model both feed this; the catalog and Settings fill the
    // latter, while tests and simple callers fill the former.
    auto url_template = suggestions_url.has_value() ? suggestions_url : (suggestions.has_value() ? Optional<String> { suggestions->query_url } : Optional<String> {});
    if (!url_template.has_value())
        return {};
    return URL::Parser::basic_parse(MUST(url_template->replace("%s"sv, URL::percent_encode(query, URL::PercentEncodeSet::Component), ReplaceMode::All)));
}

}
