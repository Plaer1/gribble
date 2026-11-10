/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/JsonObject.h>
#include <AK/JsonValue.h>
#include <AK/NonnullOwnPtr.h>
#include <AK/NonnullRefPtr.h>
#include <LibDatabase/Database.h>
#include <LibWebView/Export.h>

namespace WebView {

class WEBVIEW_API DashboardStore {
public:
    AK_ALLOC_WITH_KMALLOC;

    struct State {
        JsonObject settings;
        u64 revision { 0 };
    };

    struct UpdateResult {
        bool updated { false };
        u64 revision { 0 };
    };

    static ErrorOr<Database::MigrationOutcome> migrate_schema(Database::Database&, Database::MigrationMode = Database::MigrationMode::Apply);
    static ErrorOr<NonnullOwnPtr<DashboardStore>> create(NonnullRefPtr<Database::Database>);

    ErrorOr<JsonObject> load();
    ErrorOr<State> load_state();
    ErrorOr<u64> current_revision();
    ErrorOr<UpdateResult> save(JsonValue const&, u64 expected_revision);
    ErrorOr<UpdateResult> reset(u64 expected_revision);

    static JsonObject defaults();

private:
    DashboardStore(NonnullRefPtr<Database::Database>, Database::StatementID select_settings, Database::StatementID select_revision, Database::StatementID upsert_settings);

    NonnullRefPtr<Database::Database> m_database;
    Database::StatementID m_select_settings;
    Database::StatementID m_select_revision;
    Database::StatementID m_upsert_settings;
};

}
