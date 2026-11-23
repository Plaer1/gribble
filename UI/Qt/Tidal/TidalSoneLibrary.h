/*
 * Copyright (c) 2026, the Gribble developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <QByteArray>
#include <QJsonObject>
#include <QUrlQuery>
#include <optional>

namespace Ladybird::TidalSoneLibrary {

enum class Host { ApiV1, ApiV2, OpenApiV2 };
enum class Stage {
    ListFolders,
    ListOwned,
    ListFavorites,
    ListPlaylist,
    LoadPageVersion,
    CheckPageVersion,
    LoadWriteVersion,
    VerifyRemovePosition,
    CheckRemoveVersion,
    Write,
};

struct AccountContext {
    QString userId;
    QString countryCode;
    bool editablePlaylist { false };
};

struct RequestPlan {
    Host host { Host::ApiV1 };
    QString path;
    QUrlQuery query;
    QByteArray method { "GET" };
    QByteArray body;
    QByteArray ifNoneMatch;
    QString mutationKey;

    Stage stage { Stage::ListOwned };
    AccountContext account;
    QString operation;
    QString kind;
    QString id;
    QString trackId;
    QString entryId;
    int offset { 0 };
    int limit { 50 };
    QByteArray version;
    QJsonObject pendingPage;
};

struct Result {
    std::optional<RequestPlan> next;
    QJsonObject data;
    QString errorCode;
    QString errorMessage;
};

[[nodiscard]] bool handles(QString const& operation);
[[nodiscard]] std::optional<RequestPlan> plan(QString const& operation, QJsonObject const& args, AccountContext const&);
// Non-success HTTP responses are handled by the native transport. A pending
// continuation must not be issued after that path or a canceled request.
[[nodiscard]] Result decode(RequestPlan const&, QJsonObject const&, QByteArray const& etag = {});

}
