/*
 * Copyright (c) 2026, the Gribble developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <QJsonObject>
#include <QUrlQuery>
#include <functional>
#include <optional>

namespace Ladybird::TidalCatalog {

struct RequestPlan {
    QString path;
    QUrlQuery query;
    QString sectionId;
    QString title;
    QString itemKind;
    bool requiresRecommendations { false };
};

// The account token, scopes and market come from the native provider. User input
// never supplies a network host, endpoint, account ID or market override.
[[nodiscard]] std::optional<RequestPlan> plan(QString const& section, QJsonObject const& args, bool collectionRead, bool recommendationsRead, QString const& authenticatedMarket = {});
[[nodiscard]] QJsonObject fallback(QString const& section);

// The native provider may supply its existing compound-document item decoder to
// keep optional fields such as artwork consistent with ordinary search results.
using ItemDecoder = std::function<QJsonObject(QJsonObject const& linkage)>;
[[nodiscard]] std::optional<QJsonObject> decode(RequestPlan const&, QJsonObject const& document, ItemDecoder const& = {});

}