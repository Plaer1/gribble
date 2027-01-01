/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/ByteString.h>
#include <AK/ByteBuffer.h>
#include <AK/Function.h>
#include <AK/HashTable.h>
#include <AK/HashMap.h>
#include <AK/JsonValue.h>
#include <AK/NonnullRefPtr.h>
#include <AK/Optional.h>
#include <AK/OwnPtr.h>
#include <AK/RefPtr.h>
#include <AK/String.h>
#include <AK/Vector.h>
#include <AK/WeakPtr.h>
#include <AK/kmalloc.h>
#include <LibURL/URL.h>
#include <LibWebCommon/Customization/DocumentScriptDescriptors.h>
#include <LibWebCommon/HTML/CrossProcessId.h>
#include <LibWebCommon/Page/PageId.h>
#include <LibWebView/BrowsingSession.h>
#include <LibWebView/Customization/DocumentScriptSnapshotIssueReport.h>
#include <LibWebView/Customization/ExecutionRegistry.h>
#include <LibWebView/Customization/Store.h>
#include <LibWebView/Export.h>
#include <LibWebView/Forward.h>
#include <LibWebView/SessionIds.h>

namespace WebView::Customization {

class Manager;
class NetworkFetch;
struct CustomizationRuntimeTestPeer;

struct WEBVIEW_API CurrentDocumentScriptActivity {
    String installation_id;
    String installation_incarnation;
    u32 revision { 0 };
    URL::URL document_url;
    String state;
};

struct WEBVIEW_API CurrentDocumentStyleActivity {
    String installation_id;
    String installation_incarnation;
    u32 revision { 0 };
    URL::URL document_url;
};

struct WEBVIEW_API SiteCustomizationActivitySnapshot {
    u64 revision { 0 };
    bool script_activity_known { false };
    bool style_activity_known { false };
    bool complete { true };
    Vector<CurrentDocumentScriptActivity> scripts;
    Vector<CurrentDocumentStyleActivity> styles;
};

struct WEBVIEW_API DocumentScriptSnapshotPayload {
    String descriptors_json;
    ByteBuffer stored_values;
    Vector<Web::Customization::WireDocumentScriptSnapshotIssue> issues;
};

struct WEBVIEW_API DocumentScriptExecutionDiagnostic {
    String installation_id;
    String display_name;
    u32 revision { 0 };
    String stage;
    String code;
};

struct WEBVIEW_API DependencySnapshotEntrySize {
    size_t encoded_body_bytes { 0 };
    size_t url_bytes { 0 };
    size_t resource_name_bytes { 0 };
    bool is_resource { false };
};

// Returns an overflow-safe conservative JSON size estimate for one script's dependency
// material plus metadata, or an error when it exceeds the per-script GM payload limit.
WEBVIEW_API ErrorOr<size_t> estimate_dependency_snapshot_payload_size(ReadonlySpan<DependencySnapshotEntrySize>, size_t metadata_bytes);

WEBVIEW_API Vector<Capability> capabilities_for_grants(ReadonlySpan<String> grants);
WEBVIEW_API bool connect_allows(ReadonlySpan<String> connects, URL::URL const& target, Optional<URL::URL> const& self_url);
// The renderer supplies only this canonical MIME value; clipboard formats are not extensible
// from userscript input.
WEBVIEW_API Optional<StringView> user_script_clipboard_mime_type(StringView);
// A top-level navigation to a .user.js/.user.css URL opens the manager's install review instead.
WEBVIEW_API Optional<URL::URL> install_page_for_navigation(URL::URL const&);

struct WEBVIEW_API MenuCommandInfo {
    String token;
    String installation_id;
    String script_name;
    String command_id;
    String name;
    String page_url;
    String page_title;
};

struct WEBVIEW_API MenuCommandDisplayBudget {
    static constexpr size_t maximum_rows = 512;
    static constexpr size_t maximum_label_bytes = 64 * 1024;

