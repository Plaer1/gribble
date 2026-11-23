/*
 * Copyright (c) 2026, the Gribble developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Fixture probe for the SONE-shaped TIDAL request layer. Exercises the
 * TidalSoneLibrary playlist-folder planner/decoder and the TidalSoneCatalog
 * home/explore planner/decoder against recorded SONE wire shapes. Standalone:
 * compiled manually, not part of the browser build.
 */

#include <QCoreApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLocale>
#include <cassert>
#include <iostream>
#include <UI/Qt/Tidal/TidalSoneCatalog.h>
#include <UI/Qt/Tidal/TidalSoneLibrary.h>

using namespace Qt::StringLiterals;
namespace Catalog = Ladybird::TidalSoneCatalog;
namespace Library = Ladybird::TidalSoneLibrary;

static QJsonObject json(char const* text)
{
    return QJsonDocument::fromJson(text).object();
}

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    QLocale::setDefault(QLocale(u"en_US"_s));

    // ---- playlist folders ----
    Library::AccountContext const account { u"13"_s, u"US"_s, false };
    auto root = Library::plan(u"playlistFolders"_s, json(R"({"folderId":"root"})"), account);
    assert(root.has_value());
    assert(root->host == Library::Host::ApiV2);
    assert(root->path == u"/v2/my-collection/playlists/folders");
    assert(root->query.queryItemValue(u"folderId"_s) == u"root");
    assert(root->query.queryItemValue(u"limit"_s) == u"50");
    assert(root->query.queryItemValue(u"offset"_s) == u"0");
    assert(root->query.queryItemValue(u"order"_s) == u"DATE_UPDATED");
    assert(root->query.queryItemValue(u"orderDirection"_s) == u"DESC");
    assert(root->query.queryItemValue(u"countryCode"_s) == u"US");
    assert(root->query.queryItemValue(u"deviceType"_s) == u"BROWSER");
    assert(!root->query.hasQueryItem(u"cursor"_s));

    // No account id is required to list folders or read a public playlist.
    assert(Library::plan(u"playlistFolders"_s, json(R"({"folderId":"root"})"), { {}, u"US"_s, false }).has_value());
    assert(Library::plan(u"playlistItems"_s, json(R"({"id":"night"})"), { {}, u"US"_s, false }).has_value());
    // Owned-listing still needs the signed-in account id.
    assert(!Library::plan(u"ownedPlaylists"_s, {}, { {}, u"US"_s, false }).has_value());

    // Folder id and paging guards.
    assert(!Library::plan(u"playlistFolders"_s, json(R"({"folderId":"../escape"})"), account).has_value());
    assert(!Library::plan(u"playlistFolders"_s, json(R"({"folderId":"root","offset":4})"), account).has_value());
    assert(!Library::plan(u"playlistFolders"_s, json(R"({"folderId":"root","offset":-1,"cursor":"a"})"), account).has_value());

    auto mixed = Library::decode(*root, json(R"({
        "lastModifiedAt":"2026-11-18T13:00:00Z",
        "items":[
            {"itemType":"FOLDER","trn":"trn:folder:mixes","name":"Mix folders","data":{"totalNumberOfItems":2}},
            {"itemType":"PLAYLIST","trn":"trn:playlist:night","addedAt":"2026-11-18T13:00:00Z","data":{"uuid":"night","title":"Night Signals","creator":{"id":13,"name":"Sample account"},"numberOfTracks":1,"numberOfVideos":1}},
            {"itemType":"FOLDER","trn":"trn:folder:mixes","name":"Repeated","data":{}},
            {"itemType":"FOLDER","trn":"trn:folder:../escape","name":"Malformed","data":{}},
            {"itemType":"UNKNOWN","trn":"unsupported","name":"Unknown","data":{}}
        ],
        "totalNumberOfItems":1,
        "cursor":"next/+="
    })"));
    assert(mixed.errorCode.isEmpty());
    auto rows = mixed.data.value(u"items"_s).toArray();
    assert(rows.size() == 2);
    auto folder = rows.at(0).toObject();
    assert(folder.value(u"id"_s) == u"mixes"_s && folder.value(u"itemCount"_s).toInt() == 2);
    auto playlist = rows.at(1).toObject();
    assert(playlist.value(u"id"_s) == u"night"_s);
    assert(playlist.value(u"owned"_s).toBool() && !playlist.value(u"canEdit"_s).toBool());
    assert(playlist.value(u"addedAt"_s) == u"2026-11-18T13:00:00Z"_s);
    assert(mixed.data.value(u"nextOffset"_s).toInt() == 5);
    assert(mixed.data.value(u"nextCursor"_s) == u"next/+="_s);

    auto paged = Library::plan(u"playlistFolders"_s, json(R"({"folderId":"root","offset":5,"cursor":"next/+="})"), account);
    assert(paged.has_value());
    assert(paged->query.queryItemValue(u"cursor"_s, QUrl::FullyDecoded) == u"next/+=");
    auto repeated = Library::decode(*paged, json(R"({"items":[{"itemType":"PLAYLIST","data":{"uuid":"coda","title":"Coda"}}],"cursor":"next/+="})"));
    assert(repeated.data.value(u"items"_s).toArray().size() == 1 && repeated.data.value(u"nextCursor"_s).isUndefined());

    auto nested = Library::plan(u"playlistFolders"_s, json(R"({"folderId":"mixes"})"), account);
    assert(nested.has_value() && nested->query.queryItemValue(u"folderId"_s) == u"mixes");
    // The current folder is dropped as a self-reference; the sibling is kept.
    auto children = Library::decode(*nested, json(R"({"items":[{"itemType":"FOLDER","trn":"trn:folder:focus","name":"Focus","data":{}},{"itemType":"FOLDER","trn":"trn:folder:mixes","name":"Cycle","data":{}}],"cursor":null})"));
    assert(children.data.value(u"items"_s).toArray().size() == 1);
    auto empty = Library::decode(*nested, json(R"({"items":[],"cursor":"stale"})"));
    assert(empty.errorCode.isEmpty() && empty.data.value(u"nextCursor"_s).isUndefined());
    auto malformed = Library::decode(*nested, json(R"({"items":[],"cursor":14})"));
    assert(malformed.errorCode == u"invalidResponse");

    // ---- home / explore (SONE-shaped) ----
    Catalog::AccountContext const catalog_account { {}, u"US"_s };
    auto home = Catalog::plan(u"section"_s, json(R"({"section":"home"})"), catalog_account);
    auto legacy_home = Catalog::plan(u"section"_s, json(R"({"section":"home"})"), catalog_account, Catalog::Stage::Legacy);
    assert(home.has_value() && home->path == u"/v2/home/feed/static");
    assert(legacy_home.has_value() && legacy_home->path == u"/v1/pages/home");

    auto blank = Catalog::decode(*home, json(R"({"items":[]})"));
    assert(blank.has_value() && blank->value(u"rawEmpty"_s).toBool() && blank->value(u"homeVersion"_s) == u"v2"_s);
    auto filtered = Catalog::decode(*home, json(R"({"items":[{"type":"PAGE_LINKS","title":"Unsupported module","items":[]}]})"));
    assert(filtered.has_value() && !filtered->value(u"rawEmpty"_s).toBool() && filtered->value(u"sections"_s).toArray().isEmpty());
    auto next = Catalog::decode(*home, json(R"({"items":[],"page":{"cursor":"next"}})"));
    assert(next.has_value() && !next->value(u"rawEmpty"_s).toBool());
    auto valid = Catalog::decode(*home, json(R"({"items":[{"type":"ALBUM_LIST","title":"New albums","items":[{"id":5,"title":"Sample album"}]}]})"));
    assert(valid.has_value() && valid->value(u"sections"_s).toArray().size() == 1);
    auto v1_empty = Catalog::decode(*legacy_home, json(R"({"rows":[]})"));
    assert(v1_empty.has_value() && v1_empty->value(u"homeVersion"_s) == u"v1"_s && v1_empty->value(u"sections"_s).toArray().isEmpty());
    assert(!Catalog::decode(*home, json(R"({"unrelated":"metadata"})")).has_value());
    assert(!Catalog::plan(u"section"_s, json(R"({"section":"home","flavor":"focus"})"), catalog_account, Catalog::Stage::Legacy).has_value());
    assert(!Catalog::plan(u"section"_s, json(R"({"section":"home","cursor":"cursor"})"), catalog_account, Catalog::Stage::Legacy).has_value());

    std::cout << "Native playlist folders and Home tests passed\n";
    return 0;
}
