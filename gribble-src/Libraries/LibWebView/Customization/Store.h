/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/NonnullOwnPtr.h>
#include <AK/NonnullRefPtr.h>
#include <AK/Optional.h>
#include <AK/Function.h>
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

enum class SummarySortOrder : u8 {
    ExecutionOrder,
    Name,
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
    i64 order_generation { 0 };
    String installation_incarnation;
    i64 mutation_generation { 0 };
    bool has_site_overrides { false };
};

struct WEBVIEW_API InjectionCandidate {
    String id;
    Kind kind;
    String name;
    u32 revision;
    String incarnation;
};

struct WEBVIEW_API SummarySearchPage {
    Vector<Summary> items;
    bool has_more { false };
};

struct WEBVIEW_API SiteFavicon {
    String png_base64;
    bool may_refresh { false };
};

struct WEBVIEW_API Value {
    String key;
    String data;
    u64 revision { 0 };
};

struct WEBVIEW_API ValueMutation {
    String key;
    Optional<String> data;
};

struct WEBVIEW_API RevisionedInstallation {
    Installation installation;
    u32 revision { 0 };
    bool is_active { false };
    // Changes only when the installation row is deleted and recreated, even if ID,
    // revision, and source bytes happen to repeat.
    String installation_incarnation;
    i64 mutation_generation { 0 };
};

struct WEBVIEW_API CompiledStyleArtifact {
    String compiler_identity;
    String source_digest;
    String resolved_variables_digest;
    String css;
};

// The digest is derived from the metadata defaults plus the exact validated stored override
// record. Both the browser manager and Store use this definition so a stale/replayed artifact
// cannot be committed for a different effective variable set.
WEBVIEW_API ErrorOr<String> compiled_style_variables_digest(StringView source, StringView variable_override_record);

struct WEBVIEW_API CachedDependency {
    String url;
    String content_type;
    String body_base64;
};

enum class CachedDependencySnapshotStatus : u8 {
    Ready,
    Missing,
    PreflightRejected,
};

struct WEBVIEW_API CachedDependencySnapshot {
    CachedDependencySnapshotStatus status { CachedDependencySnapshotStatus::Missing };
    Vector<CachedDependency> dependencies {};
};

struct WEBVIEW_API ValueKeyPage {
    Vector<String> keys;
    bool has_more { false };
};

struct WEBVIEW_API OrderMoveResult {
    Optional<i64> order;
    // Zero-based position among active installations of the moved item's kind.
    size_t global_index { 0 };
    Vector<String> affected_installation_ids;
};

class WEBVIEW_API Store {
public:
    AK_ALLOC_WITH_KMALLOC;

    static ErrorOr<Database::MigrationOutcome> migrate_schema(Database::Database&, Database::MigrationMode = Database::MigrationMode::Apply);
    static ErrorOr<NonnullOwnPtr<Store>> create(NonnullRefPtr<Database::Database>);
    ErrorOr<Database::MigrationOutcome> install_bundled_example_once(Installation const&, StringView receipt, ReadonlySpan<StringView> superseded_source_digests = {}, ReadonlySpan<StringView> second_upgrade_digests = {}, ReadonlySpan<StringView> third_upgrade_digests = {});
    ErrorOr<Database::MigrationOutcome> install_bundled_youtube_windowed_userscript_once(Installation const&, ReadonlySpan<StringView> superseded_source_digests = {}, ReadonlySpan<StringView> second_upgrade_digests = {}, ReadonlySpan<StringView> third_upgrade_digests = {});

