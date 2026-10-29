/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/StringBuilder.h>
#include <LibTest/TestCase.h>
#include <LibURL/Parser.h>
#include <LibWebCommon/Customization/URLMatcher.h>

using namespace Web::Customization;

static URL::URL parse_url(StringView value)
{
    return URL::Parser::basic_parse(value).release_value();
}

static URLMatcher make_matcher(URLMatcherPatterns patterns = {})
{
    auto matcher = URLMatcher::create(move(patterns));
    VERIFY(!matcher.is_error());
    return matcher.release_value();
}

static bool matches(URLMatcher const& matcher, StringView value, URLMatcherFrameContext context = {})
{
    auto result = matcher.matches(parse_url(value), move(context));
    VERIFY(!result.is_error());
    return result.release_value();
}

TEST_CASE(structural_patterns_match_scheme_host_port_path_and_query)
{
    auto matcher = make_matcher({ .matches = { "*://*.example.com:*/path?x=*"_string } });
    EXPECT(matches(matcher, "https://example.com:8443/path?x=1#fragment"sv));
    EXPECT(matches(matcher, "http://sub.example.com/path?x=two"sv));
    EXPECT(!matches(matcher, "http://evil-example.com/path?x=two"sv));
    EXPECT(!matches(matcher, "ftp://sub.example.com/path?x=two"sv));
    EXPECT(!matches(matcher, "https://sub.example.com/path?y=two"sv));
}

TEST_CASE(explicit_ports_are_exact_and_missing_ports_match_any_port)
{
    auto exact_port = make_matcher({ .matches = { "https://port.example:443/*"_string } });
    EXPECT(matches(exact_port, "https://port.example/path"sv));
    EXPECT(!matches(exact_port, "https://port.example:444/path"sv));

    auto any_port = make_matcher({ .matches = { "https://port.example/*"_string } });
    EXPECT(matches(any_port, "https://port.example:444/path"sv));
    auto star_port = make_matcher({ .matches = { "https://port.example:*/path"_string } });
    EXPECT(matches(star_port, "https://port.example:9443/path"sv));
}

TEST_CASE(wildcard_hosts_use_dot_boundaries_and_include_the_bare_domain)
{
    auto matcher = make_matcher({ .matches = { "https://*.co.uk/*"_string } });
    EXPECT(matches(matcher, "https://co.uk/path"sv));
    EXPECT(matches(matcher, "https://shop.example.co.uk/path"sv));
    EXPECT(matches(matcher, "https://store.co.uk/path"sv));
    EXPECT(!matches(matcher, "https://notco.uk/path"sv));
}

TEST_CASE(canonical_hosts_cover_idn_and_ip_literals)
{
    auto idn = make_matcher({ .matches = { "https://bücher.example/*"_string } });
    EXPECT(matches(idn, "https://xn--bcher-kva.example/path"sv));

    auto ipv4 = make_matcher({ .matches = { "http://127.0.0.1/*"_string } });
    EXPECT(matches(ipv4, "http://127.0.0.1:8080/path"sv));

    auto ipv6 = make_matcher({ .matches = { "http://[::1]/*"_string } });
    EXPECT(matches(ipv6, "http://[::1]:8080/path"sv));
}

TEST_CASE(path_query_is_matched_but_fragment_is_not)
{
    auto matcher = make_matcher({ .matches = { "https://fragment.example/path?mode=*"_string } });
    EXPECT(matches(matcher, "https://fragment.example/path?mode=one#other"sv));
    EXPECT(!matches(matcher, "https://fragment.example/path#?mode=one"sv));
}

