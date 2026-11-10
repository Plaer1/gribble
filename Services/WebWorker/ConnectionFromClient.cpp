/*
 * Copyright (c) 2023, Andrew Kaster <akaster@serenityos.org>
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <LibCompositing/FontServiceClient.h>
#include <LibCore/Process.h>
#include <LibWeb/Compositor/CompositorConnection.h>
#include <LibWeb/DOMURL/DOMURL.h>
#include <LibWeb/FileAPI/BlobURLStore.h>
#include <LibWeb/HTML/BroadcastChannel.h>
#include <LibWeb/HTML/WorkerAgentParent.h>
#include <LibWeb/Identity/RuntimeIdentity.h>
#include <LibWeb/Loader/ContentBlocker.h>
#include <LibWeb/Loader/LoaderConfig.h>
#include <LibWeb/Loader/ResourceLoader.h>
#include <LibWeb/Platform/FontPlugin.h>
#include <WebWorker/ConnectionFromClient.h>
#include <WebWorker/PageHost.h>
#include <WebWorker/WorkerHost.h>

namespace WebWorker {

void ConnectionFromClient::connect_to_request_server(IPC::TransportHandle handle, int client_id, Optional<Utf16String> top_level_site)
{
    if (on_request_server_connection)
        on_request_server_connection(handle, client_id, top_level_site);

    // A real connection loss defers this callback. Exercise the case where the replacement connection arrives before
    // that deferred callback runs.
    if (auto request_server_died_callback = move(m_request_server_died_callback_for_testing))
        request_server_died_callback();
}

void ConnectionFromClient::simulate_request_server_connection_loss_and_reconnect_for_testing(IPC::TransportHandle replacement_handle, int client_id, Optional<Utf16String> top_level_site)
{
    if (auto disconnected_client = Web::ResourceLoader::the().take_client_for_testing(top_level_site))
        m_request_server_died_callback_for_testing = move(disconnected_client->on_request_server_died);

    connect_to_request_server(move(replacement_handle), client_id, move(top_level_site));
}

void ConnectionFromClient::connect_to_image_decoder(IPC::TransportHandle handle)
{
    if (on_image_decoder_connection)
        on_image_decoder_connection(handle);
}

ErrorOr<NonnullOwnPtr<IPC::Transport>> ConnectionFromClient::request_media_server_transport()
{
    auto response = send_sync_but_allow_failure<Messages::WebWorkerClient::RequestMediaServerConnection>();
    if (!response || !response->handle().has_value())
        return Error::from_string_literal("The Browser did not connect a media server");
    return response->take_handle()->create_transport();
}

void ConnectionFromClient::connect_to_compositor(IPC::TransportHandle handle)
{
    auto transport = MUST(handle.create_transport());
    m_compositor_connection = adopt_ref(*new Web::Compositor::CompositorConnection(move(transport)));
    m_compositor_connection->on_compositor_lost = [this] {
        m_page_host->compositor_process_lost();
    };

    m_page_host->ensure_compositor_host();
}

Web::Compositor::CompositorConnection* ConnectionFromClient::compositor_process_connection() const
{
    if (!m_compositor_connection || !m_compositor_connection->is_open())
        return nullptr;
    return m_compositor_connection.ptr();
}

void ConnectionFromClient::set_system_font_family(String family)
{
    Web::Platform::FontPlugin::the().set_system_font_family(FlyString { family });
}

void ConnectionFromClient::set_site_compatibility_data(JsonValue data)
{
    auto parsed_data = Web::SiteCompatibilityData::from_json(data);
    if (parsed_data.is_error()) {
        warnln("Ignoring invalid site compatibility data: {}", parsed_data.error());
        return;
    }
    Web::set_site_compatibility_data(parsed_data.release_value());
}

void ConnectionFromClient::set_user_agent(String user_agent)
{
    Web::update_loader_config([&](auto& config) { config.user_agent = move(user_agent); });
}

void ConnectionFromClient::set_navigator_compatibility_mode(Web::NavigatorCompatibilityMode mode)
{
    Web::ResourceLoader::the().set_navigator_compatibility_mode(mode);
}

// A worker presents the identity the browser resolved for the environment that created it, whatever its own URL.
void ConnectionFromClient::set_identity(String encoded_identity)
{
    RefPtr<Web::Identity::SharedDocumentIdentity const> identity;
    if (!encoded_identity.is_empty()) {
        auto decoded = Web::Identity::DocumentIdentityCodec::decode(encoded_identity);
        if (decoded.is_error())
            warnln("Ignoring an invalid worker identity: {}", decoded.error());
        else
            identity = adopt_ref(*new Web::Identity::SharedDocumentIdentity(decoded.release_value()));
    }
    Web::Identity::set_identity_resolver([identity = move(identity)](Web::Page&, URL::URL const&) {
        return identity;
    });
}

void ConnectionFromClient::set_preferred_languages(Vector<String> preferred_languages)
{
    Web::update_loader_config([&](auto& config) { config.preferred_languages = move(preferred_languages); });
}

void ConnectionFromClient::set_content_blocking_policy(u64 request_id, u64 policy_revision, bool update_rule_buffers, Core::AnonymousBuffer patterns_buffer, Core::AnonymousBuffer resource_pack_buffer, Core::AnonymousBuffer dynamic_rules_buffer, bool enabled, Vector<String> disabled_sites, u8 active_tag_mask)
{
    if (request_id == 0 || request_id <= m_last_content_blocking_request_id || policy_revision < m_last_content_blocking_policy_revision) {
        async_did_set_content_blocking_policy(request_id, policy_revision, false, Web::ContentBlocker::the().active_social_embed_tag_mask());
        return;
    }
    m_last_content_blocking_request_id = request_id;
    m_last_content_blocking_policy_revision = policy_revision;

    bool accepted = true;
    if (update_rule_buffers) {
        auto& blocker = Web::ContentBlocker::the();
        auto had_cosmetic_rules = blocker.has_cosmetic_rules();
        auto result = blocker.set_policy_from_source_bundle(patterns_buffer.bytes(), resource_pack_buffer.bytes(), dynamic_rules_buffer.bytes(), false, active_tag_mask);
        if (result.is_error()) {
            dbgln("Rejected worker content blocker policy: {}", result.error());
            accepted = false;
        } else if (had_cosmetic_rules || blocker.has_cosmetic_rules()) {
            m_page_host->page().invalidate_user_style();
        }
    } else if (active_tag_mask != Web::ContentBlocker::the().active_social_embed_tag_mask()) {
        accepted = false;
    }

    if (accepted)
        m_page_host->page().set_content_blocking_policy(enabled, disabled_sites);
    async_did_set_content_blocking_policy(request_id, policy_revision, accepted, Web::ContentBlocker::the().active_social_embed_tag_mask());
}

void ConnectionFromClient::close_worker()
{
    async_did_close_worker();

    // FIXME: Invoke a worker shutdown operation that implements the spec
    m_worker_host = nullptr;

    die();
}

void ConnectionFromClient::die()
{
    // FIXME: When handling multiple workers in the same process,
    //     this logic needs to be smarter (only when all workers are dead, etc).
    Core::Process::terminate_immediately(0);
}

void ConnectionFromClient::request_file(Web::FileRequest request)
{
    auto request_id = ++last_id;

    auto path = request.path();
    m_requested_files.set(request_id, move(request));
    async_did_request_file(path, request_id);
}

void ConnectionFromClient::blob_url_entry_removed(Utf16String url)
{
    if (auto url_record = Web::DOMURL::parse(url.utf16_view()); url_record.has_value())
        Web::FileAPI::remove_entry_from_blob_url_store(*url_record);
}

ConnectionFromClient::ConnectionFromClient(NonnullOwnPtr<IPC::Transport> transport, bool enable_test_mode)
    : IPC::ConnectionFromClient<WebWorkerClientEndpoint, WebWorkerServerEndpoint>(*this, move(transport), 1)
    , m_page_host(PageHost::create(*this))
    , m_enable_test_mode(enable_test_mode)
{
    // The UI process spawned this process to run one worker agent, and die() ends it. So, once the UI process has
    // closed the connection — e.g. because the page terminated the worker while this process was still starting — shut
    // down right away, rather than handle startup messages and make sync requests on a closed connection.
    set_peer_owns_this_process(true);
}

ConnectionFromClient::~ConnectionFromClient() = default;

void ConnectionFromClient::set_font_service(IPC::TransportHandle handle, IPC::File catalog, u64 catalog_size, u64 generation)
{
    auto* font_provider = MUST(Compositing::install_font_service(move(handle), move(catalog), catalog_size, generation));
    Web::Platform::FontPlugin::install(*new Web::Platform::FontPlugin(m_enable_test_mode, font_provider));
}

Web::Page& ConnectionFromClient::page()
{
    return m_page_host->page();
}

Web::Page const& ConnectionFromClient::page() const
{
    return m_page_host->page();
}

void ConnectionFromClient::start_worker(URL::URL url, Web::HTML::WorkerType type, Web::HTML::RequestCredentials credentials, String name, Web::HTML::TransferDataEncoder implicit_port, Web::HTML::SerializedEnvironmentSettingsObject outside_settings, Web::HTML::AgentType agent_type, URL::Origin origin, Web::HTML::EnvironmentId environment_id)
{
    m_worker_host = make_ref_counted<WorkerHost>(move(url), type, move(name));

    bool const is_shared = agent_type == Web::HTML::AgentType::SharedWorker;
    VERIFY(is_shared || agent_type == Web::HTML::AgentType::DedicatedWorker);

    // FIXME: Add an assertion that the agent_type passed here is the same that was passed at process creation to initialize_main_thread_vm()

    m_worker_host->run(page(), move(implicit_port), outside_settings, credentials, is_shared, move(origin), move(environment_id));
}

void ConnectionFromClient::connect_shared_worker(Web::HTML::TransferDataEncoder message_port, Web::HTML::SerializedEnvironmentSettingsObject outside_settings)
{
    if (!m_worker_host)
        return;
    m_worker_host->connect_shared_worker(move(message_port), move(outside_settings));
}

void ConnectionFromClient::handle_file_return(i32 error, Optional<IPC::File> file, i32 request_id)
{
    auto file_request = m_requested_files.take(request_id);

    VERIFY(file_request.has_value());
    VERIFY(file_request.value().on_file_request_finish);

    file_request.value().on_file_request_finish(error != 0 ? Error::from_errno(error) : ErrorOr<i32> { file->take_fd() });
}

void ConnectionFromClient::did_worker_agent_fail_loading_script(Web::HTML::WorkerAgentOwnerToken owner_token)
{
    Web::HTML::WorkerAgentParent::did_fail_loading_worker_script(owner_token);
}

void ConnectionFromClient::did_worker_agent_report_exception(Web::HTML::WorkerAgentOwnerToken owner_token, Utf16String message, Utf16String filename, u32 lineno, u32 colno)
{
    Web::HTML::WorkerAgentParent::did_report_worker_exception(owner_token, move(message), move(filename), lineno, colno);
}

void ConnectionFromClient::did_worker_agent_report_content_security_policy_violation(Web::HTML::WorkerAgentOwnerToken owner_token, u64 policy_index, String effective_directive, URL::URL resource)
{
    Web::HTML::WorkerAgentParent::did_report_content_security_policy_violation(owner_token, policy_index, move(effective_directive), move(resource));
}

void ConnectionFromClient::did_worker_agent_close(Web::HTML::WorkerAgentOwnerToken owner_token)
{
    Web::HTML::WorkerAgentParent::did_close_worker(owner_token);
}

void ConnectionFromClient::did_worker_agent_die(Web::HTML::WorkerAgentOwnerToken owner_token)
{
    Web::HTML::WorkerAgentParent::did_worker_agent_die(owner_token);
}

void ConnectionFromClient::broadcast_channel_message(Web::HTML::BroadcastChannelMessage message)
{
    Web::HTML::BroadcastChannel::deliver_message_locally(message);
}

}