    bool try_add(size_t label_bytes);
    static String bounded_script_name(StringView);
    size_t row_count() const { return m_row_count; }
    size_t retained_label_bytes() const { return m_retained_label_bytes; }
    size_t omitted_count() const { return m_omitted_count; }

private:
    size_t m_row_count { 0 };
    size_t m_retained_label_bytes { 0 };
    size_t m_omitted_count { 0 };
};

struct WEBVIEW_API UpdateCheckResult {
    bool has_update { false };
    String installed_version;
    // Baseline read before the asynchronous update-source request. The caller must compare
    // both values with the current installation before staging the returned source.
    u32 installed_revision { 0 };
    String installed_source_digest;
    String installed_incarnation;
    i64 installed_mutation_generation { 0 };
    String remote_version;
    Optional<String> source;
    String source_url;
};

struct WEBVIEW_API DependencyFetchSummary {
    size_t downloaded_count { 0 };
    size_t reused_cached_count { 0 };
};

struct WEBVIEW_API StyleVariableInfo {
    String name;
    String label;
    String type;
    String default_value;
    String current_value;
    Vector<String> option_names;
    Vector<String> option_labels;
    Optional<double> minimum;
    Optional<double> maximum;
    Optional<double> step;
    Optional<String> unit;
};

// Browser-owned execution state for one Customization::Manager (one profile or private session).
// It issues per-document capability tokens, brokers every GM operation a renderer forwards, and
// pushes user style sets to the session's pages. Renderer-supplied data never selects the profile,
// installation or grants: those come from the token the browser issued with the document snapshot.
class WEBVIEW_API Runtime {
    AK_MAKE_NONCOPYABLE(Runtime);
    AK_MAKE_NONMOVABLE(Runtime);

public:
    AK_ALLOC_WITH_KMALLOC;

    static constexpr size_t maximum_xhr_response_bytes = 16 * 1024 * 1024;
    static constexpr size_t maximum_concurrent_xhrs = 64;
    static constexpr size_t maximum_menu_commands_per_token = 64;
    static constexpr size_t maximum_open_tab_handles_per_token = 32;
    static constexpr size_t maximum_open_tab_handles = 1024;
    static constexpr size_t maximum_tab_storage_entry_bytes = 256 * 1024;
    // IPC wraps the tab object in JSON and escapes its contents a second time.
    static constexpr size_t maximum_tab_storage_request_bytes = maximum_tab_storage_entry_bytes * 8 + 4096;
    static constexpr size_t maximum_tab_storage_total_bytes = 4 * 1024 * 1024;
    static constexpr size_t maximum_tab_storage_entries = 1024;
    static constexpr size_t maximum_gm_request_payload_bytes = 16 * 1024 * 1024;
    static constexpr size_t maximum_script_gm_payload_bytes = 8 * 1024 * 1024;
    static constexpr size_t maximum_document_gm_payload_estimate_bytes = 16 * 1024 * 1024;
    static constexpr size_t maximum_redirects = 10;

    Runtime(Manager&, BrowsingSession&);
    ~Runtime();

    // Builds the serialized descriptor snapshot for one document population and issues GM tokens
    // bound to the hosting page's renderer and the navigable. Earlier tokens for the navigable are revoked.
    DocumentScriptSnapshotPayload document_script_snapshot(WebContentPage& host, Web::HTML::CrossProcessId navigable_id, Utf16String const& navigation_id, Optional<Web::HTML::CrossProcessId> document_id, Optional<URL::URL> const& destination_url = {}, bool destination_document_available = true, bool destination_is_browser_owned = false);
    void report_document_script_snapshot_issues(WebContentPage&, Web::HTML::CrossProcessId navigable_id, Utf16String const& navigation_id, Web::HTML::CrossProcessId document_id, StringView encoded_issues);
    void report_document_script_execution_diagnostics(WebContentPage&, Web::HTML::CrossProcessId navigable_id, Utf16String const& navigation_id, Web::HTML::CrossProcessId document_id, StringView encoded_diagnostics);
    void report_document_user_style_activity(WebContentPage&, Web::HTML::CrossProcessId navigable_id, Utf16String const& navigation_id, Web::HTML::CrossProcessId document_id, StringView encoded_activity);
    Vector<DocumentScriptExecutionDiagnostic> document_script_execution_diagnostics() const;
    SiteCustomizationActivitySnapshot site_activity_for_view(u64 view_id) const;
    void navigation_started_for_site_activity(u64 view_id);
    void publish_site_activity_for_view(u64 view_id);
    void publish_site_activity_for_session();
    void navigation_population_failed(WebContentPage&, Web::HTML::CrossProcessId navigable_id, Utf16String const& navigation_id);
    void web_content_client_disconnected(WebContentClient&);
    Vector<Web::Customization::WireDocumentScriptSnapshotIssue> const& document_script_snapshot_issues() const { return m_document_script_snapshot_issues; }
    void document_did_commit(Web::HTML::CrossProcessId navigable_id, Web::HTML::CrossProcessId displaced_document_id);

