/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/NonnullOwnPtr.h>
#include <AK/NonnullRefPtr.h>
#include <AK/Optional.h>
#include <AK/String.h>
#include <AK/Vector.h>
#include <AK/kmalloc.h>
#include <LibDatabase/Database.h>
#include <LibWebView/Export.h>

namespace WebView::Customization {

enum class Kind : u8 {
    Script,
    Style,
};

struct WEBVIEW_API Installation {
    String id;
    Kind kind { Kind::Script };
    String name;
    String version;
    String source;
    String provenance_json { "{}"_string };
    Vector<String> grants;
    Vector<String> dependencies;
    i64 order { 0 };
    bool enabled { true };
    bool has_local_edits { false };
};

struct WEBVIEW_API Summary {
    String id;
    Kind kind { Kind::Script };
    String name;
    String version;
    i64 order { 0 };
    bool enabled { false };
    bool has_local_edits { false };
    u32 active_revision { 0 };
};

struct WEBVIEW_API Value {
    String key;
    String data;
    u64 revision { 0 };
};

struct WEBVIEW_API RevisionedInstallation {
    Installation installation;
    u32 revision { 0 };
    bool is_active { false };
};

struct WEBVIEW_API ValueKeyPage {
    Vector<String> keys;
    bool has_more { false };
};

class WEBVIEW_API Store {
public:
    AK_ALLOC_WITH_KMALLOC;

    static ErrorOr<Database::MigrationOutcome> migrate_schema(Database::Database&, Database::MigrationMode = Database::MigrationMode::Apply);
    static ErrorOr<NonnullOwnPtr<Store>> create(NonnullRefPtr<Database::Database>);

    ErrorOr<u32> stage_install(Installation const&);
    ErrorOr<void> promote_staged(StringView installation_id, u32 expected_staged_revision, Optional<u32> expected_active_revision, bool allow_overwrite_local_edits = false);
    ErrorOr<void> rollback(StringView installation_id);
    ErrorOr<void> remove_installation(StringView installation_id);
    ErrorOr<void> set_enabled(StringView installation_id, bool);

    ErrorOr<Vector<Summary>> list_installations(size_t offset, size_t limit);
    ErrorOr<Optional<RevisionedInstallation>> active_revisioned_installation(StringView installation_id);
    ErrorOr<Optional<RevisionedInstallation>> pending_installation(StringView installation_id);
    ErrorOr<Optional<Installation>> active_installation(StringView installation_id);
    ErrorOr<Optional<Installation>> export_installation(StringView installation_id);

    static constexpr size_t maximum_value_page_size = 100;

    ErrorOr<void> set_value(StringView installation_id, StringView key, StringView data);
    ErrorOr<Optional<Value>> get_value(StringView installation_id, StringView key);
    ErrorOr<ValueKeyPage> list_value_keys(StringView installation_id, size_t offset, size_t limit);
    ErrorOr<void> remove_value(StringView installation_id, StringView key);

    // Validates an in-memory structured bundle and writes its installation rows to staging.
    // No filesystem paths are accepted or resolved by this store.
    ErrorOr<void> stage_import(Vector<Installation> const&);

private:
    explicit Store(NonnullRefPtr<Database::Database>);
    ErrorOr<Optional<RevisionedInstallation>> revisioned_installation(StringView installation_id, bool pending);

    NonnullRefPtr<Database::Database> m_database;
};

}