TEST_CASE(all_urls_and_default_supported_scheme_policy_exclude_internal_schemes)
{
    auto all_urls = make_matcher({ .matches = { "<all_urls>"_string } });
    EXPECT(matches(all_urls, "http://example.test/"sv));
    EXPECT(matches(all_urls, "https://example.test/"sv));
    EXPECT(matches(all_urls, "file:///tmp/file.txt"sv));
    EXPECT(matches(all_urls, "ftp://example.test/file"sv));
    EXPECT(!matches(all_urls, "about:blank"sv));
    EXPECT(!matches(all_urls, "data:text/plain,hello"sv));
    EXPECT(!matches(all_urls, "javascript:alert(1)"sv));
    EXPECT(!matches(all_urls, "resource://ladybird/page"sv));

    auto defaults = make_matcher();
    EXPECT(matches(defaults, "https://example.test/"sv));
    EXPECT(!matches(defaults, "about:blank"sv));
}

TEST_CASE(include_globs_are_case_insensitive_and_excludes_veto)
{
    auto matcher = make_matcher({
        .includes = { "HTTPS://Example.TEST/*"_string },
        .excludes = { "*private*"_string },
        .exclude_matches = { "https://example.test/admin/*"_string },
    });
    EXPECT(matches(matcher, "https://example.test/public"sv));
    EXPECT(!matches(matcher, "https://example.test/private"sv));
    EXPECT(!matches(matcher, "https://example.test/admin/home"sv));
    EXPECT(!matches(matcher, "https://other.test/public"sv));
}

TEST_CASE(glob_star_and_url_trailing_slashes_are_handled_as_globs)
{
    auto star_matcher = make_matcher({ .includes = { "*"_string } });
    EXPECT(matches(star_matcher, "https://star.example/path"sv));

    auto trailing_slash = make_matcher({ .includes = { "https://example.com/"_string } });
    EXPECT(matches(trailing_slash, "https://example.com/"sv));
    EXPECT(!matches(trailing_slash, "https://example.com/path"sv));
}

TEST_CASE(ecmascript_include_and_exclude_regexes_compile_and_execute)
{
    auto matcher = make_matcher({
        .includes = { "/regex\\.example\\/PUBLIC/"_string },
        .excludes = { "/secret/"_string },
    });
    EXPECT(matches(matcher, "https://regex.example/public/page"sv));
    EXPECT(!matches(matcher, "https://regex.example/public/secret"sv));

    auto invalid_regex = URLMatcher::create({ .includes = { "/(/"_string } });
    EXPECT(invalid_regex.is_error());
    EXPECT(URLMatcher::create({ .includes = { "/"_string } }).is_error());
}

TEST_CASE(regex_execution_limit_is_a_match_failure_even_for_exclusions)
{
    // This ambiguous alternation has many valid partitions of a run of 'a's. The required
    // literal is present, so the engine cannot reject the input with its literal prefilter.
    auto matcher = make_matcher({ .excludes = { "/^https:\\/\\/limit\\.example\\/(a|aa)+$/"_string } });
    StringBuilder url_text;
    url_text.append("https://limit.example/"sv);
    auto repeated_characters = ByteString::repeated('a', 128);
    url_text.append(repeated_characters);
    url_text.append('!');
    auto url = URL::Parser::basic_parse(url_text.string_view());
    VERIFY(url.has_value());
    EXPECT(matcher.matches(*url).is_error());
}

TEST_CASE(invalid_structural_patterns_fail_configuration)
{
    EXPECT(URLMatcher::create({ .matches = { "chrome://example/*"_string } }).is_error());
    EXPECT(URLMatcher::create({ .matches = { "https://example.com:abc/*"_string } }).is_error());
    EXPECT(URLMatcher::create({ .matches = { "https://user:pass@example.com/*"_string } }).is_error());
    EXPECT(URLMatcher::create({ .matches = { "https://example.com/*#fragment"_string } }).is_error());
    EXPECT(URLMatcher::create({ .matches = { "https://*.tld/*"_string } }).is_error());
    EXPECT(URLMatcher::create({ .includes = { "https://example.tld/*"_string } }).is_error());
    EXPECT(URLMatcher::create({ .matches = { "urn://example/*"_string } }).is_error());
    EXPECT(URLMatcher::create({ .matches = { "https://foo.*.example/*"_string } }).is_error());
    EXPECT(URLMatcher::create({ .matches = { "https://exa\\mple.com/*"_string } }).is_error());
    EXPECT(URLMatcher::create({ .matches = { "https://exa mple.com/*"_string } }).is_error());
    EXPECT(URLMatcher::create({ .matches = { "https://*.127.0.0.1/*"_string } }).is_error());
    EXPECT(URLMatcher::create({ .matches = { "https://example.com:0443/*"_string } }).is_error());
    EXPECT(URLMatcher::create({ .matches = { "https://example.com:+443/*"_string } }).is_error());
    EXPECT(URLMatcher::create({ .matches = { "file://example.com:*/path"_string } }).is_error());
}

