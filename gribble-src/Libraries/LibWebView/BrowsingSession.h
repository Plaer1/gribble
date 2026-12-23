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
#include <AK/NonnullOwnPtr.h>
#include <AK/Optional.h>
#include <AK/OwnPtr.h>
#include <AK/RefCounted.h>
#include <AK/RefPtr.h>
#include <AK/String.h>
#include <AK/StringView.h>
#include <AK/Time.h>
#include <AK/Types.h>
#include <AK/Vector.h>
#include <AK/Weakable.h>
#include <LibCore/AnonymousBuffer.h>
#include <LibRequests/CertificateError.h>
#include <LibWebCommon/Loader/DynamicContentBlockingRules.h>
#include <LibWebView/ContentBlockingLog.h>
#include <LibWebView/AuthenticationStore.h>
#include <LibWebView/Export.h>
#include <LibWebView/Forward.h>

namespace Web::Fetch::Engine {

class FetchExecutor;

}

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

// A private session stops accepting new views when its last view and content process go away.
// Downloads already in progress may still need its RequestServers and cookies to finish.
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

    // The owning browser shell may keep session-scoped, in-memory state outside this object. It must discard that state
    // when the actual session lifetime ends, without assigning a second persistent identity to private sessions.
    Function<void(BrowsingSession&)> on_destroy;

    IsPrivate is_private() const { return m_is_private; }
    u64 session_id() const { return m_session_id; }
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
#if defined(AK_OS_ANDROID)
    ErrorOr<void> clear_android_log_since(i64 since)
    {
        if (m_content_blocking_log_capture_epoch == NumericLimits<u64>::max())
            return Error::from_string_literal("Capture epoch exhausted");
        ++m_content_blocking_log_capture_epoch;
        m_content_blocking_log.clear_since(since);
        return {};
    }
#endif

    Vector<TemporaryDynamicBlockingRule> const& temporary_dynamic_blocking_rules() const { return m_temporary_dynamic_blocking_rules; }
    ErrorOr<String> effective_dynamic_blocking_rules(StringView permanent_rules) const;
    ErrorOr<PreparedTemporaryDynamicBlockingRuleChange> prepare_temporary_dynamic_blocking_rule(StringView source, StringView destination, StringView type, Web::DynamicBlockingAction, StringView permanent_rules) const;
    ErrorOr<PreparedTemporaryDynamicBlockingRuleChange> prepare_revert_temporary_dynamic_blocking_rule(StringView handle, StringView permanent_rules) const;
    ErrorOr<void> commit_temporary_dynamic_blocking_rule_change(PreparedTemporaryDynamicBlockingRuleChange&&, Core::AnonymousBuffer effective_rules_buffer, u64 policy_revision);
    void commit_effective_dynamic_blocking_rules_buffer(Optional<Core::AnonymousBuffer>, u64 policy_revision);

    ErrorOr<Customization::Manager*> ensure_customization_manager(ByteString const& profile_data_directory);
    Customization::Manager* customization_manager_if_initialized() { return m_customization_manager.ptr(); }

    void add_browsing_owner() { ++m_browsing_owners; }
    void remove_browsing_owner();
    bool may_start_download() const;
    bool browsing_has_ended() const { return m_browsing_has_ended; }

    // No two sessions of the application share an ID.
    u64 id() const { return m_id; }

    // NB: Null for the ordinary session until Application fills these in during startup.
    OwnPtr<CookieJar> cookie_jar;
    OwnPtr<StorageJar> storage_jar;
    OwnPtr<IndexedDBStore> indexed_db_store;
    OwnPtr<BlobURLStore> blob_url_store;
    // NB: Null if the store could not be created, which leaves the session without an origin private file system.
    OwnPtr<FileSystemStore> file_system_store;
    OwnPtr<HSTSStore> hsts_store;
    AuthenticationStore authentication_store;
    OwnPtr<ServiceWorkerStore> service_worker_store;
    OwnPtr<ServiceWorkerCacheStore> service_worker_cache_store;
    OwnPtr<FaviconStore> favicon_store;
    OwnPtr<HistoryStore> history_store;
    OwnPtr<DashboardStore> dashboard_store;

    Identity::IdentityService& identity_service();
    Identity::IdentityService const& identity_service() const;
    Identity::IdentityService* identity_service_if_initialized() { return m_identity_service.ptr(); }
    void set_identity_service(NonnullOwnPtr<Identity::IdentityService>);
    OwnPtr<PermissionManager> permission_manager;
    RefPtr<Web::Fetch::Engine::FetchExecutor> fetch_executor;

    struct CertificateException {
        ByteString host;
        u16 port { 0 };
        ByteString fingerprint;
        // Trust covers only the errors the user reviewed.
        Requests::CertificateError errors { Requests::CertificateError::None };
        // RequestServer's description of unnamed errors.
        ByteString error_details;

        bool operator==(CertificateException const&) const = default;
    };

    // Keep recent rejections until their warnings arrive, so users can only trust certificates actually presented.
    struct RejectedCertificate {
        CertificateException certificate;
        MonotonicTime rejected_at;
    };
    HashMap<ByteString, Vector<RejectedCertificate>> rejected_certificates;

    // Every RequestServer of the session accepts these, including those launched after the user trusted them.
    Vector<CertificateException> trusted_certificates;
    NonnullOwnPtr<ServiceWorkerRegistry> service_worker_registry;

private:
    explicit BrowsingSession(IsPrivate, u64 session_id);

    size_t m_browsing_owners { 0 };
    bool m_browsing_has_ended { false };
    u64 m_id { 0 };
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
    ContentBlockingLog m_content_blocking_log;
    u64 m_content_blocking_log_capture_epoch { 1 };
    u64 m_content_blocking_statistics_epoch { 1 };
    u64 m_reported_blocked_decision_count { 0 };
    OwnPtr<Identity::IdentityService> m_identity_service;
    OwnPtr<Customization::Manager> m_customization_manager;
};

}