    ErrorOr<u32> stage_install(Installation const&);
    // Compare the active and staged revisions and stage/return the new pending snapshot in one
    // transaction. This prevents a stale manager from replacing a candidate owned elsewhere.
    ErrorOr<RevisionedInstallation> stage_install_and_read_pending(Installation const&, Optional<u32> expected_active_revision, Optional<u32> expected_pending_revision, Optional<StringView> expected_installation_incarnation, Optional<i64> expected_mutation_generation);
    ErrorOr<Optional<String>> installation_incarnation(StringView installation_id);
    ErrorOr<Optional<i64>> mutation_generation(StringView installation_id);
    // Discards only the exact staged revision. Active revisions and any newer candidate are preserved.
    ErrorOr<bool> discard_staged_installation(StringView installation_id, u32 expected_staged_revision, StringView expected_installation_incarnation, i64 expected_mutation_generation);
    ErrorOr<void> promote_staged(StringView installation_id, u32 expected_staged_revision, Optional<u32> expected_active_revision, StringView expected_installation_incarnation, i64 expected_mutation_generation, bool allow_overwrite_local_edits = false);
    // Promotes one reviewed Script candidate and replaces its complete GM value set
    // atomically. Values are opaque serialized GM data and are quota-checked before SQL writes.
    ErrorOr<void> promote_staged_and_replace_values(StringView installation_id, u32 expected_staged_revision, Optional<u32> expected_active_revision, StringView expected_installation_incarnation, i64 expected_mutation_generation, bool allow_overwrite_local_edits, ReadonlySpan<Value> values);
    // Atomically promotes a Style revision and applies its validated metadata-variable record.
    ErrorOr<void> promote_staged_with_style_variables(StringView installation_id, u32 expected_staged_revision, Optional<u32> expected_active_revision, StringView expected_installation_incarnation, i64 expected_mutation_generation, bool allow_overwrite_local_edits, Optional<StringView> expected_variable_record, StringView replacement_variable_record);
    ErrorOr<void> promote_staged_with_compiled_style(StringView installation_id, u32 expected_staged_revision, Optional<u32> expected_active_revision, StringView expected_installation_incarnation, i64 expected_mutation_generation, bool allow_overwrite_local_edits, Optional<StringView> expected_variable_record, Optional<StringView> replacement_variable_record, CompiledStyleArtifact const&);
    ErrorOr<void> set_active_style_variables_with_compiled_style(StringView installation_id, StringView expected_installation_incarnation, u32 expected_active_revision, i64 expected_mutation_generation, Optional<StringView> expected_variable_record, StringView replacement_variable_record, CompiledStyleArtifact const&);
    ErrorOr<void> store_active_compiled_style_artifact(StringView installation_id, StringView expected_installation_incarnation, u32 expected_active_revision, i64 expected_mutation_generation, Optional<StringView> expected_variable_record, CompiledStyleArtifact const&);
    ErrorOr<void> rollback(StringView installation_id, StringView expected_installation_incarnation, u32 expected_active_revision, i64 expected_mutation_generation);
    ErrorOr<void> rollback_with_compiled_style(StringView installation_id, StringView expected_installation_incarnation, u32 expected_active_revision, i64 expected_mutation_generation, u32 target_revision, Optional<StringView> expected_variable_record, CompiledStyleArtifact const&);
    ErrorOr<void> remove_installation(StringView installation_id, StringView expected_installation_incarnation, u32 expected_active_revision, i64 expected_mutation_generation);
    ErrorOr<i64> set_enabled(StringView installation_id, StringView expected_installation_incarnation, u32 expected_active_revision, i64 expected_mutation_generation, bool);
    ErrorOr<Vector<String>> disabled_sites(StringView installation_id);
    ErrorOr<Vector<String>> installations_with_site_overrides(ReadonlySpan<String> installation_ids);
    ErrorOr<bool> is_site_disabled(StringView installation_id, StringView host);
    ErrorOr<void> set_site_disabled(StringView installation_id, StringView host, bool disabled);
    ErrorOr<OrderMoveResult> move_installation(StringView installation_id, u32 expected_active_revision, i64 expected_order, i64 expected_order_generation, bool toward_start);

