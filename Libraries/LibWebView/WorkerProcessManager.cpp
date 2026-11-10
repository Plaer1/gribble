/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/ScopeGuard.h>
#include <LibCore/EventLoop.h>
#include <LibCore/Timer.h>
#include <LibIPC/File.h>
#include <LibURL/Parser.h>
#include <LibWebView/Application.h>
#include <LibWebView/CanonicalEnvironmentSettingsObject.h>
#include <LibWebView/CanonicalNavigable.h>
#include <LibWebView/HelperProcess.h>
#include <LibWebView/Identity/Service.h>
#include <LibWebView/RequestServerManager.h>
#include <LibWebView/Utilities.h>
#include <LibWebView/ViewImplementation.h>
#include <LibWebView/WebContentClient.h>
#include <LibWebView/WebWorkerClient.h>
#include <LibWebView/WorkerProcessManager.h>

namespace WebView {

// Generous enough for a site that starts a worker per CPU core, as compute-heavy sites do.
static constexpr size_t maximum_worker_count_per_top_level_site = 64;
static constexpr size_t maximum_pending_shared_worker_connections = 128;

static constexpr auto worker_exit_grace_period = AK::Duration::from_seconds(5);
static constexpr auto worker_content_blocking_ack_timeout = AK::Duration::from_seconds(10);

WorkerProcessManager& WorkerProcessManager::the()
{
    static auto& manager = *new WorkerProcessManager;
    return manager;
}

Web::HTML::WorkerAgentId WorkerProcessManager::start_worker_agent(WebContentClient& owner, Web::PageId page_id, Optional<CanonicalEnvironmentSettingsObject const&> outside_settings, Web::HTML::WorkerAgentStartRequest request)
{
    auto abstract_owner = Owner {
        .client = WebContentOwner {
            .client = owner,
            .page_id = page_id,
        },
        .token = request.owner_token,
    };
    return start_worker_agent(move(abstract_owner), outside_settings, move(request));
}

Web::HTML::WorkerAgentId WorkerProcessManager::start_worker_agent(WebWorkerClient& owner, Optional<CanonicalEnvironmentSettingsObject const&> outside_settings, Web::HTML::WorkerAgentStartRequest request)
{
    auto abstract_owner = Owner {
        .client = WebWorkerOwner {
            .client = owner,
        },
        .token = request.owner_token,
    };
    return start_worker_agent(move(abstract_owner), outside_settings, move(request));
}

Optional<CanonicalWorkerEnvironmentSettingsObject const&> WorkerProcessManager::inside_settings(Web::HTML::WorkerAgentId agent_id) const
{
    auto agent = m_agents.find(agent_id);
    if (agent == m_agents.end())
        return {};
    return *agent->value.inside_settings;
}

// https://html.spec.whatwg.org/multipage/workers.html#dom-sharedworker
Web::HTML::WorkerAgentId WorkerProcessManager::start_worker_agent(Owner owner, Optional<CanonicalEnvironmentSettingsObject const&> outside_settings, Web::HTML::WorkerAgentStartRequest request)
{
    // The owner names outside settings, which must be an environment it holds.
    // FIXME: The worker takes the rest of the outside settings, such as their top-level origin, policy container and
    //        cross-origin isolated capability, as the owner's process gave them.
    if (!outside_settings.has_value()) {
        notify_worker_script_load_failure(owner);
        return 0;
    }
    auto session = owner.client.visit(
        [](WebContentOwner const& web_content_owner) -> RefPtr<BrowsingSession> {
            if (!web_content_owner.client)
                return {};
            return RefPtr<BrowsingSession> { web_content_owner.client->session() };
        },
        [](WebWorkerOwner const& web_worker_owner) -> RefPtr<BrowsingSession> {
            return web_worker_owner.client->session();
        });
    if (!session) {
        notify_worker_script_load_failure(owner);
        return 0;
    }
    auto is_private = session->is_private();
    auto session_id = session->session_id();
    request.outside_settings.origin = outside_settings->origin();

    // Only dedicated and shared workers are started on an owner's request.
    if (request.agent_type != Web::HTML::AgentType::DedicatedWorker && request.agent_type != Web::HTML::AgentType::SharedWorker) {
        notify_worker_script_load_failure(owner);
        return 0;
    }

    // Never trust the serialized renderer value for blocker site exemptions. A dedicated worker
    // inherits the browser-canonical root from its owner; shared workers deliberately have none.
    Optional<URL::URL> content_blocking_site_url;
    if (request.agent_type == Web::HTML::AgentType::DedicatedWorker)
        content_blocking_site_url = outside_settings->content_blocking_site_url();
    request.outside_settings.content_blocking_site_url = content_blocking_site_url;

    // NB: A worker shares the ancestors of the environment that creates it.
    auto has_cross_site_ancestor = owner.client.visit(
        [&](WebContentOwner const& web_content_owner) {
            auto* page = web_content_owner.client ? web_content_owner.client->page(web_content_owner.page_id) : nullptr;
            return !page || page->hosted_environment_has_cross_site_ancestor(outside_settings->id()).value_or(true);
        },
        [&](WebWorkerOwner const&) {
            return static_cast<CanonicalWorkerEnvironmentSettingsObject const&>(*outside_settings).has_cross_site_ancestor();
        });

    // AD-HOC: A worker receives the immutable identity of its committed owner document. The renderer-provided outside
    //         settings name the worker environment, but never choose its identity. Only an initial document without a
    //         navigation snapshot is resolved here by the browser as a compatibility fallback.
    auto identity = owner.client.visit(
        [&](WebContentOwner const& web_content_owner) -> String {
            auto* page = web_content_owner.client ? web_content_owner.client->page(web_content_owner.page_id) : nullptr;
            if (!page)
                return {};
            if (auto document_identity = outside_settings->document_identity(); document_identity.has_value())
                return *document_identity;

            // Initial documents predate a browser-issued navigation snapshot. Resolve their canonical top-level site
            // once here; every normal committed document takes the immutable path above.
            auto site_url = outside_settings->content_blocking_site_url();
            if (!site_url.has_value())
                return {};
            auto encoded = page->view().session().identity_service().encoded_document_identity_for_view(page->view().view_id(), *site_url);
            if (encoded.is_error()) {
                warnln("Unable to resolve identity for worker from initial document: {}", encoded.error());
                return {};
            }
            return encoded.release_value();
        },
        [&](WebWorkerOwner const& web_worker_owner) -> String {
            for (auto const& [id, owner_agent] : m_agents) {
                if (owner_agent.client.ptr() == web_worker_owner.client.ptr())
                    return owner_agent.identity;
            }
            return {};
        });

    // 9. Let outsideStorageKey be the result of running obtain a storage key for non-storage purposes given
    //    outsideSettings.
    auto outside_storage_key = obtain_a_storage_key_for_non_storage_purposes(*outside_settings);

    // 11.1. Let workerGlobalScope be null.
    if (request.agent_type == Web::HTML::AgentType::SharedWorker) {
        SharedWorkerKey key {
            .is_private = is_private,
            .session_id = session_id,
            .storage_key = outside_storage_key,
            .url = request.url,
            .name = Utf16String::from_utf8(request.name),
            .top_level_site = network_isolation_top_level_site(*outside_settings),
            .has_cross_site_ancestor = has_cross_site_ancestor,
            .identity = identity,
        };

        // 11.2. For each scope in the list of all SharedWorkerGlobalScope objects: if workerStorageKey
        //       equals outsideStorageKey, scope's closing flag is false, scope's constructor URL equals
        //       urlRecord, and scope's name equals options["name"], then set workerGlobalScope to scope
        //       and break.
        if (auto existing_agent_id = m_shared_workers.get(key); existing_agent_id.has_value()) {
            auto maybe_agent = m_agents.find(*existing_agent_id);
            if (maybe_agent != m_agents.end()) {
                auto& agent = maybe_agent->value;
                if (!agent.closing) {
                    // FIXME: 11.3. If workerGlobalScope is not null, but the user agent has been
                    //              configured to disallow communication between the worker represented
                    //              by the workerGlobalScope and the scripts whose settings object is
                    //              outsideSettings, then set workerGlobalScope to null.

                    // 11.4.  If workerGlobalScope is not null, and any of the following are true:
                    //        workerGlobalScope's type is not equal to options["type"];
                    //        workerGlobalScope's credentials is not equal to options["credentials"]; or
                    //        workerGlobalScope's extended lifetime is not equal to
                    //        options["extendedLifetime"], then queue a global task on the DOM
                    //        manipulation task source given worker's relevant global object to fire an
                    //        event named error at worker and abort these steps.
                    // 11.5.3. If workerIsSecureContext is not callerIsSecureContext, queue a global task
                    //         on the DOM manipulation task source given worker's relevant global object
                    //         to fire an event named error at worker and abort these steps.
                    // AD-HOC: Error firing is routed back over IPC via notify_worker_script_load_failure;
                    //         the spec's queue-global-task happens inside WorkerAgentParent in the
                    //         requesting process.
                    // FIXME: The extendedLifetime comparison becomes observable once SharedWorkerOptions is implemented.
                    if (agent.worker_type != request.type
                        || agent.credentials != request.credentials
                        || agent.extended_lifetime != request.extended_lifetime
                        || (agent.worker_is_secure_context.has_value() && *agent.worker_is_secure_context != request.caller_is_secure_context)) {
                        notify_worker_script_load_failure(owner);
                        return 0;
                    }

                    // Queue compatible owners while startup or a policy update is pending. They
                    // are delivered in order only after the latest policy acknowledgment.
                    if (agent.pending_start.has_value() || agent.pending_policy_request_id != 0) {
                        if (agent.pending_shared_connections.size() >= maximum_pending_shared_worker_connections) {
                            notify_worker_script_load_failure(owner);
                            return 0;
                        }
                        agent.owners.append(owner);
                        agent.pending_shared_connections.append({
                            .owner = move(owner),
                            .outside_port = move(request.outside_port),
                            .outside_settings = move(request.outside_settings),
                            .caller_is_secure_context = request.caller_is_secure_context,
                        });
                        return agent.id;
                    }

                    // 11.5.8. Append the relevant owner to add given outsideSettings to
                    //         workerGlobalScope's owner set.
                    // AD-HOC: The browser-side mirror lives in `agent.owners`; the worker-process
                    //         owner_set() is appended inside connect_shared_worker_impl (which also
                    //         handles steps 11.5.5-11.5.7).
                    agent.owners.append(owner);
                    agent.client->async_connect_shared_worker(move(request.outside_port), request.outside_settings);
                    return agent.id;
                }
            }

            m_shared_workers.remove(key);
        }
    }

    // NB: Each worker runs in a process of its own, so a top-level site may run only so many of them at once, wherever
    //     its documents and workers start them.
    //     An opaque top-level origin is a site of its own. A worker counts until its process is gone, and one whose
    //     creator's browsing context has been discarded, leaving it no top-level origin, does not start.
    auto top_level_origin = outside_settings->top_level_origin();
    if (!top_level_origin.has_value()) {
        notify_worker_script_load_failure(owner);
        return 0;
    }
    auto counts_toward_top_level_site = [&](IsPrivate worker_is_private, Optional<URL::Origin> const& worker_top_level_origin) {
        return worker_is_private == is_private && worker_top_level_origin.has_value() && worker_top_level_origin->is_same_site(*top_level_origin);
    };
    size_t worker_count_of_top_level_site = 0;
    for (auto const& [id, agent] : m_agents) {
        if (counts_toward_top_level_site(agent.is_private, agent.top_level_origin))
            ++worker_count_of_top_level_site;
    }
    for (auto const& exiting_worker : m_exiting_workers) {
        if (counts_toward_top_level_site(exiting_worker.is_private, exiting_worker.top_level_origin))
            ++worker_count_of_top_level_site;
    }
    if (worker_count_of_top_level_site >= maximum_worker_count_per_top_level_site) {
        notify_worker_script_load_failure(owner);
        return 0;
    }

    // 11.6. Otherwise, in parallel, run a worker given worker, urlRecord, outsideSettings, outsidePort,
    //       and options.
    // AD-HOC: For DedicatedWorker there is no shared worker manager step; we always launch a fresh
    //         worker process here.
    auto agent_id = ++m_next_agent_id;
    auto client_or_error = [&]() -> ErrorOr<NonnullRefPtr<WebWorkerClient>> {
        auto client = TRY(launch_web_worker_process(request.agent_type, NonnullRefPtr<BrowsingSession>(*session), agent_id));

        // The worker's RequestServer client uses the cookies of the session the worker itself belongs to.
        auto session = client->session();
        VERIFY(session);
        VERIFY(session->session_id() == session_id);
        // The worker makes its requests for the sites its owner makes them for.
        owner.client.visit(
            [&](WebContentOwner const& web_content_owner) {
                if (web_content_owner.client)
                    client->request_server_site_bindings().bind_sites_of(web_content_owner.client->request_server_site_bindings());
            },
            [&](WebWorkerOwner const& web_worker_owner) {
                client->request_server_site_bindings().bind_sites_of(web_worker_owner.client->request_server_site_bindings());
            });

        auto image_decoder = TRY(launch_image_decoder_process());

        // The worker's requests go through the RequestServers of its owner's sites.
        TRY(client->request_server_site_bindings().connect(*session));
        client->async_set_site_compatibility_data(Application::the().site_compatibility_data());
        // The User-Agent string, the navigator compatibility mode, and the preferred languages live in this process.
        // Pages get them through their view; a worker gets the same values here, so its navigator never contradicts
        // the page's.
        client->async_set_user_agent(Application::the().user_agent_string());
        client->async_set_navigator_compatibility_mode(Application::the().navigator_compatibility_mode());
        client->async_set_identity(identity);
        client->async_set_preferred_languages(Application::settings().languages());
        connect_to_image_decoder(*client, move(image_decoder));

        if (auto compositor_handle = Application::the().connect_new_compositor_canvas_client(); !compositor_handle.is_error())
            client->async_connect_to_compositor(compositor_handle.release_value());
        return client;
    }();
    // A worker the system cannot give a process fails to load, as one whose script cannot be fetched does.
    if (client_or_error.is_error()) {
        dbgln("Unable to start a worker process: {}", client_or_error.error());
        notify_worker_script_load_failure(owner);
        return 0;
    }
    auto client = client_or_error.release_value();

    Vector<Owner> owners;
    owners.append(owner);

    // https://html.spec.whatwg.org/multipage/workers.html#set-up-a-worker-environment-settings-object
    // 3. Let origin be a unique opaque origin if worker global scope's url's scheme is "data"; otherwise outside
    //    settings's origin.
    auto origin = request.url.scheme() == "data"sv ? URL::Origin::create_opaque() : outside_settings->origin();

    // 5. Set settings object's id to a new unique opaque string, [...]
    // 6. If worker global scope is a DedicatedWorkerGlobalScope object, then set settings object's top-level origin to
    //    outside settings's top-level origin.
    // 7. Otherwise, set settings object's top-level origin to an implementation-defined value.
    // NB: As storage partitioning in other browsers does, a shared worker takes the top-level origin of the outside
    //     settings it is created for, too.
    auto inside_settings = make<CanonicalWorkerEnvironmentSettingsObject>(move(origin), outside_settings->top_level_origin(), move(content_blocking_site_url), has_cross_site_ancestor, Web::HTML::EnvironmentId::generate());
    auto environment_id = inside_settings->id();

    // NB: The task manager lists the worker's process with the process that started it, and once that one is gone,
    //     with the site of the worker's origin.
    if (auto process = Application::process_manager().find_child(client->child_id()); process.has_value()) {
        owner.client.visit(
            [&](WebContentOwner const& web_content_owner) {
                if (web_content_owner.client)
                    process->set_owner_child_id(web_content_owner.client->child_id());
            },
            [&](WebWorkerOwner const& web_worker_owner) {
                process->set_owner_child_id(web_worker_owner.client->child_id());
            });
        if (auto const& worker_origin = inside_settings->origin(); !worker_origin.is_opaque() && !worker_origin.is_file_origin())
            process->set_site_url(URL::Parser::basic_parse(worker_origin.serialize()));
    }

    // NB: A worker's process reads local files as its owner's does. A worker of a file origin that local file content
    //     starts is local file content too.
    auto may_read_local_files = inside_settings->origin().is_file_origin()
        && owner.client.visit(
            [](WebContentOwner const& web_content_owner) {
                return web_content_owner.client && web_content_owner.client->may_read_local_files();
            },
            [&](WebWorkerOwner const& web_worker_owner) {
                for (auto const& [id, owner_agent] : m_agents) {
                    if (owner_agent.client.ptr() == web_worker_owner.client.ptr())
                        return owner_agent.may_read_local_files;
                }
                return false;
            });

    // AD-HOC: Seed worker_is_secure_context with the caller's value so reuse requests arriving before
    //         the worker finishes loading still get a mismatch check.
    //         worker_did_finish_loading_script overwrites this with the worker's actual value (which
    //         inherits from outside settings, so should match).
    WorkerAgent agent {
        .id = agent_id,
        .client = client,
        .agent_type = request.agent_type,
        .worker_type = request.type,
        .credentials = request.credentials,
        .extended_lifetime = request.extended_lifetime,
        .worker_is_secure_context = request.caller_is_secure_context,
        .is_private = is_private,
        .top_level_origin = top_level_origin,
        .shared_worker_key = {},
        .owners = move(owners),
        .outside_settings_owner = owner,
        .inside_settings = move(inside_settings),
        .may_read_local_files = may_read_local_files,
        .script_blob_url = {},
        .pending_start = {},
        .pending_shared_connections = {},
        .pending_policy_timeout = {},
    };

    // NB: The worker's URL was parsed with its blob URL entry, so revoking the URL must not stop the worker from
    //     fetching its script.
    if (auto session = client->session())
        agent.script_blob_url = BlobURLHandle::for_url(session->blob_url_store.ptr(), request.url);

    if (request.agent_type == Web::HTML::AgentType::SharedWorker) {
        agent.shared_worker_key = SharedWorkerKey {
            .is_private = is_private,
            .session_id = session_id,
            .storage_key = move(outside_storage_key),
            .url = request.url,
            .name = Utf16String::from_utf8(request.name),
            .top_level_site = network_isolation_top_level_site(*outside_settings),
            .has_cross_site_ancestor = has_cross_site_ancestor,
            .identity = identity,
        };
        m_shared_workers.set(*agent.shared_worker_key, agent_id);
    }

    agent.identity = identity;

    auto inside_origin = agent.inside_settings->origin();
    agent.pending_start = WorkerAgent::PendingStart {
        .request = move(request),
        .origin = move(inside_origin),
        .environment_id = move(environment_id),
    };
    m_agents.set(agent_id, move(agent));

    auto maybe_agent = m_agents.find(agent_id);
    VERIFY(maybe_agent != m_agents.end());
    if (!send_content_blocking_policy(maybe_agent->value, true)) {
        handle_content_blocking_policy_result(agent_id, maybe_agent->value.pending_policy_request_id, maybe_agent->value.pending_policy_revision, false, maybe_agent->value.pending_policy_tag_mask);
        return 0;
    }

    return agent_id;
}

void WorkerProcessManager::update_site_compatibility_data(JsonValue const& data)
{
    for (auto const& agent : m_agents)
        agent.value.client->async_set_site_compatibility_data(data);
}

void WorkerProcessManager::update_user_agent(String const& user_agent)
{
    for (auto const& agent : m_agents)
        agent.value.client->async_set_user_agent(user_agent);
}

void WorkerProcessManager::update_navigator_compatibility_mode(Web::NavigatorCompatibilityMode mode)
{
    for (auto const& agent : m_agents)
        agent.value.client->async_set_navigator_compatibility_mode(mode);
}

void WorkerProcessManager::update_preferred_languages(Vector<String> const& preferred_languages)
{
    for (auto const& agent : m_agents)
        agent.value.client->async_set_preferred_languages(preferred_languages);
}

void WorkerProcessManager::update_content_blocking_policy(bool include_rule_buffers, u64 policy_revision)
{
    (void)policy_revision;
    Vector<Web::HTML::WorkerAgentId> failed_agents;
    for (auto& entry : m_agents) {
        if (entry.value.closing)
            continue;
        if (!send_content_blocking_policy(entry.value, include_rule_buffers))
            failed_agents.append(entry.value.id);
    }
    for (auto agent_id : failed_agents) {
        auto agent = m_agents.find(agent_id);
        if (agent != m_agents.end())
            handle_content_blocking_policy_result(agent_id, agent->value.pending_policy_request_id, agent->value.pending_policy_revision, false, agent->value.pending_policy_tag_mask);
    }
}

void WorkerProcessManager::update_content_blocking_policy(BrowsingSession& session, bool include_rule_buffers)
{
    Vector<Web::HTML::WorkerAgentId> failed_agents;
    for (auto& entry : m_agents) {
        if (entry.value.closing || entry.value.client->session().ptr() != &session)
            continue;
        if (!send_content_blocking_policy(entry.value, include_rule_buffers))
            failed_agents.append(entry.value.id);
    }
    for (auto agent_id : failed_agents) {
        auto agent = m_agents.find(agent_id);
        if (agent != m_agents.end())
            handle_content_blocking_policy_result(agent_id, agent->value.pending_policy_request_id, agent->value.pending_policy_revision, false, agent->value.pending_policy_tag_mask);
    }
}

ContentBlockerSnapshotSyncState WorkerProcessManager::content_blocking_policy_sync_state(BrowsingSession const& session) const
{
    auto desired_revision = session.content_blocking_policy_revision();
    if (desired_revision != 0 && session.content_blocking_policy_degraded_revision() == desired_revision)
        return ContentBlockerSnapshotSyncState::Degraded;

    for (auto const& entry : m_agents) {
        auto const& agent = entry.value;
        auto agent_session = agent.client->session();
        if (!agent_session || agent_session->session_id() != session.session_id() || agent.closing)
            continue;
        if (agent.pending_policy_request_id != 0 || agent.applied_policy_revision != desired_revision)
            return ContentBlockerSnapshotSyncState::Updating;
    }
    return ContentBlockerSnapshotSyncState::Current;
}

bool WorkerProcessManager::send_content_blocking_policy(WorkerAgent& agent, bool include_rule_buffers)
{
    VERIFY(m_next_content_blocking_request_id < NumericLimits<u64>::max());
    auto request_id = ++m_next_content_blocking_request_id;
    if (agent.pending_policy_timeout)
        agent.pending_policy_timeout->stop();
    agent.pending_policy_request_id = request_id;
    auto session = agent.client->session();
    VERIFY(session);
    Application::the().ensure_content_blocker_snapshot_revision(*session);
    agent.pending_policy_revision = session->content_blocking_policy_revision();
    agent.pending_policy_tag_mask = Application::settings().content_blocker_social_embed_tag_mask();
    auto policy_revision = agent.pending_policy_revision;
    agent.pending_policy_timeout = Core::Timer::create_single_shot(worker_content_blocking_ack_timeout, [this, agent_id = agent.id, request_id, policy_revision, tag_mask = agent.pending_policy_tag_mask] {
        handle_content_blocking_policy_result(agent_id, request_id, policy_revision, false, tag_mask);
    });
    agent.pending_policy_timeout->start();

    if (!Application::the().send_content_blocking_policy_to_worker(*agent.client, request_id, policy_revision, include_rule_buffers)) {
        agent.pending_policy_timeout->stop();
        return false;
    }
    return true;
}

void WorkerProcessManager::worker_did_set_content_blocking_policy(Web::HTML::WorkerAgentId agent_id, u64 request_id, u64 policy_revision, bool accepted, u8 applied_tag_mask)
{
    handle_content_blocking_policy_result(agent_id, request_id, policy_revision, accepted, applied_tag_mask);
}

void WorkerProcessManager::handle_content_blocking_policy_result(Web::HTML::WorkerAgentId agent_id, u64 request_id, u64 policy_revision, bool accepted, u8 applied_tag_mask)
{
    auto maybe_agent = m_agents.find(agent_id);
    if (maybe_agent == m_agents.end())
        return;
    auto& agent = maybe_agent->value;
    if (agent.closing || agent.pending_policy_request_id != request_id || agent.pending_policy_revision != policy_revision)
        return;
    accepted = accepted && applied_tag_mask == agent.pending_policy_tag_mask;

    if (agent.pending_policy_timeout)
        agent.pending_policy_timeout->stop();
    agent.pending_policy_timeout = nullptr;
    agent.pending_policy_request_id = 0;

    if (!accepted) {
        if (auto session = agent.client->session())
            session->mark_content_blocking_policy_degraded(policy_revision);
        warnln("Terminating worker after content blocker policy rejection or acknowledgement timeout");
        agent.closing = true;
        forget_shared_worker_key(agent);
        auto owners = agent.owners;
        bool was_starting = agent.pending_start.has_value();
        for (auto const& owner : owners) {
            if (was_starting)
                notify_worker_script_load_failure(owner);
            else
                notify_worker_death(owner);
        }
        auto client = agent.client;
        client->terminate_process();
        remove_agent(agent_id, AgentRemovalCause::AgentTerminated);
        return;
    }

    agent.applied_policy_revision = policy_revision;

    if (agent.pending_start.has_value())
        start_worker_after_policy_acceptance(agent);
    else
        connect_pending_shared_workers(agent);
}

void WorkerProcessManager::start_worker_after_policy_acceptance(WorkerAgent& agent)
{
    VERIFY(agent.pending_start.has_value());
    auto start = agent.pending_start.release_value();
    agent.pending_start = {};
    auto& request = start.request;
    agent.client->async_start_worker(request.url, request.type, request.credentials, request.name, move(request.outside_port), move(request.outside_settings), request.agent_type, move(start.origin), move(start.environment_id));
    connect_pending_shared_workers(agent);
}

void WorkerProcessManager::connect_pending_shared_workers(WorkerAgent& agent)
{
    if (agent.pending_shared_connections.is_empty())
        return;
    auto pending_connections = move(agent.pending_shared_connections);
    agent.pending_shared_connections.clear();

    // 11.5.3. If workerIsSecureContext is not callerIsSecureContext, queue a global task on the DOM manipulation task
    //         source given worker's relevant global object to fire an event named error at worker and abort these steps.
    // NB: An owner queued while the worker was starting or taking a policy update is checked again here, against the
    //     worker's secure-context state as it is now, so no queued owner bypasses the check.
    Vector<Owner> rejected_owners;
    for (auto& pending : pending_connections) {
        if (agent.worker_is_secure_context.has_value() && *agent.worker_is_secure_context != pending.caller_is_secure_context) {
            notify_worker_script_load_failure(pending.owner);
            rejected_owners.append(move(pending.owner));
            continue;
        }
        agent.client->async_connect_shared_worker(move(pending.outside_port), move(pending.outside_settings));
    }
    if (rejected_owners.is_empty())
        return;

    agent.owners.remove_all_matching([&](Owner const& owner) {
        return any_of(rejected_owners, [&](Owner const& rejected_owner) { return is_same_owner(owner, rejected_owner); });
    });
    forget_removed_outside_settings_owner(agent);

    // NB: Every caller is done with the agent once its pending owners are connected, so it may go away here.
    if (agent.owners.is_empty())
        remove_agent(agent.id, AgentRemovalCause::OwnerSetEmptied);
}

void WorkerProcessManager::close_worker_agent(WebContentClient& client, Web::HTML::WorkerAgentId agent_id, Web::HTML::WorkerAgentOwnerToken owner_token)
{
    Owner identity {
        .client = WebContentOwner { .client = client },
        .token = owner_token,
    };
    remove_owner(agent_id, identity);
}

void WorkerProcessManager::close_worker_agent(WebWorkerClient& client, Web::HTML::WorkerAgentId agent_id, Web::HTML::WorkerAgentOwnerToken owner_token)
{
    Owner identity {
        .client = WebWorkerOwner { .client = client },
        .token = owner_token,
    };
    remove_owner(agent_id, identity);
}

void WorkerProcessManager::remove_web_content_owner(WebContentClient& client)
{
    Vector<Web::HTML::WorkerAgentId> agents_to_close;
    Vector<Web::HTML::WorkerAgentId> pending_starts_to_cancel;
    for (auto& entry : m_agents) {
        auto& agent = entry.value;
        agent.owners.remove_all_matching([&](Owner const& owner) {
            auto const* web_content_owner = owner.client.get_pointer<WebContentOwner>();
            return web_content_owner && web_content_owner->client.ptr() == &client;
        });
        agent.pending_shared_connections.remove_all_matching([&](WorkerAgent::PendingSharedConnection const& pending) {
            auto const* web_content_owner = pending.owner.client.get_pointer<WebContentOwner>();
            return web_content_owner && web_content_owner->client.ptr() == &client;
        });
        forget_removed_outside_settings_owner(agent);
        if (agent.pending_start.has_value() && !agent.outside_settings_owner.has_value() && !agent.owners.is_empty())
            pending_starts_to_cancel.append(agent.id);
        else if (agent.owners.is_empty())
            agents_to_close.append(agent.id);
    }

    for (auto agent_id : pending_starts_to_cancel)
        cancel_pending_start_after_owner_disconnect(agent_id);
    for (auto agent_id : agents_to_close)
        remove_agent(agent_id, AgentRemovalCause::OwnerSetEmptied);
}

void WorkerProcessManager::remove_web_worker_owner(WebWorkerClient& client)
{
    Vector<Web::HTML::WorkerAgentId> agents_to_close;
    Vector<Web::HTML::WorkerAgentId> pending_starts_to_cancel;
    for (auto& entry : m_agents) {
        auto& agent = entry.value;
        agent.owners.remove_all_matching([&](Owner const& owner) {
            auto const* web_worker_owner = owner.client.get_pointer<WebWorkerOwner>();
            return web_worker_owner && web_worker_owner->client.ptr() == &client;
        });
        agent.pending_shared_connections.remove_all_matching([&](WorkerAgent::PendingSharedConnection const& pending) {
            auto const* web_worker_owner = pending.owner.client.get_pointer<WebWorkerOwner>();
            return web_worker_owner && web_worker_owner->client.ptr() == &client;
        });
        forget_removed_outside_settings_owner(agent);
        if (agent.pending_start.has_value() && !agent.outside_settings_owner.has_value() && !agent.owners.is_empty())
            pending_starts_to_cancel.append(agent.id);
        else if (agent.owners.is_empty())
            agents_to_close.append(agent.id);
    }

    for (auto agent_id : pending_starts_to_cancel)
        cancel_pending_start_after_owner_disconnect(agent_id);
    for (auto agent_id : agents_to_close)
        remove_agent(agent_id, AgentRemovalCause::OwnerSetEmptied);
}

// https://html.spec.whatwg.org/multipage/web-messaging.html#dom-broadcastchannel-postmessage
// NB: The processes holding the destinations of step 6 are those hosting an environment whose storage key is
//     sourceStorageKey. Each finds the destinations among its own BroadcastChannel objects.
void WorkerProcessManager::post_broadcast_channel_message(Web::HTML::PostedBroadcastChannelMessage posted_message, CanonicalEnvironmentSettingsObject const& source_settings, pid_t source_process_id, IsPrivate is_private)
{
    // 4. Let sourceOrigin be this's relevant settings object's origin.
    // 5. Let sourceStorageKey be the result of running obtain a storage key for non-storage purposes with this's relevant
    //    settings object.
    // NB: The process posting the message names this's relevant settings object.
    auto source_storage_key = obtain_a_storage_key_for_non_storage_purposes(source_settings);
    Web::HTML::BroadcastChannelMessage message {
        .storage_key = source_storage_key,
        .channel_name = move(posted_message.channel_name),
        .source_origin = source_settings.origin(),
        .serialized_message = move(posted_message.serialized_message),
        .shared_buffers = move(posted_message.shared_buffers),
        .source_process_id = source_process_id,
        .source_channel_id = posted_message.source_channel_id,
    };

    WebContentClient::for_each_client([&](auto& client) {
        if (client.pid() == source_process_id || client.is_private() != is_private)
            return IterationDecision::Continue;
        if (client.hosts_an_environment_with_storage_key(source_storage_key))
            client.async_broadcast_channel_message(message);
        return IterationDecision::Continue;
    });

    for (auto& entry : m_agents) {
        auto& agent = entry.value;
        if (agent.client->pid() == source_process_id || agent.is_private != is_private)
            continue;
        if (obtain_a_storage_key_for_non_storage_purposes(*agent.inside_settings) == source_storage_key)
            agent.client->async_broadcast_channel_message(message);
    }
}

void WorkerProcessManager::for_each_request_server_site_bindings(Function<IterationDecision(RequestServerSiteBindings&)> const& callback)
{
    for (auto& entry : m_agents) {
        if (callback(entry.value.client->request_server_site_bindings()) == IterationDecision::Break)
            return;
    }
}

ErrorOr<void> WorkerProcessManager::simulate_request_server_connection_loss_for_testing(WebContentClient& owner, Web::PageId page_id)
{
    auto is_owned_by_page = [&](WorkerAgent const& agent) {
        return any_of(agent.owners, [&](Owner const& candidate) {
            auto const* web_content_owner = candidate.client.get_pointer<WebContentOwner>();
            return web_content_owner && web_content_owner->client.ptr() == &owner && web_content_owner->page_id == page_id;
        });
    };

    Vector<NonnullRefPtr<WebWorkerClient>> clients;
    for (auto& entry : m_agents) {
        auto& agent = entry.value;
        if (agent.client->is_open() && is_owned_by_page(agent))
            clients.append(agent.client);
    }

    for (auto& client : clients) {
        auto& bindings = client->request_server_site_bindings();
        Vector<Optional<Utf16String>> top_level_sites { OptionalNone {} };
        for (auto& top_level_site : bindings.top_level_sites())
            top_level_sites.append(move(top_level_site));

        for (auto const& top_level_site : top_level_sites) {
            auto request_server_connection = TRY(bindings.replace_client(top_level_site));
            auto response = client->send_sync_but_allow_failure<Messages::WebWorkerServer::SimulateRequestServerConnectionLossAndReconnectForTesting>(move(request_server_connection.handle), request_server_connection.client_id, top_level_site);
            if (!response)
                return Error::from_string_literal("WebWorker disconnected while reconnecting to RequestServer");
        }
    }

    return {};
}

void WorkerProcessManager::notify_worker_script_load_failure(Owner const& owner)
{
    owner.client.visit(
        [&](WebContentOwner const& web_content_owner) {
            if (web_content_owner.client)
                web_content_owner.client->async_did_worker_agent_fail_loading_script(owner.token);
        },
        [&](WebWorkerOwner const& web_worker_owner) {
            web_worker_owner.client->async_did_worker_agent_fail_loading_script(owner.token);
        });
}

void WorkerProcessManager::notify_worker_exception(Owner const& owner, Utf16String const& message, Utf16String const& filename, u32 lineno, u32 colno)
{
    owner.client.visit(
        [&](WebContentOwner const& web_content_owner) {
            if (web_content_owner.client)
                web_content_owner.client->async_did_worker_agent_report_exception(owner.token, message, filename, lineno, colno);
        },
        [&](WebWorkerOwner const& web_worker_owner) {
            web_worker_owner.client->async_did_worker_agent_report_exception(owner.token, message, filename, lineno, colno);
        });
}

void WorkerProcessManager::notify_worker_content_security_policy_violation(Owner const& owner, u64 policy_index, String const& effective_directive, URL::URL const& resource)
{
    owner.client.visit(
        [&](WebContentOwner const& web_content_owner) {
            if (web_content_owner.client)
                web_content_owner.client->async_did_worker_agent_report_content_security_policy_violation(owner.token, policy_index, effective_directive, resource);
        },
        [&](WebWorkerOwner const& web_worker_owner) {
            web_worker_owner.client->async_did_worker_agent_report_content_security_policy_violation(owner.token, policy_index, effective_directive, resource);
        });
}

void WorkerProcessManager::notify_worker_close(Owner const& owner)
{
    owner.client.visit(
        [&](WebContentOwner const& web_content_owner) {
            if (web_content_owner.client)
                web_content_owner.client->async_did_worker_agent_close(owner.token);
        },
        [&](WebWorkerOwner const& web_worker_owner) {
            web_worker_owner.client->async_did_worker_agent_close(owner.token);
        });
}

void WorkerProcessManager::notify_worker_death(Owner const& owner)
{
    owner.client.visit(
        [&](WebContentOwner const& web_content_owner) {
            if (web_content_owner.client)
                web_content_owner.client->async_did_worker_agent_die(owner.token);
        },
        [&](WebWorkerOwner const& web_worker_owner) {
            web_worker_owner.client->async_did_worker_agent_die(owner.token);
        });
}

void WorkerProcessManager::worker_did_finish_loading_script(Web::HTML::WorkerAgentId agent_id, bool worker_is_secure_context)
{
    auto maybe_agent = m_agents.find(agent_id);
    if (maybe_agent == m_agents.end())
        return;

    auto& agent = maybe_agent->value;
    agent.worker_is_secure_context = worker_is_secure_context;
    agent.script_blob_url = {};
    agent.outside_settings_owner = {};
}

void WorkerProcessManager::worker_did_fail_loading_script(Web::HTML::WorkerAgentId agent_id)
{
    auto maybe_agent = m_agents.find(agent_id);
    if (maybe_agent == m_agents.end())
        return;

    auto& agent = maybe_agent->value;
    if (agent.closing)
        return;

    agent.closing = true;
    agent.outside_settings_owner = {};
    auto owners = agent.owners;
    for (auto const& owner : owners)
        notify_worker_script_load_failure(owner);

    Core::deferred_invoke([this, agent_id] {
        remove_agent(agent_id, AgentRemovalCause::AgentTerminated);
    });
}

void WorkerProcessManager::worker_did_report_exception(Web::HTML::WorkerAgentId agent_id, Utf16String message, Utf16String filename, u32 lineno, u32 colno)
{
    auto maybe_agent = m_agents.find(agent_id);
    if (maybe_agent == m_agents.end())
        return;

    for (auto const& owner : maybe_agent->value.owners)
        notify_worker_exception(owner, message, filename, lineno, colno);
}

void WorkerProcessManager::worker_did_report_outside_settings_content_security_policy_violation(Web::HTML::WorkerAgentId agent_id, u64 policy_index, String effective_directive, URL::URL resource)
{
    auto maybe_agent = m_agents.find(agent_id);
    if (maybe_agent == m_agents.end())
        return;

    // NB: Only the worker's script fetch uses outside settings as its client, so its violations are only reported
    //     until that fetch completes, and only to the owner that started the worker, while it still owns it.
    auto const& agent = maybe_agent->value;
    if (agent.closing || !agent.outside_settings_owner.has_value())
        return;
    notify_worker_content_security_policy_violation(*agent.outside_settings_owner, policy_index, effective_directive, resource);
}

void WorkerProcessManager::worker_did_close(Web::HTML::WorkerAgentId agent_id)
{
    auto maybe_agent = m_agents.find(agent_id);
    if (maybe_agent == m_agents.end())
        return;

    auto& agent = maybe_agent->value;
    if (agent.closing)
        return;

    agent.closing = true;
    auto owners = agent.owners;
    for (auto const& owner : owners)
        notify_worker_close(owner);

    Core::deferred_invoke([this, agent_id] {
        remove_agent(agent_id, AgentRemovalCause::AgentTerminated);
    });
}

void WorkerProcessManager::worker_did_die(Web::HTML::WorkerAgentId agent_id)
{
    auto maybe_agent = m_agents.find(agent_id);
    if (maybe_agent == m_agents.end())
        return;

    // A close we initiated is expected to drop the connection; any other loss must not look like a clean close.
    auto& agent = maybe_agent->value;
    if (agent.closing) {
        worker_did_close(agent_id);
        return;
    }

    agent.closing = true;
    auto owners = agent.owners;
    for (auto const& owner : owners)
        notify_worker_death(owner);

    Core::deferred_invoke([this, agent_id] {
        remove_agent(agent_id, AgentRemovalCause::AgentTerminated);
    });
}

void WorkerProcessManager::worker_did_request_file(Web::HTML::WorkerAgentId agent_id, ByteString path, i32 request_id)
{
    auto maybe_agent = m_agents.find(agent_id);
    if (maybe_agent == m_agents.end())
        return;

    // NB: As a page's, a worker's process reads a local file only through this broker, and only local file content may.
    auto& client = maybe_agent->value.client;
    if (!maybe_agent->value.may_read_local_files) {
        client->async_handle_file_return(EACCES, {}, request_id);
        return;
    }

    auto file = open_local_file_for_renderer(path);
    if (file.is_error())
        client->async_handle_file_return(file.error().code(), {}, request_id);
    else
        client->async_handle_file_return(0, file.release_value(), request_id);
}

void WorkerProcessManager::remove_agent(Web::HTML::WorkerAgentId agent_id, AgentRemovalCause cause)
{
    auto maybe_agent = m_agents.find(agent_id);
    if (maybe_agent == m_agents.end())
        return;

    // A worker still reachable from an owner is actively needed, and closing it here would be the
    // wrapper-lifetime bug this ownership model exists to prevent.
    if (cause == AgentRemovalCause::OwnerSetEmptied)
        VERIFY(maybe_agent->value.owners.is_empty());

    auto agent = move(maybe_agent->value);
    m_agents.remove(agent_id);

    forget_shared_worker_key(agent);

    agent.closing = true;
    if (!agent.client->is_open())
        return;
    agent.client->async_close_worker();

    // NB: A worker busy running script handles no request to close, so its process is terminated if it has not exited
    //     in time. Until it exits, it counts toward the workers of its top-level site.
    auto termination_timer = Core::Timer::create_single_shot(worker_exit_grace_period, [client = agent.client] {
        if (client->is_open())
            client->terminate_process();
    });
    termination_timer->start();
    m_exiting_workers.append({ agent.client, agent.is_private, move(agent.top_level_origin), move(termination_timer) });
}

void WorkerProcessManager::worker_process_did_exit(WebWorkerClient& client)
{
    Vector<ExitingWorker> exited_workers;
    for (size_t i = m_exiting_workers.size(); i > 0; --i) {
        if (m_exiting_workers[i - 1].client.ptr() == &client)
            exited_workers.append(m_exiting_workers.take(i - 1));
    }
    // NB: The client is still tearing down its connection, so the last references to it go once it is done.
    Core::deferred_invoke([exited_workers = move(exited_workers)] { });
}

bool WorkerProcessManager::is_same_owner(Owner const& owner, Owner const& identity)
{
    if (owner.token != identity.token)
        return false;

    if (auto const* incoming = identity.client.get_pointer<WebContentOwner>()) {
        auto const* candidate = owner.client.get_pointer<WebContentOwner>();
        return candidate && candidate->client.ptr() == incoming->client.ptr();
    }
    if (auto const* incoming = identity.client.get_pointer<WebWorkerOwner>()) {
        auto const* candidate = owner.client.get_pointer<WebWorkerOwner>();
        return candidate && candidate->client.ptr() == incoming->client.ptr();
    }
    return false;
}

void WorkerProcessManager::forget_removed_outside_settings_owner(WorkerAgent& agent)
{
    if (!agent.outside_settings_owner.has_value())
        return;
    if (!any_of(agent.owners, [&](Owner const& owner) { return is_same_owner(owner, *agent.outside_settings_owner); }))
        agent.outside_settings_owner = {};
}

void WorkerProcessManager::remove_owner(Web::HTML::WorkerAgentId agent_id, Owner const& identity)
{
    auto maybe_agent = m_agents.find(agent_id);
    if (maybe_agent == m_agents.end())
        return;

    auto& agent = maybe_agent->value;
    auto agent_owned_by_specified_owner = agent.owners.remove_all_matching([&](Owner const& owner) {
        return is_same_owner(owner, identity);
    });
    agent.pending_shared_connections.remove_all_matching([&](WorkerAgent::PendingSharedConnection const& pending) {
        return is_same_owner(pending.owner, identity);
    });
    forget_removed_outside_settings_owner(agent);

    if (!agent_owned_by_specified_owner)
        return;

    if (agent.pending_start.has_value() && !agent.outside_settings_owner.has_value() && !agent.owners.is_empty())
        cancel_pending_start_after_owner_disconnect(agent_id);
    else if (agent.owners.is_empty())
        remove_agent(agent_id, AgentRemovalCause::OwnerSetEmptied);
    else if (agent.agent_type == Web::HTML::AgentType::DedicatedWorker)
        remove_agent(agent_id, AgentRemovalCause::AgentTerminated);
}

// NB: A closing shared worker's removal may be deferred, and a new worker with the same key may have taken its place in
//     the meantime, so only the entry that still names this agent is removed.
void WorkerProcessManager::forget_shared_worker_key(WorkerAgent const& agent)
{
    if (!agent.shared_worker_key.has_value())
        return;
    auto shared_worker_id = m_shared_workers.get(*agent.shared_worker_key);
    if (shared_worker_id.has_value() && *shared_worker_id == agent.id)
        m_shared_workers.remove(*agent.shared_worker_key);
}

void WorkerProcessManager::cancel_pending_start_after_owner_disconnect(Web::HTML::WorkerAgentId agent_id)
{
    auto maybe_agent = m_agents.find(agent_id);
    if (maybe_agent == m_agents.end() || !maybe_agent->value.pending_start.has_value())
        return;

    auto& agent = maybe_agent->value;
    agent.closing = true;
    if (agent.pending_policy_timeout)
        agent.pending_policy_timeout->stop();
    agent.pending_policy_request_id = 0;
    forget_shared_worker_key(agent);
    for (auto const& owner : agent.owners)
        notify_worker_script_load_failure(owner);
    auto client = agent.client;
    client->terminate_process();
    remove_agent(agent_id, AgentRemovalCause::AgentTerminated);
}

Optional<u64> WorkerProcessManager::exclusive_performance_owner(pid_t pid) const
{
    HashTable<Web::HTML::WorkerAgentId> visiting;
    Function<Optional<u64>(WorkerAgent const&)> resolve = [&](WorkerAgent const& agent) -> Optional<u64> {
        if (agent.closing || visiting.contains(agent.id))
            return {};
        visiting.set(agent.id);
        ScopeGuard remove_visit = [&] { visiting.remove(agent.id); };
        Optional<u64> result;
        for (auto const& owner : agent.owners) {
            auto id = owner.client.visit(
                [&](WebContentOwner const& content) -> Optional<u64> {
                if (!content.client)
                    return {};
                auto* page = content.client->page(content.page_id);
                if (!page)
                    return {};
                return page->view().view_id(); },
                [&](WebWorkerOwner const& worker) -> Optional<u64> {
                for (auto const& candidate : m_agents) {
                    if (candidate.value.client.ptr() == worker.client.ptr())
                        return resolve(candidate.value);
                }
                return {}; });
            if (!id.has_value() || (result.has_value() && *result != *id))
                return {};
            result = id;
        }
        return result;
    };
    for (auto const& agent : m_agents) {
        if (agent.value.client->pid() == pid)
            return resolve(agent.value);
    }
    return {};
}

}