    void handle_gm_request(WebContentPage&, String const& token, u64 request_id, String const& operation, String const& payload);
    ErrorOr<void> remove_value_from_manager(StringView installation_id, u32 expected_revision, StringView key);
    ErrorOr<void> promote_staged_and_replace_values(StringView installation_id, u32 expected_staged_revision, Optional<u32> expected_active_revision, StringView expected_installation_incarnation, i64 expected_mutation_generation, bool allow_overwrite_local_edits, ReadonlySpan<Value> values);

    // Called by Manager after promote/enable/disable/rollback/remove/variable changes.
    void installation_changed(StringView installation_id);
    void site_override_changed(StringView installation_id, URL::URL const& url, bool disabled);
    void customization_site_settings_changed();

    Vector<MenuCommandInfo> menu_commands();
    Vector<MenuCommandInfo> menu_commands_for_page(WebContentPage const&, size_t* omitted_count = nullptr);
    ErrorOr<void> invoke_menu_command(StringView token, StringView command_id);

    using DependencyCompletion = Function<void(ErrorOr<DependencyFetchSummary>)>;
    // Fetches missing @require/@resource bodies declared by userscript source into the dependency cache.
    void fetch_dependencies(String source, bool refresh, DependencyCompletion);
    ErrorOr<Vector<String>> missing_dependencies(StringView source);

    void check_for_update(StringView installation_id, Function<void(ErrorOr<UpdateCheckResult>)>);
    static String source_digest(StringView);

    ErrorOr<Vector<StyleVariableInfo>> style_variables(StringView installation_id);

    // Encoded set of enabled, policy-checked user styles ({"version":1,"styles":[...]}).
    String user_style_set();
    Vector<String> const& style_set_issues() const { return m_style_set_issues; }
    void broadcast_user_styles_if_changed();

    IsPrivate is_private() const { return m_is_private; }
    void forget_logical_tab_identity(LogicalTabIdentity const&);

private:
    friend struct CustomizationRuntimeTestPeer;
    String user_style_set(ErrorOr<Vector<InjectionCandidate>> const&);

    struct PreparedScript;
    RefPtr<PreparedScript> prepare_script(RevisionedInstallation const&);
    HashMap<String, NonnullRefPtr<PreparedScript>> m_prepared_scripts;

    struct TokenRecord {
        String installation_id;
        String script_name;
        u32 revision { 0 };
        String installation_incarnation;
        // Present only when the snapshot was bound to a verified browser-owned one-hop response.
        // This is the canonical host used by the session's site-exclusion store.
        Optional<String> authenticated_document_host;
        // Non-capability identifier used only to suppress this world’s own value broadcasts.
        String value_change_origin_id;
        NonnullRefPtr<ExecutionOwner> owner;
        NonnullRefPtr<WebContentPage> page;
        Web::HTML::CrossProcessId navigable_id;
        Utf16String navigation_id;
        ExecutionContext context;
        CapabilityToken token;
        Vector<String> grants;
        Vector<String> connects;
        struct MenuCommand {
            String id;
            String name;
        };
        Vector<MenuCommand> menu_commands;
    };

    struct NavigableKey {
        NonnullRefPtr<ExecutionOwner> owner;
        Web::HTML::CrossProcessId navigable_id;
        Optional<Web::HTML::CrossProcessId> document_id;
    };

    struct XhrRequest;
    struct DownloadRequest;
    struct OpenTabHandle {
        String token;
        u64 handle_id { 0 };
        u64 target_view_id { 0 };
        u64 close_listener_id { 0 };
        NonnullRefPtr<WebContentPage> opener_page;
    };
    struct TabStorageEntry {
        struct Identity {
            enum class Kind : u8 {
                LogicalTab,
                UntrackedView,
            };

            Kind kind { Kind::UntrackedView };
            LogicalTabIdentity logical_tab {};
            u64 view_id { 0 };

            bool operator==(Identity const&) const = default;
        };

        Identity identity;
        String installation_id;
        String serialized_tab;
    };
    class DownloadWatcher;

