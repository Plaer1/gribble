/*
 * Copyright (c) 2026, the Gribble developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <QCryptographicHash>
#include <QDateTime>
#include <QJsonArray>
#include <QLocale>
#include <QRegularExpression>
#include <QSet>
#include <UI/Qt/Tidal/TidalSoneLibrary.h>
#include <cmath>

namespace Ladybird::TidalSoneLibrary {

using namespace Qt::StringLiterals;

namespace {

constexpr int maximum_offset = 1'000'000;

struct Collection {
    QString path;
    QByteArray formKey;
};

std::optional<Collection> collection_for(QString const& kind)
{
    if (kind == u"track")
        return Collection { u"tracks"_s, "trackId" };
    if (kind == u"album")
        return Collection { u"albums"_s, "albumId" };
    if (kind == u"artist")
        return Collection { u"artists"_s, "artistId" };
    if (kind == u"playlist")
        return Collection { u"playlists"_s, "uuid" };
    return {};
}

bool valid_id(QString const& value, bool numeric)
{
    static QRegularExpression const safe_component(u"\\A[A-Za-z0-9_-]{1,128}\\z"_s);
    static QRegularExpression const positive_id(u"\\A[1-9][0-9]{0,19}\\z"_s);
    return (numeric ? positive_id : safe_component).match(value).hasMatch();
}

QString numeric_id(QJsonValue const& value)
{
    auto id = value.toString();
    if (value.isDouble()) {
        auto numeric = value.toInteger(-1);
        if (numeric > 0)
            id = QString::number(numeric);
    }
    return valid_id(id, true) ? id : QString {};
}

std::optional<int> parse_offset(QString const& value)
{
    static QRegularExpression const pattern(u"\\A(?:0|[1-9][0-9]{0,6})\\z"_s);
    if (!pattern.match(value).hasMatch())
        return {};
    auto offset = value.toInt();
    return offset <= maximum_offset ? std::optional { offset } : std::nullopt;
}

QString account_path(AccountContext const& account)
{
    return u"/v1/users/"_s + account.userId;
}

QString playlist_path(RequestPlan const& request)
{
    return u"/v1/playlists/"_s + request.id;
}

void set_endpoint(RequestPlan& request, QString path, Stage stage, QByteArray method = "GET")
{
    request.path = std::move(path);
    request.query = {};
    request.query.addQueryItem(u"countryCode"_s, request.account.countryCode);
    request.stage = stage;
    request.method = std::move(method);
    request.body.clear();
    request.ifNoneMatch.clear();
}

void paginate(RequestPlan& request, int limit, int offset)
{
    request.query.addQueryItem(u"limit"_s, QString::number(limit));
    request.query.addQueryItem(u"offset"_s, QString::number(offset));
}

void add_browser_context(QUrlQuery& query)
{
    query.addQueryItem(u"deviceType"_s, u"BROWSER"_s);
    static QRegularExpression const valid_locale(u"^[a-z]{2,3}_[A-Z]{2}$"_s);
    auto locale = QLocale::system().name();
    if (valid_locale.match(locale).hasMatch())
        query.addQueryItem(u"locale"_s, locale);
}

bool valid_version(QByteArray const& etag)
{
    if (etag.size() < 3 || etag.size() > 256 || !etag.startsWith('"') || !etag.endsWith('"'))
        return false;
    for (auto character : QByteArrayView(etag).sliced(1, etag.size() - 2)) {
        if (character < '!' || character > '~' || character == '"')
            return false;
    }
    return true;
}

QString make_entry_id(RequestPlan const& request, int position, QString const& track_id)
{
    auto offset = QByteArray::number(position);
    QCryptographicHash hash(QCryptographicHash::Sha256);
    for (auto const& field : { request.account.userId.toUtf8(), request.account.countryCode.toUtf8(), request.id.toUtf8(), offset, track_id.toUtf8(), request.version }) {
        hash.addData(field);
        hash.addData(QByteArrayView("\n", 1));
    }
    return u"v1-"_s + QString::fromLatin1(offset) + u'-' + QString::fromLatin1(hash.result().toHex());
}

std::optional<int> entry_position(QString const& entry_id)
{
    static QRegularExpression const pattern(u"\\Av1-([0-9]{1,7})-[0-9a-f]{64}\\z"_s);
    auto match = pattern.match(entry_id);
    return match.hasMatch() ? parse_offset(match.captured(1)) : std::nullopt;
}

QString limited_text(QJsonValue const& value)
{
    return value.toString().left(250).trimmed();
}

QString added_date(QJsonObject const& item)
{
    for (auto const& field : { u"created"_s, u"dateAdded"_s }) {
        auto date = item.value(field).toString();
        if (date.size() <= 48 && QDateTime::fromString(date, Qt::ISODate).isValid())
            return date;
    }
    return {};
}

void add_artwork(QJsonObject& result, QString artwork_id)
{
    static QRegularExpression const image_id(u"\\A[0-9a-fA-F]{8}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{12}\\z"_s);
    if (!image_id.match(artwork_id).hasMatch())
        return;
    artwork_id.replace(u'-', u'/');
    result.insert(u"artwork"_s, u"https://resources.tidal.com/images/"_s + artwork_id + u"/320x320.jpg"_s);
    result.insert(u"hasArtwork"_s, true);
}

QString playlist_entry_kind(QJsonObject const& wrapped)
{
    auto type = wrapped.value(u"type"_s).toString().toLower();
    return type == u"track" || type == u"video" ? type : QString {};
}

QJsonObject item_row(QJsonObject const& item, QString const& kind)
{
    bool const playlist = kind == u"playlist";
    auto id = playlist ? item.value(u"uuid"_s).toString() : numeric_id(item.value(u"id"_s));
    auto title = limited_text(item.value(kind == u"artist" ? u"name"_s : u"title"_s));
    if (!valid_id(id, !playlist) || title.isEmpty())
        return {};

    auto album = item.value(u"album"_s).toObject();
    auto artist = item.value(u"artist"_s).toObject();
    auto artists = item.value(u"artists"_s).toArray();
    if (artist.isEmpty() && !artists.isEmpty())
        artist = artists.first().toObject();
    auto subtitle = limited_text(artist.value(u"name"_s));
    if (playlist)
        subtitle = limited_text(item.value(u"creator"_s).toObject().value(u"name"_s));
    QJsonObject row { { u"id"_s, id }, { u"kind"_s, kind }, { u"title"_s, title }, { u"subtitle"_s, subtitle } };

    auto const duration = item.value(u"duration"_s).toInteger(-1);
    if (duration >= 0 && duration <= 7 * 24 * 3600)
        row.insert(u"durationSeconds"_s, duration);
    if (auto artist_id = numeric_id(artist.value(u"id"_s)); !artist_id.isEmpty())
        row.insert(u"trackArtistId"_s, artist_id);
    if (auto album_id = numeric_id(album.value(u"id"_s)); !album_id.isEmpty()) {
        row.insert(u"albumId"_s, album_id);
        row.insert(u"albumTitle"_s, limited_text(album.value(u"title"_s)));
    }

    QString picture;
    if (playlist) {
        auto tracks = item.value(u"numberOfTracks"_s).toInteger(-1);
        auto videos = item.value(u"numberOfVideos"_s).toInteger(0);
        if (tracks >= 0 && tracks <= maximum_offset && videos >= 0 && videos <= maximum_offset)
            row.insert(u"itemCount"_s, tracks + videos);
        picture = item.value(u"squareImage"_s).toString();
        if (picture.isEmpty())
            picture = item.value(u"image"_s).toString();
    } else if (kind == u"album") {
        picture = item.value(u"cover"_s).toString();
    } else if (kind == u"artist") {
        picture = item.value(u"picture"_s).toString();
    } else if (kind == u"video") {
        picture = item.value(u"imageId"_s).toString();
    } else {
        picture = album.value(u"cover"_s).toString();
    }
    add_artwork(row, picture);
    return row;
}

std::optional<QJsonObject> decode_page(RequestPlan const& request, QJsonObject const& response)
{
    auto value = response.value(u"items"_s);
    auto response_offset = response.value(u"offset"_s);
    if (!value.isArray() || (!response_offset.isUndefined() && response_offset.toInteger(-1) != request.offset))
        return {};
    auto source = value.toArray();
    auto total = response.value(u"totalNumberOfItems"_s).toInteger(-1);
    if (source.size() > request.limit || total < 0 || total > maximum_offset || request.offset + source.size() > total)
        return {};
    // An empty middle page cannot safely advance a positional cursor.
    if (source.isEmpty() && request.offset < total)
        return {};

    QJsonArray items;
    for (qsizetype index = 0; index < source.size(); ++index) {
        auto wrapper = source.at(index).toObject();
        auto item = request.stage == Stage::ListOwned ? wrapper : wrapper.value(u"item"_s).toObject();
        auto kind = request.stage == Stage::ListPlaylist ? playlist_entry_kind(wrapper) : request.kind;
        if (kind.isEmpty())
            continue;
        auto row = item_row(item, kind);
        if (row.isEmpty())
            continue;
        if (request.stage == Stage::ListFavorites)
            row.insert(u"favorited"_s, true);
        auto date = added_date(wrapper);
        if (date.isEmpty())
            date = added_date(item);
        if (!date.isEmpty())
            row.insert(u"addedAt"_s, date);
        if (kind == u"playlist") {
            auto creator = numeric_id(item.value(u"creator"_s).toObject().value(u"id"_s));
            bool owned = creator == request.account.userId || (request.stage == Stage::ListOwned && creator.isEmpty());
            row.insert(u"owned"_s, owned);
            row.insert(u"canEdit"_s, owned && request.account.editablePlaylist);
        }
        if (request.stage == Stage::ListPlaylist && kind == u"track" && !request.version.isEmpty())
            row.insert(u"entryId"_s, make_entry_id(request, request.offset + index, row.value(u"id"_s).toString()));
        items.append(row);
    }
    QJsonObject result { { u"items"_s, items } };
    auto next = request.offset + source.size();
    if (next < total)
        result.insert(u"nextCursor"_s, u"v1-"_s + QString::number(next));
    return result;
}

std::optional<QJsonObject> decode_folders(RequestPlan const& request, QJsonObject const& response)
{
    auto source_value = response.value(u"items"_s);
    if (!source_value.isArray())
        return {};
    auto cursor_value = response.value(u"cursor"_s);
    // A cursor must be a string or null. Anything else is an unpageable reply.
    if (!cursor_value.isUndefined() && !cursor_value.isNull() && !cursor_value.isString())
        return {};
    auto cursor = cursor_value.toString();
    if (cursor.size() > 512)
        return {};

    QJsonArray items;
    QSet<QString> seen;
    auto source = source_value.toArray();
    auto const scanned = qMin<qsizetype>(source.size(), 128);
    for (qsizetype index = 0; index < scanned; ++index) {
        auto wrapper = source.at(index).toObject();
        auto const type = wrapper.value(u"itemType"_s).toString();
        auto const trn = wrapper.value(u"trn"_s).toString();
        if (type == u"FOLDER") {
            if (!trn.startsWith(u"trn:folder:"_s))
                continue;
            auto id = trn.sliced(11);
            if (!valid_id(id, false) || id == request.id || seen.contains(u"folder/"_s + id))
                continue;
            seen.insert(u"folder/"_s + id);
            QJsonObject row {
                { u"id"_s, id },
                { u"kind"_s, u"folder"_s },
                { u"title"_s, limited_text(wrapper.value(u"name"_s)) },
                { u"itemCount"_s, wrapper.value(u"data"_s).toObject().value(u"totalNumberOfItems"_s).toInt(0) },
            };
            if (row.value(u"title"_s).toString().isEmpty())
                continue;
            items.append(row);
        } else if (type == u"PLAYLIST") {
            auto data = wrapper.value(u"data"_s).toObject();
            auto row = item_row(data, u"playlist"_s);
            if (row.isEmpty())
                continue;
            auto id = row.value(u"id"_s).toString();
            if (seen.contains(u"playlist/"_s + id))
                continue;
            seen.insert(u"playlist/"_s + id);
            auto date = wrapper.value(u"addedAt"_s).toString();
            if (date.size() <= 48)
                row.insert(u"addedAt"_s, date);
            auto creator = numeric_id(data.value(u"creator"_s).toObject().value(u"id"_s));
            bool owned = !creator.isEmpty() && creator == request.account.userId;
            row.insert(u"owned"_s, owned);
            row.insert(u"canEdit"_s, owned && request.account.editablePlaylist);
            items.append(row);
        }
    }

    QJsonObject result { { u"items"_s, items } };
    auto const request_cursor = request.query.queryItemValue(u"cursor"_s, QUrl::FullyDecoded);
    if (!items.isEmpty() && !cursor.isEmpty() && cursor != request_cursor) {
        result.insert(u"nextCursor"_s, cursor);
        result.insert(u"nextOffset"_s, request.offset + static_cast<int>(scanned));
    }
    return result;
}

Result failure(QString code, QString message)
{
    return { {}, {}, std::move(code), std::move(message) };
}

Result malformed()
{
    return failure(u"invalidResponse"_s, u"TIDAL returned an invalid collection or playlist response."_s);
}

Result conflict()
{
    return failure(u"conflict"_s, u"The playlist changed. Refresh it before trying again."_s);
}

bool metadata_matches(RequestPlan const& request, QJsonObject const& document)
{
    auto id = document.value(u"uuid"_s).toString();
    auto creator = numeric_id(document.value(u"creator"_s).toObject().value(u"id"_s));
    return (id.isEmpty() || id == request.id) && (creator.isEmpty() || creator == request.account.userId);
}

RequestPlan write_plan(RequestPlan request)
{
    auto path = playlist_path(request);
    if (request.operation == u"playlistAdd") {
        set_endpoint(request, path + u"/items"_s, Stage::Write, "POST");
        request.body = "trackIds=" + request.trackId.toLatin1() + "&onDupes=FAIL&onArtifactNotFound=FAIL";
    } else if (request.operation == u"playlistRemove") {
        set_endpoint(request, path + u"/items/"_s + QString::number(request.offset), Stage::Write, "DELETE");
    } else {
        set_endpoint(request, path, Stage::Write, "DELETE");
    }
    // This is the version header used for these native TIDAL write routes.
    // Never send a wildcard or make a write after a missing/weak version.
    request.ifNoneMatch = request.version;
    return request;
}

}

bool handles(QString const& operation)
{
    return operation == u"playlistFolders" || operation == u"ownedPlaylists" || operation == u"library" || operation == u"favorite"
        || operation == u"playlistItems" || operation == u"playlistDelete" || operation == u"playlistAdd" || operation == u"playlistRemove";
}

// Folder listing and public playlist reads are addressed by resource key and do
// not need the signed-in user's numeric account id.
static bool needs_account_id(QString const& operation)
{
    return operation != u"playlistFolders" && operation != u"playlistItems";
}

std::optional<RequestPlan> plan(QString const& operation, QJsonObject const& args, AccountContext const& account)
{
    static QRegularExpression const market_pattern(u"\\A[A-Z]{2}\\z"_s);
    if (!handles(operation) || !market_pattern.match(account.countryCode).hasMatch())
        return {};
    if (needs_account_id(operation) && !valid_id(account.userId, true))
        return {};

    RequestPlan request;
    request.account = account;
    request.operation = operation;
    request.id = args.value(u"id"_s).toString();
    request.kind = args.value(u"kind"_s).toString();

    if (operation == u"playlistFolders") {
        auto folder_id = args.value(u"folderId"_s).toString();
        if (!valid_id(folder_id, false))
            return {};
        auto cursor_value = args.value(u"cursor"_s);
        auto offset_value = args.value(u"offset"_s);
        if (!cursor_value.isUndefined() && !cursor_value.isString())
            return {};
        auto cursor = cursor_value.toString();
        // Offset and cursor travel together as a paging continuation. Neither
        // is accepted alone, and a cursor must stay short and control-free.
        if (cursor_value.isUndefined() != offset_value.isUndefined())
            return {};
        int offset = 0;
        if (!offset_value.isUndefined()) {
            if (!offset_value.isDouble())
                return {};
            auto raw = offset_value.toDouble();
            if (raw < 0 || raw > maximum_offset || std::floor(raw) != raw)
                return {};
            offset = static_cast<int>(raw);
            if (cursor.size() > 512)
                return {};
            for (auto character : cursor) {
                if (character.isSpace() || character.category() == QChar::Other_Control)
                    return {};
            }
        }
        request.id = folder_id;
        request.offset = offset;
        request.host = Host::ApiV2;
        set_endpoint(request, u"/v2/my-collection/playlists/folders"_s, Stage::ListFolders);
        request.query.addQueryItem(u"folderId"_s, folder_id);
        request.query.addQueryItem(u"limit"_s, QString::number(request.limit));
        request.query.addQueryItem(u"offset"_s, QString::number(offset));
        request.query.addQueryItem(u"order"_s, u"DATE_UPDATED"_s);
        request.query.addQueryItem(u"orderDirection"_s, u"DESC"_s);
        add_browser_context(request.query);
        if (!cursor.isEmpty())
            request.query.addQueryItem(u"cursor"_s, cursor);
        return request;
    }

    auto cursor = args.value(u"cursor"_s).toString();
    if (!cursor.isEmpty()) {
        auto offset = cursor.startsWith(u"v1-") ? parse_offset(cursor.sliced(3)) : std::nullopt;
        if (!offset)
            return {};
        request.offset = *offset;
    }

    if (operation == u"ownedPlaylists") {
        request.kind = u"playlist"_s;
        set_endpoint(request, account_path(account) + u"/playlists"_s, Stage::ListOwned);
        paginate(request, request.limit, request.offset);
        return request;
    }
    if (operation == u"library" || operation == u"favorite") {
        auto collection = collection_for(request.kind);
        if (!collection)
            return {};
        auto path = account_path(account) + u"/favorites/"_s + collection->path;
        if (operation == u"library") {
            set_endpoint(request, path, Stage::ListFavorites);
            paginate(request, request.limit, request.offset);
            if (request.kind != u"playlist") {
                request.query.addQueryItem(u"order"_s, u"DATE"_s);
                request.query.addQueryItem(u"orderDirection"_s, u"DESC"_s);
            }
        } else {
            auto enabled = args.value(u"enabled"_s);
            if (!cursor.isEmpty() || !enabled.isBool() || !valid_id(request.id, request.kind != u"playlist"))
                return {};
            request.mutationKey = path + u'/' + request.id;
            if (enabled.toBool()) {
                set_endpoint(request, path, Stage::Write, "POST");
                request.body = collection->formKey + '=' + request.id.toLatin1();
            } else {
                set_endpoint(request, path + u'/' + request.id, Stage::Write, "DELETE");
            }
        }
        return request;
    }
    if (!valid_id(request.id, false))
        return {};
    auto path = playlist_path(request);
    if (operation == u"playlistItems") {
        if (account.editablePlaylist) {
            set_endpoint(request, path, Stage::LoadPageVersion);
        } else {
            set_endpoint(request, path + u"/items"_s, Stage::ListPlaylist);
            paginate(request, request.limit, request.offset);
        }
        return request;
    }

    if (!account.editablePlaylist || !cursor.isEmpty())
        return {};
    request.trackId = args.value(u"trackId"_s).toString();
    request.entryId = args.value(u"entryId"_s).toString();
    if (operation != u"playlistDelete" && !valid_id(request.trackId, true))
        return {};
    if (operation == u"playlistRemove") {
        auto position = entry_position(request.entryId);
        if (!position)
            return {};
        request.offset = *position;
    }
    request.mutationKey = path;
    set_endpoint(request, path, Stage::LoadWriteVersion);
    return request;
}

Result decode(RequestPlan const& current, QJsonObject const& document, QByteArray const& etag)
{
    auto request = current;
    switch (request.stage) {
    case Stage::ListFolders: {
        auto page = decode_folders(request, document);
        if (!page)
            return malformed();
        return { {}, std::move(*page), {}, {} };
    }
    case Stage::ListOwned:
    case Stage::ListFavorites:
    case Stage::ListPlaylist: {
        auto page = decode_page(request, document);
        if (!page)
            return malformed();
        if (request.stage == Stage::ListPlaylist && !request.version.isEmpty()) {
            request.pendingPage = *page;
            set_endpoint(request, playlist_path(request), Stage::CheckPageVersion);
            return { std::move(request), {}, {}, {} };
        }
        return { {}, std::move(*page), {}, {} };
    }
    case Stage::LoadPageVersion:
        // A missing version keeps a playlist readable without editable rows.
        if (metadata_matches(request, document) && valid_version(etag))
            request.version = etag;
        set_endpoint(request, playlist_path(request) + u"/items"_s, Stage::ListPlaylist);
        paginate(request, request.limit, request.offset);
        return { std::move(request), {}, {}, {} };
    case Stage::CheckPageVersion:
        if (!metadata_matches(request, document) || etag != request.version)
            return conflict();
        return { {}, std::move(request.pendingPage), {}, {} };
    case Stage::LoadWriteVersion:
        if (!metadata_matches(request, document))
            return failure(u"notOwned"_s, u"This playlist is no longer editable by the signed-in account."_s);
        if (!valid_version(etag))
            return failure(u"versionUnavailable"_s, u"TIDAL did not provide a safe playlist version for this change."_s);
        request.version = etag;
        if (request.operation == u"playlistRemove") {
            if (make_entry_id(request, request.offset, request.trackId) != request.entryId)
                return conflict();
            set_endpoint(request, playlist_path(request) + u"/items"_s, Stage::VerifyRemovePosition);
            paginate(request, 1, request.offset);
            return { std::move(request), {}, {}, {} };
        }
        return { write_plan(std::move(request)), {}, {}, {} };
    case Stage::VerifyRemovePosition: {
        auto source = document.value(u"items"_s).toArray();
        auto offset = document.value(u"offset"_s);
        if (source.size() != 1 || (!offset.isUndefined() && offset.toInteger(-1) != request.offset))
            return conflict();
        auto row = source.first().toObject();
        if (playlist_entry_kind(row) != u"track" || numeric_id(row.value(u"item"_s).toObject().value(u"id"_s)) != request.trackId)
            return conflict();
        set_endpoint(request, playlist_path(request), Stage::CheckRemoveVersion);
        return { std::move(request), {}, {}, {} };
    }
    case Stage::CheckRemoveVersion:
        if (!metadata_matches(request, document) || etag != request.version)
            return conflict();
        return { write_plan(std::move(request)), {}, {}, {} };
    case Stage::Write:
        return {};
    }
    return malformed();
}

}
