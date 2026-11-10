/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/ByteString.h>
#include <AK/Error.h>
#include <AK/NonnullOwnPtr.h>
#include <AK/Optional.h>
#include <AK/OwnPtr.h>
#include <AK/RefCounted.h>
#include <AK/String.h>
#include <AK/StringView.h>
#include <AK/Types.h>
#include <AK/Vector.h>
#include <AK/Weakable.h>
#include <LibCore/AnonymousBuffer.h>
#include <LibWebCommon/Loader/DynamicContentBlockingRules.h>
#include <LibWebView/ContentBlockingLog.h>
#include <LibWebView/Export.h>
#include <LibWebView/Forward.h>
#include <LibWebView/TabHostRegistry.h>
#include <LibWebView/TabModel.h>

namespace WebView {

namespace Customization {

class Manager;

}

namespace Identity {

class IdentityService;

}

enum class IsPrivate : u8 {
    No,
    Yes,
};

// The ordinary session lives as long as the application. A private one is owned by its views and content processes,
// and everything else holds it weakly, so nothing outliving them can bring one back.
class WEBVIEW_API BrowsingSession
    : public RefCounted<BrowsingSession>
    , public Weakable<BrowsingSession> {
public:
    struct TemporaryDynamicBlockingRule {
        String handle;
        Web::DynamicBlockingRule rule;
    };

    struct PreparedTemporaryDynamicBlockingRuleChange {
        u64 session_id { 0 };
        u64 next_id { 0 };
        u64 expected_revision { 0 };
        u64 expected_policy_revision { 0 };
        Vector<TemporaryDynamicBlockingRule> rules;
        String effective_rules;
        String action_handle;
        bool did_change { false };
        bool replaced_temporary_cell { false };
        bool overrides_permanent_cell { false };
    };

    static NonnullRefPtr<BrowsingSession> create(IsPrivate);
    ~BrowsingSession();

    IsPrivate is_private() const { return m_is_private; }
    u64 session_id() const { return m_session_id; }
    TabModel& tab_model() { return m_tab_model; }
    TabModel const& tab_model() const { return m_tab_model; }
    TabHostRegistry& tab_host_registry() { return m_tab_host_registry; }
    ContentBlockingLog& content_blocking_log() { return m_content_blocking_log; }
    ContentBlockingLog const& content_blocking_log() const { return m_content_blocking_log; }
    u64 content_blocking_log_capture_epoch() const { return m_content_blocking_log_capture_epoch; }
    u64 content_blocking_statistics_epoch() const { return m_content_blocking_statistics_epoch; }
    u64 reported_blocked_decision_count() const { return m_reported_blocked_decision_count; }
    void add_reported_blocked_decision_count(u64 delta);
    u64 content_blocking_policy_revision() const { return m_content_blocking_policy_revision; }
    u64 content_blocking_policy_degraded_revision() const { return m_content_blocking_policy_degraded_revision; }
    void set_content_blocking_policy_revision(u64 revision)
    {
        VERIFY(revision > m_content_blocking_policy_revision);
        m_content_blocking_policy_revision = revision;
        m_content_blocking_policy_degraded_revision = 0;
    }
    void mark_content_blocking_policy_degraded(u64 revision)
    {
        if (revision == m_content_blocking_policy_revision)
            m_content_blocking_policy_degraded_revision = revision;
    }
    Optional<Core::AnonymousBuffer> const& effective_dynamic_blocking_rules_buffer() const { return m_effective_dynamic_blocking_rules_buffer; }
    ErrorOr<String> content_blocking_log_action_handle(u64 sequence) const;
    Optional<ContentBlockingLogEntry> content_blocking_log_entry_for_action_handle(StringView) const;
    ErrorOr<void> set_content_blocking_log_enabled(bool);
    ErrorOr<void> clear_content_blocking_log();

    Vector<TemporaryDynamicBlockingRule> const& temporary_dynamic_blocking_rules() const { return m_temporary_dynamic_blocking_rules; }
    ErrorOr<String> effective_dynamic_blocking_rules(StringView permanent_rules) const;
    ErrorOr<PreparedTemporaryDynamicBlockingRuleChange> prepare_temporary_dynamic_blocking_rule(StringView source, StringView destination, StringView type, Web::DynamicBlockingAction, StringView permanent_rules) const;
    ErrorOr<PreparedTemporaryDynamicBlockingRuleChange> prepare_revert_temporary_dynamic_blocking_rule(StringView handle, StringView permanent_rules) const;
    ErrorOr<void> commit_temporary_dynamic_blocking_rule_change(PreparedTemporaryDynamicBlockingRuleChange&&, Core::AnonymousBuffer effective_rules_buffer, u64 policy_revision);
    void commit_effective_dynamic_blocking_rules_buffer(Optional<Core::AnonymousBuffer>, u64 policy_revision);

    ErrorOr<Customization::Manager*> ensure_customization_manager(ByteString const& profile_data_directory);
    Customization::Manager* customization_manager_if_initialized() { return m_customization_manager.ptr(); }

    // NB: Null for the ordinary session until Application fills these in during startup.
    OwnPtr<CookieJar> cookie_jar;
    OwnPtr<StorageJar> storage_jar;
    OwnPtr<BlobURLStore> blob_url_store;
    OwnPtr<HSTSStore> hsts_store;
    OwnPtr<FaviconStore> favicon_store;
    OwnPtr<HistoryStore> history_store;
    OwnPtr<SessionStore> session_store;
    OwnPtr<DashboardStore> dashboard_store;

    Identity::IdentityService& identity_service();
    Identity::IdentityService const& identity_service() const;
    Identity::IdentityService* identity_service_if_initialized() { return m_identity_service.ptr(); }
    void set_identity_service(NonnullOwnPtr<Identity::IdentityService>);

private:
    explicit BrowsingSession(IsPrivate, u64 session_id);

    IsPrivate m_is_private { IsPrivate::No };
    u64 m_session_id { 0 };
    u64 m_content_blocking_policy_revision { 0 };
    u64 m_content_blocking_policy_degraded_revision { 0 };
    String m_content_blocking_log_action_nonce;
    String m_temporary_dynamic_blocking_rule_nonce;
    u64 m_next_temporary_dynamic_blocking_rule_id { 0 };
    u64 m_temporary_dynamic_blocking_rule_revision { 1 };
    Vector<TemporaryDynamicBlockingRule> m_temporary_dynamic_blocking_rules;
    Optional<Core::AnonymousBuffer> m_effective_dynamic_blocking_rules_buffer;
    TabModel m_tab_model;
    TabHostRegistry m_tab_host_registry;
    ContentBlockingLog m_content_blocking_log;
    Optional<TabModel::ChangeObserverId> m_identity_cleanup_observer_id;
    u64 m_content_blocking_log_capture_epoch { 1 };
    u64 m_content_blocking_statistics_epoch { 1 };
    u64 m_reported_blocked_decision_count { 0 };
    OwnPtr<Identity::IdentityService> m_identity_service;
    OwnPtr<Customization::Manager> m_customization_manager;
};

}
