/*
 * Copyright (c) 2026, the Gribble developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include "TidalCatalog.h"
#include <QHash>
#include <QJsonArray>
#include <QRegularExpression>
#include <QSet>

namespace Ladybird::TidalCatalog {

using namespace Qt::StringLiterals;

static constexpr qsizetype max_items = 30;
static constexpr qsizetype max_scanned_links = 256;
static constexpr qsizetype max_included_resources = 512;

static bool valid_id(QString const& id)
{
    static QRegularExpression const pattern(u"^[A-Za-z0-9_-]{1,128}$"_s);
    return pattern.match(id).hasMatch() && id != u"me";
}

static RequestPlan mix_plan(QString const& flavor)
{
    QString resource;
    QString id;
    QString title;
    if (flavor == u"daily") {
        resource = u"userDailyMixes"_s;
        id = u"dailyMixes"_s;
        title = u"Daily mixes"_s;
    } else if (flavor == u"newRelease") {
        resource = u"userNewReleaseMixes"_s;
        id = u"newReleaseMixes"_s;
        title = u"New release mixes"_s;
    } else {
        resource = u"userDiscoveryMixes"_s;
        id = u"discoveryMixes"_s;
        title = u"Discovery mixes"_s;
    }
    return { u"/v2/"_s + resource + u"/me/relationships/items"_s,
        QUrlQuery(u"include=items,items.coverArt"_s), id, title, u"playlist"_s, true };
}

std::optional<RequestPlan> plan(QString const& section, QJsonObject const& args, bool collection_read, bool recommendations_read, QString const& authenticated_market)
{
    if (section == u"home") {
        auto const flavor_value = args.value(u"flavor"_s);
        if (!flavor_value.isUndefined() && !flavor_value.isString())
            return {};
        auto flavor = flavor_value.toString();
        if (recommendations_read && (flavor.isEmpty() || flavor == u"daily" || flavor == u"discovery" || flavor == u"newRelease"))
            return mix_plan(flavor.isEmpty() ? u"daily"_s : flavor);
        // Home already has a library shelf. Only an explicit saved request
        // should fetch its alternative projection.
        if (collection_read && flavor == u"saved")
            return RequestPlan { u"/v2/userCollectionAlbums/me/relationships/items"_s,
                QUrlQuery(u"include=items,items.artists,items.coverArt&sort=-addedAt"_s),
                u"savedAlbums"_s, u"Recently saved albums"_s, u"album"_s };
        return {};
    }
    if (section != u"explore")
        return {};

    auto const album_value = args.value(u"albumId"_s);
    auto const artist_value = args.value(u"artistId"_s);
    if ((!album_value.isUndefined() && !album_value.isString()) || (!artist_value.isUndefined() && !artist_value.isString()))
        return {};
    auto album = album_value.toString();
    auto artist = artist_value.toString();
    if (album.isEmpty() && artist.isEmpty()) {
        if (recommendations_read)
            return mix_plan(u"discovery"_s);
        return {};
    }

    // Two seeds or a malformed ID do not create a request.
    if ((!album.isEmpty() && !artist.isEmpty()) || !valid_id(album.isEmpty() ? artist : album))
        return {};

    RequestPlan result;
    if (!album.isEmpty()) {
        result = { u"/v2/albums/"_s + album + u"/relationships/similarAlbums"_s,
            QUrlQuery(u"include=similarAlbums,similarAlbums.artists,similarAlbums.coverArt"_s),
            u"similarAlbums"_s, u"Similar albums"_s, u"album"_s };
    } else {
        result = { u"/v2/artists/"_s + artist + u"/relationships/similarArtists"_s,
            QUrlQuery(u"include=similarArtists,similarArtists.profileArt"_s),
            u"similarArtists"_s, u"Similar artists"_s, u"artist"_s };
    }
    static QRegularExpression const country_pattern(u"^[A-Z]{2}$"_s);
    if (country_pattern.match(authenticated_market).hasMatch())
        result.query.addQueryItem(u"countryCode"_s, authenticated_market);
    return result;
}

QJsonObject fallback(QString const& section)
{
    auto reason = u"Connect an account with access to saved albums or recommendations to see more here."_s;
    if (section == u"explore")
        reason = u"Search for music or open an album or artist to explore related releases."_s;
    else if (section == u"feed")
        reason = u"TIDAL activity is unavailable through this app. Gribble can show saved collection activity."_s;
    return { { u"source"_s, u"fallback"_s }, { u"sections"_s, QJsonArray {} }, { u"reason"_s, reason } };
}

static QString resource_type(QString const& kind)
{
    if (kind == u"playlist" || kind == u"album" || kind == u"artist")
        return kind + u's';
    return {};
}

static QHash<QString, QJsonObject> index_included(QJsonArray const& included)
{
    QHash<QString, QJsonObject> index;
    auto const limit = qMin(included.size(), max_included_resources);
    for (qsizetype offset = 0; offset < limit; ++offset) {
        auto item = included.at(offset).toObject();
        auto id = item.value(u"id"_s).toString();
        auto type = item.value(u"type"_s).toString();
        if (valid_id(id) && !type.isEmpty() && type.size() <= 32)
            index.insert(type + u'/' + id, item);
    }
    return index;
}

static QJsonObject catalog_item(QJsonObject const& linkage, QString const& kind, QHash<QString, QJsonObject> const& included)
{
    auto id = linkage.value(u"id"_s).toString();
    auto type = linkage.value(u"type"_s).toString();
    auto item = linkage.contains(u"attributes"_s) ? linkage : included.value(type + u'/' + id);
    auto attributes = item.value(u"attributes"_s).toObject();
    auto title = attributes.value(kind == u"album" ? u"title"_s : u"name"_s).toString().trimmed().left(250);
    if (title.isEmpty())
        return {};

    auto artists = item.value(u"relationships"_s).toObject().value(u"artists"_s).toObject().value(u"data"_s).toArray();
    QString subtitle;
    if (!artists.isEmpty()) {
        auto artist = included.value(u"artists/"_s + artists.first().toObject().value(u"id"_s).toString());
        subtitle = artist.value(u"attributes"_s).toObject().value(u"name"_s).toString().trimmed().left(250);
    }
    return { { u"id"_s, id }, { u"kind"_s, kind }, { u"title"_s, title }, { u"subtitle"_s, subtitle } };
}

std::optional<QJsonObject> decode(RequestPlan const& request, QJsonObject const& document, ItemDecoder const& decode_item)
{
    auto data = document.value(u"data"_s);
    auto type = resource_type(request.itemKind);
    if (!data.isArray() || type.isEmpty() || document.contains(u"errors"_s))
        return {};

    auto included = decode_item ? QHash<QString, QJsonObject> {} : index_included(document.value(u"included"_s).toArray());
    auto source = data.toArray();
    QJsonArray items;
    QSet<QString> seen;
    auto const limit = qMin(source.size(), max_scanned_links);
    for (qsizetype offset = 0; offset < limit && items.size() < max_items; ++offset) {
        auto link = source.at(offset).toObject();
        auto id = link.value(u"id"_s).toString();
        if (!valid_id(id) || link.value(u"type"_s).toString() != type || seen.contains(id))
            continue;
        auto item = decode_item ? decode_item(link) : catalog_item(link, request.itemKind, included);
        if (item.value(u"id"_s).toString() != id || item.value(u"kind"_s).toString() != request.itemKind
            || item.value(u"title"_s).toString().trimmed().isEmpty())
            continue;
        seen.insert(id);
        items.append(item);
    }

    QJsonArray sections;
    if (!items.isEmpty())
        sections.append(QJsonObject { { u"id"_s, request.sectionId }, { u"title"_s, request.title }, { u"items"_s, items } });
    return QJsonObject { { u"source"_s, u"tidal"_s }, { u"sections"_s, sections } };
}

}