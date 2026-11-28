/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/ByteString.h>
#include <AK/Error.h>
#include <AK/Function.h>
#include <AK/HashMap.h>
#include <AK/JsonObject.h>
#include <AK/NonnullOwnPtr.h>
#include <AK/Optional.h>
#include <AK/String.h>
#include <AK/StringView.h>
#include <AK/Vector.h>
#include <LibURL/URL.h>
#include <LibWebView/Export.h>
#include <LibWebView/Identity/DocumentIdentityResolver.h>
#include <LibWebView/Identity/Policy.h>
#include <LibWebView/Identity/PolicyStore.h>
#include <LibWebView/Identity/RayConfigurationImport.h>
#include <LibWebView/SessionIds.h>

namespace WebView {

class BrowsingSession;

}

namespace WebView::Identity {

// The profiles every new identity policy starts with: the existing User-Agent presets plus a few complete personas.
WEBVIEW_API Vector<IdentityProfile> built_in_identity_profiles();
WEBVIEW_API IdentityPolicyConfiguration initial_identity_policy_configuration();

WEBVIEW_API StringView identity_provenance_name(IdentityProvenance);

struct IdentityRemotePolicyPreview {
    IdentityPolicyConfiguration proposed_configuration;
    Vector<RayIdentityImportDiagnostic> diagnostics;
    size_t appended_profile_count { 0 };
    bool has_changes { false };
};

// A browsing session's identity service owns its policy store and temporary per-tab overrides. The normal session
// uses the profile-backed store; a private session uses an in-memory copy of the normal policy captured when that
// private session is created.
class WEBVIEW_API IdentityService {
    AK_ALLOC_WITH_KMALLOC;

public:
    static ErrorOr<NonnullOwnPtr<IdentityService>> create_profile_backed(Optional<StringView> managed_policy_path = {});
    static ErrorOr<NonnullOwnPtr<IdentityService>> create_private_copy(IdentityService const& normal_service);
    static ErrorOr<NonnullOwnPtr<IdentityService>> create_with_store(IdentityPolicyStore, Optional<IdentityPolicyConfiguration> managed_configuration = {}, bool enforce_managed_default = false, String managed_policy_source = {});
    static ErrorOr<IdentityRemotePolicyPreview> preview_remote_policy(IdentityRemotePolicyFormat, StringView body, IdentityPolicyConfiguration const& current);

    IdentityPolicyConfiguration const& configuration() const { return m_store.configuration(); }
    Optional<IdentityPolicyConfiguration> const& managed_configuration() const { return m_managed_configuration; }
    bool managed_default_is_enforced() const { return m_enforce_managed_default; }
    String const& managed_policy_source() const { return m_managed_policy_source; }
    IdentityRemoteSourceSettings const& remote_source_settings() const { return m_remote_source_settings; }
    bool has_persistent_policy_store() const { return m_store.mode() == IdentityPolicyStoreMode::ProfileFile; }
    Optional<String> const& remote_source_load_error() const { return m_remote_source_load_error; }
    ErrorOr<void> replace_remote_source_settings(IdentityRemoteSourceSettings, u64 expected_generation);
    Optional<String> const& automatic_remote_status() const { return m_automatic_remote_status; }
    void set_automatic_remote_status(Optional<String> status) { m_automatic_remote_status = move(status); }
    Vector<RayIdentityImportDiagnostic> const& automatic_remote_diagnostics() const { return m_automatic_remote_diagnostics; }
    void set_automatic_remote_diagnostics(Vector<RayIdentityImportDiagnostic> diagnostics) { m_automatic_remote_diagnostics = move(diagnostics); }

    // Replaces the persistent policy with the candidate, which must validate; the revision is advanced here.
    ErrorOr<void> replace_configuration(IdentityPolicyConfiguration, u64 expected_revision);
    // Rotate service-session pool choices for future document resolutions only.
    ErrorOr<void> rotate_custom_pool_choices();
    Vector<IdentityPoolChoice> custom_pool_choices() const;

    Optional<IdentityOverride> tab_override(u64 view_id) const;
    // Sets (or with no value, clears) the temporary override of one tab. Tab overrides are never persisted.
    ErrorOr<void> set_tab_override(u64 view_id, Optional<IdentityOverride>);
    void forget_tab(u64 view_id);
    void forget_logical_tabs(Vector<LogicalTabIdentity> const& identities);
    ErrorOr<void> clear_all_tab_overrides();
    bool view_belongs_to_session(u64 view_id, BrowsingSession const&) const;

    // The identity of a tab (or of no tab) for a top-level URL. Native identities are a resolution too.
    ErrorOr<ResolvedDocumentIdentity> resolve(Optional<u64> view_id, URL::URL const&) const;
    // The encoded document identity a page is given, or the empty string for the native identity.
    String encoded_identity_for_view(Optional<u64> view_id, URL::URL const&) const;
    // Encodes every resolved mode, including explicit native/fallback and the policy revision, for a browser-owned
    // navigation snapshot. Unlike encoded_identity_for_view(), this is never empty merely because the mode is native.
    ErrorOr<String> encoded_document_identity_for_view(Optional<u64> view_id, URL::URL const&) const;
    // A description of the resolved identity of a tab for a URL: the winning rule, its profile and every resolved value.
    JsonObject diagnostics(Optional<u64> view_id, URL::URL const&) const;

    u64 revision() const { return m_policy_revision; }

    Function<void()> on_policy_change;

private:
    struct TabOverrideKey {
        enum class Kind : u8 {
            LogicalTab,
            UntrackedView,
        };
        Kind kind { Kind::UntrackedView };
        u64 value { 0 };
        String incarnation;
        bool operator==(TabOverrideKey const&) const = default;
    };

    struct TabOverrideEntry {
        TabOverrideKey key;
        i64 context_id { 0 };
        IdentityOverride value;
    };

    struct CachedPoolChoice {
        String pool_id; // Empty for the global fallback pool.
        Vector<String> profile_ids;
        String selected_profile_id;
    };

    explicit IdentityService(IdentityPolicyStore);

    ErrorOr<void> rebuild_policy();
    ErrorOr<void> refresh_pool_choices(Vector<IdentityPoolChoice>&);
    size_t next_pool_choice_index(size_t exclusive_bound);
    Optional<TabOverrideKey> tab_override_key_for_view(u64 view_id) const;
    Optional<size_t> tab_override_index(TabOverrideKey const&) const;
    DocumentIdentityResolverInput resolver_input(Optional<u64> view_id, StringView url) const;

    IdentityPolicyStore m_store;
    IdentityRemoteSourceSettings m_remote_source_settings;
    Optional<String> m_remote_source_path;
    Optional<String> m_remote_source_load_error;
    Optional<String> m_automatic_remote_status;
    Vector<RayIdentityImportDiagnostic> m_automatic_remote_diagnostics;
    // An explicit startup policy is immutable and separate from the writable user policy.
    Optional<IdentityPolicyConfiguration> m_managed_configuration;
    Optional<IdentityPolicy> m_managed_policy;
    String m_managed_policy_source;
    bool m_enforce_managed_default { false };
    // A view can be replaced while its logical tab remains alive. Keep logical
    // `{tab_id, incarnation}` and untracked view identities in distinct namespaces;
    // resolver context IDs are service-local and never raw IDs from either space.
    mutable Vector<TabOverrideEntry> m_tab_overrides;
    Vector<CachedPoolChoice> m_pool_choices;
    u64 m_pool_selection_seed { 0 };
    i64 m_next_tab_override_context_id { 1 };
    Optional<IdentityPolicy> m_policy;
    u64 m_policy_revision { 1 };
};

}