    ExecutionOwner& owner_for(WebContentClient const&);
    void revoke_navigable(WebContentClient const&, Web::HTML::CrossProcessId navigable_id);
    void revoke_token(String const& token_hex);
    bool is_context_current(ExecutionContext const&) const;
    bool is_token_current(StringView token_hex);
    void prune_registry_if_needed();
    void for_each_session_page(Function<void(WebContentPage&)> const&);
    void send_response(WebContentPage&, String const& token, u64 request_id, ErrorOr<JsonValue>);
    String installation_incarnation(StringView installation_id);
    void start_xhr_hop(NonnullRefPtr<XhrRequest>);
    void finish_xhr(XhrRequest&, StringView event, Optional<String> error);
    void download_finished(u64 download_id, bool succeeded, Optional<String> error);
    void opened_tab_closed(u64 view_id);
    void discard_open_tab_handles(StringView token_hex);
    Optional<TabStorageEntry::Identity> tab_storage_identity(ViewImplementation const&) const;
    Optional<i64> tab_storage_numeric_id(ViewImplementation const&) const;
    void clear_tab_storage_for_untracked_view(u64 view_id);
    void clear_tab_storage_for_installation(StringView installation_id);
    void ensure_tab_storage_close_listener(WebContentPage&);
    void clear_execution_statuses_for_view(u64 view_id);
    void ensure_execution_status_close_listener(WebContentPage&);

    Manager& m_manager;
    WeakPtr<BrowsingSession> m_session;
    IsPrivate m_is_private { IsPrivate::No };
    ExecutionRegistry m_registry;
    HashMap<u64, NonnullRefPtr<ExecutionOwner>> m_owners;
    HashMap<String, TokenRecord> m_tokens;
    HashMap<String, String> m_installation_incarnations;
    HashTable<String> m_value_restore_barriers;
    Vector<NavigableKey> m_navigable_order;
    struct SnapshotStatus {
        Web::PageId page_id;
        u64 view_id { 0 };
        Web::HTML::CrossProcessId navigable_id;
        Utf16String navigation_id;
        Web::HTML::CrossProcessId document_id;
        Vector<String> expected_installation_ids {};
        Vector<u32> expected_revisions {};
        Vector<Web::Customization::WireDocumentScriptSnapshotIssue> issues;
    };
    Vector<SnapshotStatus> m_document_script_snapshot_statuses;
    Vector<Web::Customization::WireDocumentScriptSnapshotIssue> m_document_script_snapshot_issues;
    struct UserStyleActivityStatus {
        Web::PageId page_id;
        u64 view_id { 0 };
        Web::HTML::CrossProcessId navigable_id;
        Utf16String navigation_id;
        Web::HTML::CrossProcessId document_id;
        URL::URL document_url;
        Vector<CurrentDocumentStyleActivity> applied_styles;
        u64 activity_revision { 0 };
    };
    struct ExecutionReportStatus {
        Web::PageId page_id;
        u64 view_id { 0 };
        Web::HTML::CrossProcessId navigable_id;
        Utf16String navigation_id;
        Web::HTML::CrossProcessId document_id;
        URL::URL document_url;
        Vector<String> expected_installation_ids {};
        Vector<String> expected_installation_incarnations {};
        Vector<u32> expected_revisions {};
        Vector<u8> expected_stage_indices {};
        Vector<String> expected_display_names {};
        Vector<DocumentScriptExecutionDiagnostic> diagnostics {};
        u8 reported_stage_mask { 0 };
        u64 activity_revision { 0 };
    };
    Vector<ExecutionReportStatus> m_document_script_execution_statuses;
    Vector<UserStyleActivityStatus> m_document_user_style_activity_statuses;
    u64 m_next_site_activity_revision { 1 };
    HashMap<u64, u64> m_execution_status_close_listener_ids;
    HashTable<u64> m_incomplete_site_activity_views;
    HashMap<String, NonnullRefPtr<XhrRequest>> m_xhrs;
    Vector<NonnullRefPtr<DownloadRequest>> m_pending_download_choosers;
    HashMap<u64, NonnullRefPtr<DownloadRequest>> m_downloads;
    HashMap<String, OpenTabHandle> m_open_tab_handles;
    Vector<TabStorageEntry> m_tab_storage;
    HashMap<u64, u64> m_tab_storage_close_listener_ids;
    size_t m_tab_storage_bytes { 0 };
    OwnPtr<DownloadWatcher> m_download_watcher;
    Optional<String> m_last_broadcast_style_set;
    Vector<CurrentDocumentStyleActivity> m_current_style_set_identities;
    Vector<String> m_style_set_issues;
};

}