TEST_CASE(glob_comparison_budget_exhaustion_fails_closed)
{
    StringBuilder pattern_builder;
    pattern_builder.append("https://budget.example/*"sv);
    pattern_builder.append(ByteString::repeated('a', 512));
    pattern_builder.append('z');
    auto pattern = MUST(pattern_builder.to_string());
    auto matcher = URLMatcher::create({ .includes = { move(pattern) } }).release_value();

    StringBuilder url_builder;
    url_builder.append("https://budget.example/"sv);
    auto long_path = ByteString::repeated('a', 10000);
    url_builder.append(long_path);
    auto url = URL::Parser::basic_parse(url_builder.string_view());
    VERIFY(url.has_value());
    EXPECT(matcher.matches(*url).is_error());
}

TEST_CASE(noframes_and_explicit_about_initiator_policy)
{
    auto matcher = make_matcher({ .matches = { "https://parent.example/*"_string } });
    auto about_blank = parse_url("about:blank"sv);
    auto about_srcdoc = parse_url("about:srcdoc"sv);
    EXPECT(!matcher.matches(about_blank).release_value());
    EXPECT(!matcher.matches(about_blank, { .allow_inherited_about_match = true }).release_value());
    EXPECT(matcher.matches(about_blank, {
                                            .allow_inherited_about_match = true,
                                            .trusted_initiator_url = parse_url("https://parent.example/page"sv),
                                        })
            .release_value());
    EXPECT(matcher.matches(about_srcdoc, {
                                             .allow_inherited_about_match = true,
                                             .trusted_initiator_url = parse_url("https://parent.example/page"sv),
                                         })
            .release_value());

    auto noframes = make_matcher({ .matches = { "https://parent.example/*"_string }, .noframes = true });
    EXPECT(!matches(noframes, "https://parent.example/page"sv, { .is_subframe = true }));
    EXPECT(!noframes.matches(about_blank, {
                                              .is_subframe = true,
                                              .allow_inherited_about_match = true,
                                              .trusted_initiator_url = parse_url("https://parent.example/page"sv),
                                          })
            .release_value());
}

TEST_CASE(pattern_and_url_size_limits_are_enforced)
{
    Vector<String> too_many_patterns;
    for (size_t i = 0; i < 4097; ++i)
        too_many_patterns.append("https://example.test/*"_string);
    EXPECT(URLMatcher::create({ .matches = move(too_many_patterns) }).is_error());

    auto overlong_pattern = MUST(String::repeated('x', 8193));
    EXPECT(URLMatcher::create({ .matches = { move(overlong_pattern) } }).is_error());

    auto large_pattern = MUST(String::repeated('x', 8192));
    Vector<String> over_total_limit;
    for (size_t i = 0; i < 129; ++i)
        over_total_limit.append(large_pattern);
    EXPECT(URLMatcher::create({ .includes = move(over_total_limit) }).is_error());

    auto matcher = make_matcher();
    StringBuilder url_text;
    url_text.append("https://example.test/"sv);
    auto large_path = ByteString::repeated('x', 1024 * 1024);
    url_text.append(large_path);
    auto parsed = URL::Parser::basic_parse(url_text.string_view());
    VERIFY(parsed.has_value());
    EXPECT(matcher.matches(*parsed).is_error());
}
