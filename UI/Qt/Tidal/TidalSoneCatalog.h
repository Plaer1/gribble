/*
 * Copyright (c) 2026, the Gribble developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <QJsonObject>
#include <QUrlQuery>
#include <optional>

namespace Ladybird::TidalSoneCatalog {

enum class Host { ApiV1, ApiV2, OpenApiV2 };
enum class Stage { Primary, Legacy, Items };
enum class Response { Search, Detail, Items, Artwork, Page, Feed };

struct AccountContext {
    QString userId;
    QString countryCode;
};

struct RequestPlan {
    Host host;
    QString path;
    QUrlQuery query;
    Response response;
    QString kind;
    QString section;
    int offset { 0 };
    QString resourceId;
};

// Requests contain no credentials and only describe fixed, catalog-specific GETs.
[[nodiscard]] std::optional<RequestPlan> plan(QString const& operation, QJsonObject const& arguments, AccountContext const&, Stage = Stage::Primary);
[[nodiscard]] std::optional<QJsonObject> decode(RequestPlan const&, QJsonObject const& document);

}