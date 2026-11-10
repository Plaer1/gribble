/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Error.h>
#include <AK/Function.h>
#include <AK/HashMap.h>
#include <AK/JsonValue.h>
#include <AK/NonnullRefPtr.h>
#include <AK/Optional.h>
#include <AK/Utf16String.h>
#include <AK/Variant.h>
#include <AK/Vector.h>
#include <AK/WeakPtr.h>
#include <AK/kmalloc.h>
#include <LibCore/Forward.h>
#include <LibURL/Origin.h>
#include <LibWebCommon/HTML/BroadcastChannelMessage.h>
#include <LibWebCommon/HTML/WorkerAgentTypes.h>
#include <LibWebCommon/Loader/NavigatorCompatibilityMode.h>
#include <LibWebCommon/Page/PageId.h>
#include <LibWebView/BlobURLStore.h>
#include <LibWebView/BrowsingSession.h>
#include <LibWebView/Forward.h>

namespace WebView {

enum class ContentBlockerSnapshotSyncState;

class WorkerProcessManager {
public:
    AK_ALLOC_WITH_KMALLOC;

    static WorkerProcessManager& the();

    struct SharedWorkerKey {
        IsPrivate is_private { IsPrivate::No };
        u64 session_id { 0 };
        Web::StorageAPI::StorageKey storage_key;
        URL::URL url;
        Utf16String name;

        // AD-HOC: A shared worker uses the network state partition of the top-level site it was created under, and of
        //         whether its creator had a cross-site ancestor, so owners in different partitions never share one.
        Optional<Utf16String> top_level_site;
        bool has_cross_site_ancestor { false };

        // AD-HOC: Owners presenting different identities never share one, so that a shared worker's navigator and
        //         requests agree with every owner it has.
        String identity {};

        bool operator==(SharedWorkerKey const&) const = default;
    };

    Web::HTML::WorkerAgentId start_worker_agent(WebContentClient&, Web::PageId page_id, Optional<CanonicalEnvironmentSettingsObject const&> outside_settings, Web::HTML::WorkerAgentStartRequest);
    Web::HTML::WorkerAgentId start_worker_agent(WebWorkerClient&, Optional<CanonicalEnvironmentSettingsObject const&> outside_settings, Web::HTML::WorkerAgentStartRequest);
    Optional<CanonicalWorkerEnvironmentSettingsObject const&> inside_settings(Web::HTML::WorkerAgentId) const;
    void update_site_compatibility_data(JsonValue const&);
    // A worker's navigator reports what its owner's page reports, so a changed spoofing choice or language list
    // reaches every live worker too.
    void update_user_agent(String const&);
    void update_navigator_compatibility_mode(Web::NavigatorCompatibilityMode);
    void update_preferred_languages(Vector<String> const&);
    void update_content_blocking_policy(bool include_rule_buffers, u64 policy_revision);
    void update_content_blocking_policy(BrowsingSession&, bool include_rule_buffers);
    ContentBlockerSnapshotSyncState content_blocking_policy_sync_state(BrowsingSession const&) const;
    void worker_did_set_content_blocking_policy(Web::HTML::WorkerAgentId, u64 request_id, u64 policy_revision, bool accepted, u8 applied_tag_mask);

    void close_worker_agent(WebContentClient&, Web::HTML::WorkerAgentId, Web::HTML::WorkerAgentOwnerToken);
    void close_worker_agent(WebWorkerClient&, Web::HTML::WorkerAgentId, Web::HTML::WorkerAgentOwnerToken);
    void remove_web_content_owner(WebContentClient&);
    void remove_web_worker_owner(WebWorkerClient&);

    void post_broadcast_channel_message(Web::HTML::PostedBroadcastChannelMessage, CanonicalEnvironmentSettingsObject const& source_settings, pid_t source_process_id, IsPrivate);
    void for_each_request_server_site_bindings(Function<IterationDecision(RequestServerSiteBindings&)> const&);
    ErrorOr<void> simulate_request_server_connection_loss_for_testing(WebContentClient&, Web::PageId page_id);

    Optional<u64> exclusive_performance_owner(pid_t) const;

    size_t client_count() const { return m_agents.size(); }

    template<CallableAs<IterationDecision, WebWorkerClient&> Callback>
    void for_each_client(Callback callback)
    {
        for (auto& agent : m_agents) {
            if (callback(*agent.value.client) == IterationDecision::Break)
                break;
        }
    }

private:
    friend class WebWorkerClient;

    WorkerProcessManager() = default;

    struct WebContentOwner {
        WeakPtr<WebContentClient> client;
        Web::PageId page_id { 0 };
    };

    struct WebWorkerOwner {
        NonnullRefPtr<WebWorkerClient> client;
    };

    struct Owner {
        Variant<WebContentOwner, WebWorkerOwner> client;
        Web::HTML::WorkerAgentOwnerToken token { 0 };
    };

    Web::HTML::WorkerAgentId start_worker_agent(Owner, Optional<CanonicalEnvironmentSettingsObject const&> outside_settings, Web::HTML::WorkerAgentStartRequest);

    void notify_worker_script_load_failure(Owner const&);
    void notify_worker_exception(Owner const&, Utf16String const& message, Utf16String const& filename, u32 lineno, u32 colno);
    void notify_worker_content_security_policy_violation(Owner const&, u64 policy_index, String const& effective_directive, URL::URL const& resource);
    void notify_worker_close(Owner const&);
    void notify_worker_death(Owner const&);

