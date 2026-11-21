/*
 * Copyright (c) 2026-present, the Gribble developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/AllOf.h>
#include <AK/Assertions.h>
#include <AK/CharacterTypes.h>
#include <AK/StdLibExtras.h>
#include <LibURL/Parser.h>
#include <LibWebView/BrowsingSession.h>
#include <QDir>
#include <QSettings>
#include <UI/Qt/Tidal/TidalRoute.h>
#include <memory>

namespace Ladybird::TidalRoute {

static std::unique_ptr<QSettings> s_settings;
static bool s_fixture_mode { false };
static bool s_enabled { false };

void initialize(StringView profile_data_directory)
{
    auto directory = QString::fromUtf8(profile_data_directory.characters_without_null_termination(), profile_data_directory.length());
    s_settings = std::make_unique<QSettings>(QDir(directory).filePath(QStringLiteral("Tidal.ini")), QSettings::IniFormat);
    s_fixture_mode = qEnvironmentVariable("GRIBBLE_TIDAL_FIXTURE") == QStringLiteral("1");
    s_enabled = s_fixture_mode || s_settings->value(QStringLiteral("enabled"), false).toBool();
}

QSettings& settings()
{
    VERIFY(s_settings);
    return *s_settings;
}

bool fixture_mode()
{
    return s_fixture_mode;
}

bool enabled()
{
    return s_enabled;
}

bool set_enabled(bool enabled)
{
    if (!s_fixture_mode) {
        settings().setValue(QStringLiteral("enabled"), enabled);
        settings().sync();
        if (settings().status() != QSettings::NoError)
            return false;
    }
    s_enabled = enabled;
    return true;
}

static bool valid_id(StringView kind, StringView id)
{
    if (id.is_empty() || id.length() > 128)
        return false;
    if (kind.is_one_of("track"sv, "album"sv, "artist"sv))
        return id.length() <= 20 && all_of(id, is_ascii_digit);
    if (kind.is_one_of("playlist"sv, "mix"sv))
        return all_of(id, [](char ch) { return is_ascii_alphanumeric(ch) || ch == '-' || ch == '_'; });
    return false;
}

Optional<Destination> from_item(StringView kind, StringView id)
{
    if (kind == "home"sv && id.is_empty())
        return Destination { "home"_string, {}, URL::Parser::basic_parse("https://tidal.com/"sv).release_value() };
    if (!valid_id(kind, id))
        return {};

    auto canonical_url = MUST(String::formatted("https://listen.tidal.com/{}/{}", kind, id));
    auto original_url = URL::Parser::basic_parse(canonical_url);
    if (!original_url.has_value())
        return {};
    return Destination { MUST(String::from_utf8(kind)), MUST(String::from_utf8(id)), original_url.release_value() };
}

static Optional<Destination> destination_from_path(StringView path)
{
    if (path.is_empty())
        return from_item("home"sv, {});
    auto parts = path.split_view('/', SplitBehavior::KeepEmpty);
    if (parts.size() == 2)
        return from_item(parts[0], parts[1]);
    return {};
}

Optional<Destination> from_page_url(URL::URL const& url)
{
    if (url.scheme() != "about"sv || url.serialize_path() != "tidal"sv || url.query().has_value())
        return {};
    return destination_from_path(url.fragment().value_or(""sv));
}

static Optional<Destination> match(URL::URL const& url)
{
    auto const scheme = url.scheme();
    if (!scheme.is_one_of("https"sv, "tidal"sv) || !url.host().has_value() || url.includes_credentials() || url.port().has_value())
        return {};

    auto host = url.serialized_host();
    auto path = url.serialize_path();
    if (scheme == "tidal"sv) {
        if (!path.starts_with('/'))
            return {};
        path = path.substring_view(1);
        if (path.contains('/'))
            return {};
        return from_item(host, path);
    }

    if (!host.is_one_of("tidal.com"sv, "www.tidal.com"sv, "listen.tidal.com"sv))
        return {};
    if (!path.starts_with('/'))
        return {};
    path = path.substring_view(1);
    for (auto prefix : { "browse/"sv, "share/"sv }) {
        if (path.starts_with(prefix)) {
            path = path.substring_view(prefix.length());
            if (path.is_empty())
                return {};
            break;
        }
    }
    return destination_from_path(path);
}

Optional<URL::URL> redirect(URL::URL const& url, WebView::IsPrivate is_private)
{
    if (!enabled() || is_private == WebView::IsPrivate::Yes)
        return {};
    auto target = match(url);
    if (!target.has_value())
        return {};
    auto internal_url = URL::Parser::basic_parse("about:tidal"sv).release_value();
    if (target->kind != "home"sv) {
        auto route = MUST(String::formatted("{}/{}", target->kind, target->id));
        internal_url.set_fragment(route);
    }
    return internal_url;
}

}
