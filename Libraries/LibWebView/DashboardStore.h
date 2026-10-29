/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/NonnullOwnPtr.h>
#include <AK/NonnullRefPtr.h>
#include <AK/JsonObject.h>
#include <AK/JsonValue.h>
#include <LibDatabase/Database.h>
#include <LibWebView/Export.h>

namespace WebView {

class WEBVIEW_API DashboardStore {
public:
    AK_ALLOC_WITH_KMALLOC;

    static ErrorOr<Database::MigrationOutcome> migrate_schema(Database::Database&, Database::MigrationMode = Database::MigrationMode::Apply);
    static ErrorOr<NonnullOwnPtr<DashboardStore>> create(NonnullRefPtr<Database::Database>);

    ErrorOr<JsonObject> load();
    ErrorOr<void> save(JsonValue const&);
    ErrorOr<void> reset();

    static JsonObject defaults();

private:
    DashboardStore(NonnullRefPtr<Database::Database>, Database::StatementID select_settings, Database::StatementID upsert_settings, Database::StatementID delete_settings);

    NonnullRefPtr<Database::Database> m_database;
    Database::StatementID m_select_settings;
    Database::StatementID m_upsert_settings;
    Database::StatementID m_delete_settings;
};

}