    void worker_did_finish_loading_script(Web::HTML::WorkerAgentId, bool worker_is_secure_context);
    void worker_did_fail_loading_script(Web::HTML::WorkerAgentId);
    void worker_did_report_exception(Web::HTML::WorkerAgentId, Utf16String message, Utf16String filename, u32 lineno, u32 colno);
    void worker_did_report_outside_settings_content_security_policy_violation(Web::HTML::WorkerAgentId, u64 policy_index, String effective_directive, URL::URL resource);
    void worker_did_close(Web::HTML::WorkerAgentId);
    void worker_did_die(Web::HTML::WorkerAgentId);
    void worker_process_did_exit(WebWorkerClient&);
    void worker_did_request_file(Web::HTML::WorkerAgentId, ByteString path, i32 request_id);

    enum class AgentRemovalCause {
        OwnerSetEmptied,
        AgentTerminated,
    };
    struct WorkerAgent;
    void remove_agent(Web::HTML::WorkerAgentId, AgentRemovalCause);
    bool send_content_blocking_policy(WorkerAgent&, bool include_rule_buffers);
    void handle_content_blocking_policy_result(Web::HTML::WorkerAgentId, u64 request_id, u64 policy_revision, bool accepted, u8 applied_tag_mask);
    void start_worker_after_policy_acceptance(WorkerAgent&);
    void connect_pending_shared_workers(WorkerAgent&);
    void cancel_pending_start_after_owner_disconnect(Web::HTML::WorkerAgentId);
    void remove_owner(Web::HTML::WorkerAgentId, Owner const& identity);
    void forget_shared_worker_key(WorkerAgent const&);

    struct WorkerAgent {
        Web::HTML::WorkerAgentId id { 0 };
        NonnullRefPtr<WebWorkerClient> client;
        Web::HTML::AgentType agent_type { Web::HTML::AgentType::DedicatedWorker };
        Web::HTML::WorkerType worker_type { Web::HTML::WorkerType::Classic };
        Web::HTML::RequestCredentials credentials { Web::HTML::RequestCredentials::SameOrigin };
        bool extended_lifetime { false };
        Optional<bool> worker_is_secure_context;
        bool closing { false };
        IsPrivate is_private { IsPrivate::No };
        Optional<URL::Origin> top_level_origin;
        Optional<SharedWorkerKey> shared_worker_key;
        Vector<Owner> owners;
        // The owner that started the worker, whose outside settings are the client of the worker's script fetch, until
        // that fetch completes or the owner goes away.
        Optional<Owner> outside_settings_owner;
        NonnullOwnPtr<CanonicalWorkerEnvironmentSettingsObject> inside_settings;
        bool may_read_local_files { false };
        // Keeps the blob URL entry of the worker's script alive until the script is loaded, so that the owner can
        // revoke the URL right after constructing the worker.
        BlobURLHandle script_blob_url;
        struct PendingStart {
            Web::HTML::WorkerAgentStartRequest request;
            URL::Origin origin;
            Web::HTML::EnvironmentId environment_id;
        };
        struct PendingSharedConnection {
            Owner owner;
            Web::HTML::TransferDataEncoder outside_port;
            Web::HTML::SerializedEnvironmentSettingsObject outside_settings;
            bool caller_is_secure_context { false };
        };
        Optional<PendingStart> pending_start;
        Vector<PendingSharedConnection> pending_shared_connections;
        u64 pending_policy_request_id { 0 };
        u64 pending_policy_revision { 0 };
        u8 pending_policy_tag_mask { 0 };
        u64 applied_policy_revision { 0 };
        RefPtr<Core::Timer> pending_policy_timeout;
        // The encoded document identity the worker presents, or empty for the native identity.
        String identity {};
    };

    static bool is_same_owner(Owner const&, Owner const& identity);
    static void forget_removed_outside_settings_owner(WorkerAgent&);

    // A worker whose agent is gone counts toward the workers of its top-level site until its process exits, or until its
    // connection closes, which ends its process.
    struct ExitingWorker {
        NonnullRefPtr<WebWorkerClient> client;
        IsPrivate is_private { IsPrivate::No };
        Optional<URL::Origin> top_level_origin;
        RefPtr<Core::Timer> termination_timer;
    };
    Vector<ExitingWorker> m_exiting_workers;

    Web::HTML::WorkerAgentId m_next_agent_id { 0 };
    u64 m_next_content_blocking_request_id { 0 };
    HashMap<Web::HTML::WorkerAgentId, WorkerAgent> m_agents;
    HashMap<SharedWorkerKey, Web::HTML::WorkerAgentId> m_shared_workers;
};

}

namespace AK {

template<>
struct Traits<WebView::WorkerProcessManager::SharedWorkerKey> : public DefaultTraits<WebView::WorkerProcessManager::SharedWorkerKey> {
    static unsigned hash(WebView::WorkerProcessManager::SharedWorkerKey const& key)
    {
        auto hash = pair_int_hash(pair_int_hash(pair_int_hash(pair_int_hash(Traits<Web::StorageAPI::StorageKey>::hash(key.storage_key), Traits<URL::URL>::hash(key.url)), key.name.hash()), static_cast<unsigned>(key.is_private)), Traits<u64>::hash(key.session_id));
        if (key.top_level_site.has_value())
            hash = pair_int_hash(hash, key.top_level_site->hash());
        return pair_int_hash(hash, static_cast<unsigned>(key.has_cross_site_ancestor));
    }
};

}
