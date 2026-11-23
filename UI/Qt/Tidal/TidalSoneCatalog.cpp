/*
 * Copyright (c) 2026, the Gribble developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include "TidalSoneCatalog.h"
#include <QDateTime>
#include <QJsonArray>
#include <QLocale>
#include <QRegularExpression>
#include <QSet>
#include <QUrl>
#include <cmath>

namespace Ladybird::TidalSoneCatalog {

using namespace Qt::StringLiterals;

static constexpr int page_size = 30;
static constexpr int max_offset = 3000;

static bool safe_key(QString const& value)
{
    static QRegularExpression const pattern(u"^[A-Za-z0-9_-]{1,128}\\z"_s);
    return pattern.match(value).hasMatch();
}

static bool numeric_id(QString const& value)
{
    static QRegularExpression const pattern(u"^[1-9][0-9]{0,18}\\z"_s);
    return pattern.match(value).hasMatch();
}

static bool valid_id(QString const& value, QString const& kind)
{
    if (kind == u"track" || kind == u"album" || kind == u"artist")
        return numeric_id(value);
    return (kind == u"playlist" || kind == u"mix") && safe_key(value);
}

static QString provider_id(QJsonValue const& value)
{
    if (value.isString())
        return value.toString();
    auto number = value.toDouble();
    if (number <= 0 || number > 9007199254740991.0 || std::floor(number) != number)
        return {};
    return QString::number(static_cast<quint64>(number));
}

static std::optional<int> offset_of(QString const& cursor)
{
    if (cursor.isEmpty())
        return 0;
    if (!cursor.startsWith(u"offset:"_s))
        return {};
    auto const digits = cursor.sliced(7);
    if (!numeric_id(digits))
        return {};
    bool ok = false;
    auto offset = digits.toInt(&ok);
    if (!ok || offset > max_offset)
        return {};
    return offset;
}

static bool safe_cursor(QString const& value)
{
    if (value.size() > 512)
        return false;
    for (auto character : value) {
        if (character.isSpace() || character.category() == QChar::Other_Control)
            return false;
    }
    return true;
}

static QString resource_type(QString const& kind)
{
    if (kind == u"track" || kind == u"album" || kind == u"artist" || kind == u"playlist")
        return kind + u's';
    return {};
}

static void add_page(QUrlQuery& query, int offset, int limit = page_size)
{
    query.addQueryItem(u"limit"_s, QString::number(limit));
    query.addQueryItem(u"offset"_s, QString::number(offset));
}

static void add_browser_context(QUrlQuery& query)
{
    query.addQueryItem(u"deviceType"_s, u"BROWSER"_s);
    static QRegularExpression const valid_locale(u"^[a-z]{2,3}_[A-Z]{2}$"_s);
    auto locale = QLocale::system().name();
    if (valid_locale.match(locale).hasMatch())
        query.addQueryItem(u"locale"_s, locale);
}

std::optional<RequestPlan> plan(QString const& operation, QJsonObject const& args, AccountContext const& account, Stage stage)
{
    static QRegularExpression const market(u"^[A-Z]{2}\\z"_s);
    if (!market.match(account.countryCode).hasMatch())
        return {};
    for (auto const& key : { u"kind"_s, u"id"_s, u"cursor"_s, u"query"_s, u"section"_s, u"flavor"_s, u"page"_s }) {
        auto value = args.value(key);
        if (!value.isUndefined() && !value.isString())
            return {};
    }
    QUrlQuery query;
    query.addQueryItem(u"countryCode"_s, account.countryCode);
    auto kind = args.value(u"kind"_s).toString();
    auto const id = args.value(u"id"_s).toString();
    auto const cursor = args.value(u"cursor"_s).toString();

    if (operation == u"search") {
        auto search = args.value(u"query"_s).toString().trimmed();
        auto types = kind.isEmpty() ? u"ARTISTS,ALBUMS,TRACKS,PLAYLISTS"_s : resource_type(kind).toUpper();
        auto offset = offset_of(cursor);
        if (search.isEmpty() || search.size() > 200 || !offset.has_value() || types.isEmpty() || stage == Stage::Items)
            return {};
        if (stage == Stage::Legacy && *offset > 0)
            return {};
        bool legacy = stage == Stage::Legacy || *offset > 0;
        query.addQueryItem(u"query"_s, search);
        query.addQueryItem(u"types"_s, types);
        query.addQueryItem(u"includeContributors"_s, u"true"_s);
        query.addQueryItem(u"includeUserPlaylists"_s, u"true"_s);
        query.addQueryItem(u"supportsUserData"_s, u"true"_s);
        // All-kind search returns one page per kind plus optional top hits.
        int limit = kind.isEmpty() ? 20 : page_size;
        if (legacy)
            add_page(query, *offset, limit);
        else {
            query.addQueryItem(u"limit"_s, QString::number(limit));
            query.addQueryItem(u"includeDidYouMean"_s, u"true"_s);
            add_browser_context(query);
        }
        return RequestPlan { legacy ? Host::ApiV1 : Host::ApiV2, legacy ? u"/v1/search"_s : u"/v2/search"_s,
            query, Response::Search, kind, {}, *offset, {} };
    }

    if (operation == u"detail" || operation == u"items" || operation == u"artwork") {
        if (!valid_id(id, kind))
            return {};
        auto offset = offset_of(cursor);
        bool items = operation == u"items" || stage == Stage::Items || !cursor.isEmpty();
        if (!offset.has_value() || (items && (operation == u"artwork" || stage == Stage::Legacy)))
            return {};
        if (items) {
            if (kind != u"album" && kind != u"artist")
                return {};
            add_page(query, *offset);
            auto route = kind == u"album" ? u"/v1/albums/"_s + id + u"/tracks"_s : u"/v1/artists/"_s + id + u"/toptracks"_s;
            return RequestPlan { Host::ApiV1, route, query, Response::Items, u"track"_s, {}, *offset, id };
        }
        auto response = operation == u"artwork" ? Response::Artwork : Response::Detail;
        if (kind == u"mix") {
            if (stage == Stage::Legacy && operation == u"detail")
                return RequestPlan { Host::ApiV1, u"/v1/mixes/"_s + id + u"/items"_s, query, Response::Items, u"track"_s, {}, 0, id };
            if (stage == Stage::Legacy)
                return {};
            query.addQueryItem(u"mixId"_s, id);
            add_browser_context(query);
            return RequestPlan { Host::ApiV1, u"/v1/pages/mix"_s, query, response, kind, {}, 0, id };
        }
        if (stage == Stage::Legacy)
            return {};
        return RequestPlan { Host::ApiV1, u"/v1/"_s + resource_type(kind) + u'/' + id, query, response, kind, {}, 0, id };
    }

    if (operation != u"section" || stage == Stage::Items)
        return {};
    auto const section = args.value(u"section"_s).toString();
    if (section == u"feed") {
        if (!numeric_id(account.userId) || !cursor.isEmpty() || stage != Stage::Primary)
            return {};
        query.addQueryItem(u"userId"_s, account.userId);
        add_browser_context(query);
        query.addQueryItem(u"platform"_s, u"WEB"_s);
        return RequestPlan { Host::ApiV2, u"/v2/feed/activities"_s, query, Response::Feed, {}, section, 0, {} };
    }
    if (section == u"explore") {
        if (!cursor.isEmpty() || stage != Stage::Primary)
            return {};
        auto page = args.value(u"page"_s).toString();
        if (!page.isEmpty() && !safe_key(page))
            return {};
        if (page.isEmpty())
            page = u"explore"_s;
        add_browser_context(query);
        return RequestPlan { Host::ApiV1, u"/v1/pages/"_s + page, query, Response::Page, {}, section, 0, {} };
    }
    if (section != u"home")
        return {};
    auto flavor = args.value(u"flavor"_s).toString();
    if (flavor.isEmpty())
        flavor = u"static"_s;
    if (!safe_key(flavor) || !safe_cursor(cursor))
        return {};
    flavor = flavor.toLower();
    add_browser_context(query);
    if (stage == Stage::Legacy) {
        if (flavor != u"static" || !cursor.isEmpty())
            return {};
        return RequestPlan { Host::ApiV1, u"/v1/pages/home"_s, query, Response::Page, {}, section, 0, {} };
    }
    query.addQueryItem(u"platform"_s, u"WEB"_s);
    if (!cursor.isEmpty())
        query.addQueryItem(u"cursor"_s, cursor);
    return RequestPlan { Host::ApiV2, u"/v2/home/feed/"_s + flavor, query, Response::Page, {}, section, 0, {} };
}

static QString text(QJsonValue const& value)
{
    return (value.isObject() ? value.toObject().value(u"text"_s).toString() : value.toString()).trimmed().left(250);
}

static QString cdn_artwork(QString const& input, int edge, bool small_variant = false)
{
    static QRegularExpression const uuid(u"^[0-9a-fA-F]{8}(?:-[0-9a-fA-F]{4}){3}-[0-9a-fA-F]{12}$"_s);
    static QRegularExpression const safe_path(u"^/images/[A-Za-z0-9_./-]+$"_s);
    if (input.size() > 2048)
        return {};
    if (uuid.match(input).hasMatch()) {
        auto path = input;
        path.replace(u'-', u'/');
        auto size = QString::number(edge);
        return u"https://resources.tidal.com/images/"_s + path + u'/' + size + u'x' + size + u".jpg"_s;
    }

    QUrl url(input, QUrl::StrictMode);
    auto const path = url.path(QUrl::FullyEncoded);
    if (!url.isValid() || url.scheme() != u"https" || url.host() != u"resources.tidal.com"
        || url.authority().contains(u'@') || url.hasFragment() || (url.port() != -1 && url.port() != 443)
        || !safe_path.match(path).hasMatch() || url.adjusted(QUrl::NormalizePathSegments).path(QUrl::FullyEncoded) != path)
        return {};
    if (edge <= 320 && !small_variant) {
        static QRegularExpression const dimensions(u"^([1-9][0-9]{0,4})x([1-9][0-9]{0,4})\\.(?:jpe?g|png|webp|avif)$"_s, QRegularExpression::CaseInsensitiveOption);
        auto match = dimensions.match(url.fileName());
        if (!match.hasMatch() || match.captured(1).toInt() > 640 || match.captured(2).toInt() > 640)
            return {};
    }
    return url.toString(QUrl::FullyEncoded);
}

static QString artwork(QJsonObject const& item, QString const& kind, bool full_size)
{
    auto album_edge = full_size ? 1280 : 320;
    if (kind == u"artist") {
        for (auto const& key : { u"picture"_s, u"artworkId"_s }) {
            auto url = cdn_artwork(item.value(key).toString(), full_size ? 750 : 320);
            if (!url.isEmpty())
                return url;
        }
        for (auto const& key : { u"selectedAlbumCoverFallback"_s, u"albumCoverFallback"_s }) {
            auto url = cdn_artwork(item.value(key).toString(), album_edge);
            if (!url.isEmpty())
                return url;
        }
        return {};
    }
    if (kind == u"mix") {
        auto images = item.value(u"images"_s).toObject();
        for (auto const& size : full_size ? QStringList { u"LARGE"_s, u"MEDIUM"_s, u"SMALL"_s }
                                        : QStringList { u"SMALL"_s, u"MEDIUM"_s }) {
            auto url = cdn_artwork(images.value(size).toObject().value(u"url"_s).toString(), album_edge, true);
            if (!url.isEmpty())
                return url;
        }
    }
    for (auto const& key : { u"cover"_s, u"squareImage"_s, u"image"_s }) {
        auto url = cdn_artwork(item.value(key).toString(), album_edge);
        if (!url.isEmpty())
            return url;
    }
    auto url = cdn_artwork(item.value(u"album"_s).toObject().value(u"cover"_s).toString(), album_edge);
    if (!url.isEmpty())
        return url;
    return cdn_artwork(item.value(u"imageUrl"_s).toString(), album_edge);
}

static QString from_type(QString type)
{
    type = type.toLower();
    if (type.endsWith(u's'))
        type.chop(1);
    if (type == u"track" || type == u"album" || type == u"artist" || type == u"playlist" || type == u"mix")
        return type;
    return {};
}

static QJsonObject raw_item(QJsonObject const& wrapper)
{
    for (auto const& key : { u"value"_s, u"data"_s, u"item"_s }) {
        if (wrapper.value(key).isObject())
            return wrapper.value(key).toObject();
    }
    return wrapper;
}

static QJsonObject entity(QJsonObject const& wrapper, QString kind = {})
{
    auto item = raw_item(wrapper);
    if (kind.isEmpty())
        kind = from_type(wrapper.value(u"type"_s).toString());
    if (kind.isEmpty())
        kind = from_type(item.value(u"type"_s).toString());
    if (kind.isEmpty()) {
        if (item.contains(u"mixType"_s) || item.contains(u"mixImages"_s))
            kind = u"mix"_s;
        else if (item.contains(u"uuid"_s))
            kind = u"playlist"_s;
        else if (item.value(u"album"_s).isObject() && item.contains(u"duration"_s))
            kind = u"track"_s;
        else if (item.contains(u"numberOfTracks"_s) || item.contains(u"cover"_s))
            kind = u"album"_s;
        else if (item.contains(u"picture"_s) || item.contains(u"artistTypes"_s))
            kind = u"artist"_s;
    }
    auto id = provider_id(item.value(kind == u"playlist" ? u"uuid"_s : u"id"_s));
    if (id.isEmpty() && (kind == u"playlist" || kind == u"mix"))
        id = provider_id(item.value(kind == u"playlist" ? u"id"_s : u"mixId"_s));
    if (!valid_id(id, kind))
        return {};
    auto title = text(item.value(u"title"_s));
    if (title.isEmpty())
        title = text(item.value(u"name"_s));
    if (title.isEmpty())
        title = text(item.value(u"titleTextInfo"_s));
    if (title.isEmpty())
        return {};
    auto artist = item.value(u"artist"_s).toObject();
    auto artists = item.value(u"artists"_s).toArray();
    if (artist.isEmpty() && !artists.isEmpty())
        artist = artists.first().toObject();
    auto subtitle = text(artist.value(u"name"_s));
    if (subtitle.isEmpty())
        subtitle = text(item.value(u"subTitle"_s));
    if (subtitle.isEmpty())
        subtitle = text(item.value(u"subtitleTextInfo"_s));
    auto image = artwork(item, kind, false);
    QJsonObject result {
        { u"id"_s, id }, { u"kind"_s, kind }, { u"title"_s, title }, { u"subtitle"_s, subtitle },
        { u"artwork"_s, image }, { u"hasArtwork"_s, !image.isEmpty() || !artwork(item, kind, true).isEmpty() },
    };
    auto duration = item.value(u"duration"_s).toInt();
    if (duration > 0 && duration < 86400)
        result.insert(u"durationSeconds"_s, duration);
    int track_count = item.value(u"numberOfTracks"_s).toInt(-1);
    if (track_count >= 0)
        result.insert(u"itemCount"_s, track_count);
    auto album = item.value(u"album"_s).toObject();
    auto album_id = provider_id(album.value(u"id"_s));
    if (numeric_id(album_id)) {
        result.insert(u"albumId"_s, album_id);
        result.insert(u"albumTitle"_s, text(album.value(u"title"_s)));
    }
    auto artist_id = provider_id(artist.value(u"id"_s));
    if (numeric_id(artist_id))
        result.insert(u"trackArtistId"_s, artist_id);
    return result;
}
static void append_items(QJsonArray& results, QSet<QString>& seen, QJsonArray const& items, QString const& kind, qsizetype limit)
{
    auto const scanned = qMin<qsizetype>(items.size(), 512);
    for (qsizetype i = 0; i < scanned && results.size() < limit; ++i) {
        auto const wrapper = items.at(i).toObject();
        auto const raw = raw_item(wrapper);
        auto const label = wrapper.value(u"type"_s).toString().toUpper();
        if (label == u"VIDEO" || label == u"VIDEOS" || label == u"ARTICLE" || label == u"MAGAZINE" || label == u"DEEP_LINK"
            || raw.contains(u"videoQuality"_s))
            continue;
        auto item = entity(wrapper, kind);
        if (item.isEmpty())
            continue;
        auto key = item.value(u"kind"_s).toString() + u'/' + item.value(u"id"_s).toString();
        if (seen.contains(key))
            continue;
        seen.insert(key);
        results.append(item);
    }
}

static bool has_next_page(QJsonObject const& page, int offset, int limit = page_size)
{
    auto const available = page.value(u"totalNumberOfItems"_s).toInt();
    auto const upstream_offset = page.value(u"offset"_s).toInt(offset);
    auto const count = page.value(u"items"_s).toArray().size();
    return upstream_offset == offset && count >= limit
        && offset + limit <= max_offset && offset + limit < available;
}

static QJsonObject item_page(QJsonArray const& items, int next_offset = 0)
{
    QJsonObject page { { u"items"_s, items } };
    if (next_offset > 0)
        page.insert(u"nextCursor"_s, u"offset:"_s + QString::number(next_offset));
    return page;
}

static std::optional<QJsonObject> decode_search(RequestPlan const& request, QJsonObject const& document)
{
    bool recognized = document.value(u"topHits"_s).isArray();
    bool more = false;
    QSet<QString> seen;
    QJsonArray items;
    int limit = request.kind.isEmpty() ? 20 : page_size;
    if (request.kind.isEmpty() && request.offset == 0)
        append_items(items, seen, document.value(u"topHits"_s).toArray(), {}, 12);
    for (auto const& kind : { u"track"_s, u"album"_s, u"artist"_s, u"playlist"_s }) {
        if (!request.kind.isEmpty() && request.kind != kind)
            continue;
        auto section = document.value(resource_type(kind)).toObject();
        auto group = section.value(u"items"_s);
        if (!group.isArray())
            continue;
        recognized = true;
        more |= has_next_page(section, request.offset, limit);
        append_items(items, seen, group.toArray(), kind, items.size() + limit);
    }
    if (!recognized)
        return {};
    // The v2 wire contract in the pinned client has no search offset.
    return item_page(items, more && request.host == Host::ApiV1 ? request.offset + limit : 0);
}

static QJsonArray module_items(QJsonObject const& module)
{
    for (auto const& key : { u"items"_s, u"highlights"_s, u"listItems"_s }) {
        if (module.value(key).isArray())
            return module.value(key).toArray();
    }
    return module.value(u"pagedList"_s).toObject().value(u"items"_s).toArray();
}

static QJsonArray legacy_modules(QJsonObject const& document)
{
    QJsonArray modules;
    auto rows = document.value(u"rows"_s).toArray();
    for (qsizetype row = 0; row < qMin<qsizetype>(rows.size(), 48); ++row) {
        auto const entries = rows.at(row).toObject().value(u"modules"_s).toArray();
        for (qsizetype item = 0; item < entries.size() && modules.size() < 64; ++item)
            modules.append(entries.at(item));
    }
    return modules;
}

static QString kind_for_module(QString const& type)
{
    if (type == u"TRACK_LIST")
        return u"track"_s;
    if (type == u"ALBUM_LIST")
        return u"album"_s;
    if (type == u"ARTIST_LIST")
        return u"artist"_s;
    if (type == u"PLAYLIST_LIST")
        return u"playlist"_s;
    if (type == u"MIX_LIST")
        return u"mix"_s;
    return {};
}

static QJsonArray explore_links(QJsonArray const& source)
{
    QJsonArray links;
    QSet<QString> seen;
    for (qsizetype index = 0; index < qMin<qsizetype>(source.size(), 100) && links.size() < 24; ++index) {
        auto wrapper = source.at(index).toObject();
        auto item = raw_item(wrapper);
        auto path = item.value(u"apiPath"_s).toString();
        if (path.isEmpty())
            path = wrapper.value(u"apiPath"_s).toString();
        if (path.startsWith(u'/'))
            path.removeFirst();
        if (!path.startsWith(u"pages/"_s))
            continue;
        auto id = path.sliced(6);
        if (!safe_key(id) || seen.contains(id))
            continue;
        auto title = text(item.value(u"title"_s));
        if (title.isEmpty())
            title = text(item.value(u"name"_s));
        if (title.isEmpty())
            title = text(item.value(u"titleTextInfo"_s));
        if (title.isEmpty())
            continue;
        seen.insert(id);
        links.append(QJsonObject { { u"id"_s, id }, { u"title"_s, title } });
    }
    return links;
}

static void append_section(QJsonArray& sections, QJsonObject const& module, QString const& key, bool include_links)
{
    if (sections.size() >= 24)
        return;
    auto type = module.value(u"type"_s).toString();
    bool link_module = type == u"PAGE_LINKS" || type == u"PAGE_LINKS_CLOUD";
    if ((link_module && !include_links) || type == u"VIDEO_LIST" || type == u"ARTICLE_LIST"
        || type == u"TEXT_BLOCK" || type == u"SOCIAL")
        return;
    auto title = text(module.value(u"title"_s));
    if (title.isEmpty())
        title = text(module.value(u"titleTextInfo"_s));
    if (title.isEmpty())
        title = text(module.value(u"header"_s));
    if (title.isEmpty())
        title = link_module ? u"Explore categories"_s : u"From TIDAL"_s;
    if (link_module) {
        auto links = explore_links(module_items(module));
        if (!links.isEmpty())
            sections.append(QJsonObject { { u"id"_s, key }, { u"title"_s, title }, { u"items"_s, QJsonArray {} }, { u"links"_s, links } });
        return;
    }
    QJsonArray rows;
    QSet<QString> seen;
    append_items(rows, seen, module_items(module), kind_for_module(type), 30);
    if (!rows.isEmpty())
        sections.append(QJsonObject { { u"id"_s, key }, { u"title"_s, title }, { u"items"_s, rows } });
}

static std::optional<QJsonObject> decode_page(RequestPlan const& request, QJsonObject const& document)
{
    auto raw_rows = document.value(u"rows"_s);
    auto raw_items = document.value(u"items"_s);
    auto raw_tabs = document.value(u"tabs"_s);
    if (!raw_rows.isArray() && !raw_items.isArray() && !raw_tabs.isArray())
        return {};

    QJsonArray sections;
    auto const section_key = request.section + u'/' + request.query.queryItemValue(u"cursor"_s).left(32) + u'/';
    bool include_links = request.section == u"explore";
    auto append_modules = [&](QJsonArray const& modules) {
        for (qsizetype i = 0; i < qMin<qsizetype>(modules.size(), 64); ++i)
            append_section(sections, modules.at(i).toObject(), section_key + QString::number(sections.size()), include_links);
    };
    append_modules(legacy_modules(document));
    append_modules(raw_items.toArray());
    auto const tabs = raw_tabs.toArray();
    for (qsizetype i = 0; i < qMin<qsizetype>(tabs.size(), 12); ++i) {
        auto tab = tabs.at(i).toObject();
        append_modules(legacy_modules(tab));
        append_modules(tab.value(u"items"_s).toArray());
    }
    if (sections.isEmpty() && raw_items.isArray())
        append_section(sections, document, section_key + u"0"_s, include_links);

    QJsonObject result { { u"source"_s, u"tidal"_s }, { u"sections"_s, sections } };
    if (request.section == u"home")
        result.insert(u"homeVersion"_s, request.host == Host::ApiV2 ? u"v2"_s : u"v1"_s);
    if (request.host == Host::ApiV2 && request.section == u"home") {
        QJsonArray provider_tabs;
        QSet<QString> seen_tabs;
        auto vibes = document.value(u"header"_s).toObject().value(u"vibes"_s).toObject().value(u"items"_s).toArray();
        for (qsizetype i = 0; i < qMin<qsizetype>(vibes.size(), 16); ++i) {
            auto tab = vibes.at(i).toObject();
            auto id = tab.value(u"type"_s).toString().toLower();
            auto title = text(tab.value(u"name"_s));
            if (safe_key(id) && !title.isEmpty() && !seen_tabs.contains(id)) {
                seen_tabs.insert(id);
                provider_tabs.append(QJsonObject { { u"id"_s, id }, { u"title"_s, title } });
            }
        }
        if (!provider_tabs.isEmpty())
            result.insert(u"tabs"_s, provider_tabs);
        result.insert(u"activeTab"_s, request.path.sliced(request.path.lastIndexOf(u'/') + 1));
        auto cursor = document.value(u"page"_s).toObject().value(u"cursor"_s).toString();
        if (!cursor.isEmpty() && safe_cursor(cursor) && cursor != request.query.queryItemValue(u"cursor"_s, QUrl::FullyDecoded))
            result.insert(u"nextCursor"_s, cursor);
    }
    if (request.section == u"home") {
        bool const has_raw_content = (raw_rows.isArray() && !raw_rows.toArray().isEmpty())
            || (raw_items.isArray() && !raw_items.toArray().isEmpty())
            || (raw_tabs.isArray() && !raw_tabs.toArray().isEmpty());
        result.insert(u"rawEmpty"_s, !has_raw_content && !result.contains(u"nextCursor"_s));
    }
    return result;
}

static std::optional<QJsonObject> decode_feed(QJsonObject const& document)
{
    auto activities = document.value(u"activities"_s);
    if (!activities.isArray())
        return {};
    QJsonArray rows;
    auto const source = activities.toArray();
    for (qsizetype i = 0; i < qMin<qsizetype>(source.size(), 200) && rows.size() < 60; ++i) {
        auto entry = source.at(i).toObject();
        auto activity = entry.value(u"followableActivity"_s).toObject();
        QJsonObject row;
        for (auto const& key : { u"historyMix"_s, u"album"_s, u"track"_s, u"playlist"_s }) {
            row = entity(activity.value(key).toObject(), key == u"historyMix" ? u"mix"_s : key);
            if (!row.isEmpty())
                break;
        }
        if (row.isEmpty())
            continue;
        auto date = activity.value(u"occurredAt"_s).toString().left(64);
        auto date_time = QDateTime::fromString(date, Qt::ISODateWithMs);
        if (date_time.isValid()) {
            row.insert(u"occurredAt"_s, date);
            row.insert(u"activityAt"_s, date);
        }
        if (entry.value(u"seen"_s).isBool())
            row.insert(u"seen"_s, entry.value(u"seen"_s));
        auto activity_type = text(activity.value(u"activityType"_s));
        if (!activity_type.isEmpty())
            row.insert(u"activityType"_s, activity_type);
        rows.append(row);
    }
    QJsonArray sections;
    if (!rows.isEmpty())
        sections.append(QJsonObject { { u"id"_s, u"activities"_s }, { u"title"_s, u"TIDAL activity"_s }, { u"items"_s, rows } });
    auto unseen = document.value(u"stats"_s).toObject().value(u"totalNotSeenActivities"_s).toInt();
    return QJsonObject { { u"source"_s, u"tidal"_s }, { u"sections"_s, sections }, { u"unseenCount"_s, qMax(0, unseen) } };
}

static std::optional<QJsonObject> decode_detail(RequestPlan const& request, QJsonObject document)
{
    QJsonArray tracks;
    if (request.kind == u"mix") {
        QJsonObject mix;
        QSet<QString> seen;
        for (auto const& entry : legacy_modules(document)) {
            auto module = entry.toObject();
            if (module.value(u"type"_s).toString() == u"MIX_HEADER")
                mix = module.value(u"mix"_s).toObject();
            else if (module.value(u"type"_s).toString() == u"TRACK_LIST")
                append_items(tracks, seen, module_items(module), u"track"_s, 100);
        }
        if (mix.isEmpty())
            return {};
        auto wire_id = provider_id(mix.value(u"id"_s));
        if (wire_id.isEmpty())
            wire_id = provider_id(mix.value(u"mixId"_s));
        if (!wire_id.isEmpty() && wire_id != request.resourceId)
            return {};
        mix.insert(u"id"_s, request.resourceId);
        document = mix;
    }

    auto item = entity(document, request.kind);
    if (item.value(u"id"_s).toString() != request.resourceId)
        return {};
    if (request.response == Response::Artwork) {
        auto url = artwork(raw_item(document), request.kind, true);
        if (url.isEmpty())
            return {};
        return QJsonObject { { u"artwork"_s, url } };
    }
    QJsonObject result { { u"item"_s, item } };
    if (request.kind == u"mix")
        result.insert(u"items"_s, tracks);
    return result;
}

std::optional<QJsonObject> decode(RequestPlan const& request, QJsonObject const& document)
{
    if (document.contains(u"errors"_s) || document.contains(u"subStatus"_s))
        return {};
    switch (request.response) {
    case Response::Search:
        return decode_search(request, document);
    case Response::Items: {
        auto source = document.value(u"items"_s);
        if (!source.isArray())
            return {};
        QJsonArray items;
        QSet<QString> seen;
        append_items(items, seen, source.toArray(), request.kind, page_size);
        return item_page(items, has_next_page(document, request.offset) ? request.offset + page_size : 0);
    }
    case Response::Detail:
    case Response::Artwork:
        return decode_detail(request, document);
    case Response::Page:
        return decode_page(request, document);
    case Response::Feed:
        return decode_feed(document);
    }
    return {};
}

}