    ErrorOr<Vector<InjectionCandidate>> injection_candidates();
    ErrorOr<Vector<Summary>> list_installations(size_t offset, size_t limit);
    // Literal, ASCII-case-insensitive name search. Query text is always bound as data and
    // summaries deliberately omit source and user values.
    ErrorOr<Vector<Summary>> search_installations(StringView query, Optional<Kind> kind, size_t offset, size_t limit);
    ErrorOr<SummarySearchPage> search_installations_page(StringView query, Optional<Kind> kind, size_t offset, size_t limit, Optional<bool> enabled = {}, Optional<bool> has_site_overrides = {}, SummarySortOrder sort_order = SummarySortOrder::ExecutionOrder);
    static constexpr size_t maximum_site_favicon_png_bytes = 12 * KiB;
    ErrorOr<SiteFavicon> site_favicon(Summary const&, String const& site);
    ErrorOr<void> cache_site_favicon(String const& site, String const& png_base64);
    ErrorOr<Optional<RevisionedInstallation>> active_revisioned_installation(StringView installation_id);
    ErrorOr<Optional<RevisionedInstallation>> pending_installation(StringView installation_id);
    ErrorOr<Optional<RevisionedInstallation>> revisioned_installation(StringView installation_id, u32 revision);
    ErrorOr<Optional<RevisionedInstallation>> previous_revisioned_installation(StringView installation_id, u32 before_revision);
    ErrorOr<Optional<Installation>> active_installation(StringView installation_id);
    ErrorOr<Optional<Installation>> export_installation(StringView installation_id);

    static constexpr size_t maximum_value_page_size = 100;
    static constexpr size_t maximum_value_mutation_count = 1024;

    ErrorOr<void> set_value(StringView installation_id, StringView key, StringView data);
    // Applies a bounded set/delete batch in one transaction and returns only keys whose stored
    // value changed. A missing data field means delete.
    ErrorOr<Vector<String>> apply_value_mutations(StringView installation_id, ReadonlySpan<ValueMutation>);
    ErrorOr<void> set_value_for_active_style(StringView installation_id, StringView expected_installation_incarnation, u32 expected_active_revision, i64 expected_mutation_generation, StringView key, StringView data);
    ErrorOr<Optional<Value>> get_value(StringView installation_id, StringView key);
    ErrorOr<Optional<String>> compiled_style_css(StringView installation_id, StringView incarnation, u32 revision, StringView compiler_identity, StringView source_digest, StringView resolved_variables_digest);
    ErrorOr<ValueKeyPage> list_value_keys(StringView installation_id, size_t offset, size_t limit);
    ErrorOr<void> remove_value(StringView installation_id, StringView key);
    ErrorOr<void> remove_value_for_active_script(StringView installation_id, u32 expected_active_revision, StringView key);
    // All values of one installation in key order, failing if their encoded size exceeds the budget.
    ErrorOr<Vector<Value>> values_for_snapshot(StringView installation_id, size_t maximum_total_bytes);

    // Fetched @require/@resource bodies keyed by their declared URL. Bodies are stored independently
    // from source revisions so failed update fetches never replace the working revision's source.
    ErrorOr<void> set_cached_dependency(StringView url, StringView content_type, ReadonlyBytes body);
    ErrorOr<Optional<CachedDependency>> cached_dependency(StringView url);
    ErrorOr<Optional<size_t>> cached_dependency_body_base64_size(StringView url);
    // Holds one SQLite transaction across length preflight and accepted body reads. The callback
    // must be synchronous/pure with respect to this Store and must not perform nested DB access.
    ErrorOr<CachedDependencySnapshot> cached_dependencies_for_snapshot(ReadonlySpan<String> urls, Function<ErrorOr<bool>(ReadonlySpan<size_t>)> preflight);

    // Validates an in-memory structured bundle and writes its installation rows to staging.
    // No filesystem paths are accepted or resolved by this store.
    ErrorOr<void> stage_import(Vector<Installation> const&);

private:
    explicit Store(NonnullRefPtr<Database::Database>);
    ErrorOr<Optional<RevisionedInstallation>> revisioned_installation(StringView installation_id, bool pending);
    ErrorOr<void> promote_staged_with_style_variables_impl(StringView installation_id, u32 expected_staged_revision, Optional<u32> expected_active_revision, StringView expected_installation_incarnation, i64 expected_mutation_generation, bool allow_overwrite_local_edits, Optional<StringView> expected_variable_record, Optional<StringView> replacement_variable_record, CompiledStyleArtifact const*);

    NonnullRefPtr<Database::Database> m_database;
    Optional<Database::StatementID> m_read_site_favicon;
    Optional<Database::StatementID> m_cache_site_favicon;
};

}
