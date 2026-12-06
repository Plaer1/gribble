/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/HashMap.h>
#include <AK/NonnullOwnPtr.h>
#include <AK/NonnullRefPtr.h>
#include <AK/Optional.h>
#include <AK/String.h>
#include <AK/Vector.h>
#include <AK/Weakable.h>
#include <AK/kmalloc.h>
#include <LibDatabase/Database.h>
#include <LibURL/URL.h>
#include <LibWebView/BrowsingSession.h>
#include <LibWebView/Customization/Store.h>

namespace WebView::Customization {

class Runtime;

struct WEBVIEW_API ManagerDiagnostic {
    String code;
    String message;
    size_t line { 0 };
    bool is_error { false };
};

struct WEBVIEW_API SourcePreview {
    struct Resource {
        String name;
        String url;
        size_t line { 0 };
    };

    Kind kind { Kind::Script };
    String name;
    String version;
    String description;
    Vector<String> requested_grants;
    Vector<String> dependencies;
    Vector<Resource> resources;
    size_t total_resources { 0 };
    Vector<String> unknown_metadata;
    Vector<String> variables;
    Vector<ManagerDiagnostic> diagnostics;
    bool has_errors { false };
    bool valid { false };
};

struct WEBVIEW_API UserStyleSectionPreview {
    struct Section {
        size_t index { 0 };
        size_t start_line { 0 };
        size_t end_line { 0 };
        bool matches { false };
        String scope;
    };

    static constexpr size_t maximum_page_size = 50;
    size_t matching_ranges { 0 };
    size_t total_ranges { 0 };
    size_t offset { 0 };
    bool has_more { false };
    Vector<Section> sections;
};

struct WEBVIEW_API StagedReview {
    String review_key;
    String installation_id;
    String installation_incarnation;
    u32 candidate_revision { 0 };
    Optional<u32> active_revision;
    i64 mutation_generation { 0 };
    SourcePreview preview;
    Vector<String> added_grants;
    bool overwrites_local_edits { false };
};

// Browser-owned manager state for a single persistent profile or ephemeral session.
// It never evaluates installed source or fetches dependencies.
class WEBVIEW_API Manager : public Weakable<Manager> {
public:
    AK_ALLOC_WITH_KMALLOC;

    static constexpr size_t maximum_source_bytes = 2 * 1024 * 1024;
    static constexpr size_t maximum_review_keys = 16;
    static constexpr size_t maximum_diagnostics = 64;

    static constexpr StringView style_variables_value_key = "usercss.variables"sv;

    static ErrorOr<NonnullOwnPtr<Manager>> create(NonnullRefPtr<Database::Database>);
    ErrorOr<void> install_bundled_comic_clank_style_once(StringView);
    ErrorOr<void> install_bundled_github_repository_file_list_userscript_once(StringView);
    ErrorOr<void> install_bundled_youtube_windowed_userscript_once(StringView source);
    ~Manager();

    Store& store() { return *m_store; }
    // Browser-side execution state (capability tokens, GM brokers, style broadcast). Created on first
    // use by a page of the owning session; never shared across profiles or sessions.
    Runtime& runtime(BrowsingSession&);
    Runtime* runtime_if_exists() { return m_runtime.ptr(); }

    // Current UserCSS variable overrides as a JSON object of name -> value (empty object if none).
    ErrorOr<String> style_variable_overrides(StringView installation_id);
    ErrorOr<void> set_style_variable_overrides(StringView installation_id, StringView expected_installation_incarnation, u32 expected_active_revision, i64 expected_mutation_generation, StringView json_object);

    ErrorOr<Vector<Summary>> list(size_t offset, size_t limit);
    ErrorOr<Vector<Summary>> list(StringView query, Optional<Kind> kind, size_t offset, size_t limit);
    ErrorOr<SummarySearchPage> list_page(StringView query, Optional<Kind> kind, size_t offset, size_t limit, Optional<bool> enabled = {}, Optional<bool> has_site_overrides = {}, SummarySortOrder sort_order = SummarySortOrder::ExecutionOrder);
    ErrorOr<Optional<RevisionedInstallation>> active(StringView installation_id);
    // Advisory metadata-only match preview. This does not predict runtime execution or destination policy.
    ErrorOr<bool> preview_script_match(StringView installation_id, StringView expected_installation_incarnation, u32 expected_active_revision, URL::URL const&, bool is_subframe);
    // Advisory section-selection preview. This does not validate stylesheet resources or predict application.
    ErrorOr<UserStyleSectionPreview> preview_user_style_sections(StringView installation_id, StringView expected_installation_incarnation, u32 expected_active_revision, URL::URL const&, size_t offset = 0);

    ErrorOr<SourcePreview> preview_source(Kind, StringView source);
    ErrorOr<StagedReview> stage_source(Optional<StringView> existing_installation_id, Kind, String source, bool is_local_edit = false, i64 order = 0, bool enabled = true, Optional<URL::URL> install_url = {}, Optional<StringView> expected_installation_incarnation = {}, Optional<i64> expected_mutation_generation = {});
    ErrorOr<StagedReview> stage_import(Installation const&);
    ErrorOr<void> promote(StringView review_key, ReadonlySpan<String> acknowledged_added_grants, bool allow_overwrite_local_edits);
    ErrorOr<void> promote_and_restore_values(StringView review_key, ReadonlySpan<String> acknowledged_added_grants, bool allow_overwrite_local_edits, ReadonlySpan<Value> values);
    using AsyncMutationCompletion = Function<void(ErrorOr<void>)>;
    ErrorOr<void> promote_with_compilation(StringView review_key, ReadonlySpan<String> acknowledged_added_grants, bool allow_overwrite_local_edits, Optional<ReadonlySpan<Value>> values, Optional<String> replacement_style_variable_record, u64 session_id, AsyncMutationCompletion);
    ErrorOr<void> compile_active_style_variables(StringView installation_id, StringView expected_installation_incarnation, u32 expected_active_revision, i64 expected_mutation_generation, String replacement_variable_record, u64 session_id, AsyncMutationCompletion);
    ErrorOr<void> recompile_active_style(StringView installation_id, StringView expected_installation_incarnation, u32 expected_active_revision, i64 expected_mutation_generation, u64 session_id, AsyncMutationCompletion);
    ErrorOr<void> rollback_with_compilation(StringView installation_id, StringView expected_installation_incarnation, u32 expected_active_revision, i64 expected_mutation_generation, u64 session_id, AsyncMutationCompletion);
    ErrorOr<void> cancel_review(StringView review_key, u64 owning_session_id = 0);

    ErrorOr<i64> set_enabled(StringView installation_id, StringView expected_installation_incarnation, u32 expected_active_revision, i64 expected_mutation_generation, bool enabled);
    ErrorOr<Vector<String>> disabled_sites(StringView installation_id);
    ErrorOr<Vector<String>> installations_with_site_overrides(ReadonlySpan<String> installation_ids);
    ErrorOr<bool> is_site_disabled(StringView installation_id, URL::URL const&);
    ErrorOr<void> set_site_disabled(StringView installation_id, URL::URL const&, bool disabled);
    ErrorOr<OrderMoveResult> move(StringView installation_id, u32 expected_active_revision, i64 expected_order, i64 expected_order_generation, bool toward_start);
    ErrorOr<void> rollback(StringView installation_id, StringView expected_installation_incarnation, u32 expected_active_revision, i64 expected_mutation_generation);
    ErrorOr<void> remove(StringView installation_id, StringView expected_installation_incarnation, u32 expected_active_revision, i64 expected_mutation_generation, u64 owning_session_id = 0);

private:
    struct PendingReview {
        String installation_id;
        u32 candidate_revision { 0 };
        Optional<u32> active_revision;
        String installation_incarnation;
        i64 mutation_generation { 0 };
        String candidate_digest;
        Optional<String> active_digest;
        Vector<String> added_grants;
        bool active_has_local_edits { false };
        // Revoked reviews remain addressable until exact candidate cleanup succeeds, so a
        // transient Store failure can be retried without making the candidate promotable.
        bool revoked { false };
    };

    explicit Manager(NonnullOwnPtr<Store>);

    ErrorOr<StagedReview> stage_derived(Installation, SourcePreview, Optional<StringView> expected_installation_incarnation = {}, Optional<i64> expected_mutation_generation = {});
    ErrorOr<void> promote_impl(StringView review_key, ReadonlySpan<String> acknowledged_added_grants, bool allow_overwrite_local_edits, Optional<ReadonlySpan<Value>> values, Optional<String> replacement_style_variable_record = {});
    ErrorOr<Installation> derive_installation(Optional<StringView> existing_installation_id, Kind, String source, bool is_local_edit, i64 order, bool enabled, SourcePreview&);
    void invalidate_reviews(StringView installation_id);
    void notify_changed(StringView installation_id);
    static ErrorOr<String> digest(RevisionedInstallation const&);

    NonnullOwnPtr<Store> m_store;
    HashMap<String, PendingReview> m_reviews;
    OwnPtr<Runtime> m_runtime;
};

}
