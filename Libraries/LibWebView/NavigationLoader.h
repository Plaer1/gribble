/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Function.h>
#include <AK/Optional.h>
#include <AK/OwnPtr.h>
#include <AK/RefCounted.h>
#include <AK/RefPtr.h>
#include <AK/String.h>
#include <AK/Utf16String.h>
#include <AK/WeakPtr.h>
#include <AK/Weakable.h>
#include <LibHTTP/Forward.h>
#include <LibRequests/Forward.h>
#include <LibRequests/Request.h>
#include <LibWebCommon/HTML/NavigationPopulationRequest.h>
#include <LibWebCommon/HTML/Scripting/EnvironmentId.h>
#include <LibWebView/BrowsingSession.h>
#include <LibWebView/Export.h>
#include <LibWebView/Forward.h>
#include <LibWebView/RequestServerManager.h>

namespace WebView {

// UI-process owner of navigation population state. It keeps the pending entry
// and response body alive while the document host is being selected.
class WEBVIEW_API NavigationLoader final
    : public RefCounted<NavigationLoader>
    , public Weakable<NavigationLoader> {
public:
    AK_ALLOC_WITH_KMALLOC;

    static NonnullRefPtr<NavigationLoader> create(BrowsingSession& source_session, Web::HTML::NavigationPopulationRequest request);
    static NonnullRefPtr<NavigationLoader> create(BrowsingSession& source_session, Web::HTML::NavigationPopulationRequest request, RefPtr<BrowserOwnedNavigation> browser_owned_navigation);

    ~NavigationLoader();

    struct ResponseDocument {
        // Created for inline content that doesn't have a DOM: the error page for a failed navigation.
        bool is_inline_content { false };
        Web::HTML::OpenerPolicyEnforcementResult coop_enforcement_result;
        URL::URL response_url;
        Optional<URL::URL> request_current_url;
        URL::Origin origin;
        Web::HTML::OpenerPolicy opener_policy;
        // The embedder policy of navigationParams's policy container.
        Web::HTML::EmbedderPolicy embedder_policy;
        Web::HTML::SandboxingFlagSet final_sandboxing_flag_set {};
        // The id of the window environment a process created the document with before the UI process heard of it.
        Optional<Web::HTML::EnvironmentId> environment_id;
        Web::HTML::CrossProcessId document_id;
        // The permissions policy created for navigationParams in the UI process, if it handled them.
        Optional<Web::PermissionsPolicy::PermissionsPolicy> permissions_policy {};
        Optional<String> document_identity {};
    };
    struct ServerResponseObservation {
        // The URL on the RequestServer Request that produced this leased response head.
        // This is lease metadata, not the Fetch response URL list or an authenticated navigation destination.
        URL::URL server_request_url;
        Optional<u32> status_code;
    };
    Optional<ResponseDocument> response_document() const;
    Optional<ServerResponseObservation> const& server_response_observation() const { return m_server_response_observation; }
    RefPtr<BrowserOwnedNavigation> browser_owned_navigation() const;
    bool response_is_browser_owned() const { return m_response_is_browser_owned; }
    void set_document(CanonicalDocument&, CanonicalNavigable const&);

    ErrorOr<void> did_finish_navigation_params_creation(Web::HTML::NavigationPopulationResult);
    void acquire_response_body(Function<void(bool)> completion_steps);
    void obtain_the_response_policies(CanonicalNavigable const&);
    void check_the_responses_adherence_to_its_embedder_policy(CanonicalNavigable const&);
    // Moves the response to the document host's RequestServer for its top-level site, if different.
    void move_response_body_to(WebContentClient& host_client, Function<void(bool)> completion_steps);
    bool response_body_matches(int request_server_client_id, u64 request_server_request_id) const;
    Web::HTML::NavigationPopulationRequest const& request() const { return m_request; }
    Web::HTML::NavigationPopulationResult const& result() const;
    Web::HTML::NavigationPopulationResult take_result();
    void reclaim_response_body_after_failed_handoff();

    static void discard(BrowsingSession& source_session, Web::HTML::NavigationPopulationResult&);

private:
    NavigationLoader(BrowsingSession& source_session, Web::HTML::NavigationPopulationRequest request, RefPtr<BrowserOwnedNavigation> browser_owned_navigation);

    void determine_the_origin_of_the_response();
    void did_acquire(bool succeeded);
    void set_response_body_callbacks(Requests::Request&);
    void release_response_body();

    WeakPtr<BrowsingSession> m_source_session;
    Web::HTML::NavigationPopulationRequest m_request;
    RefPtr<BrowserOwnedNavigation> m_browser_owned_navigation;
    WeakPtr<CanonicalDocument> m_associated_document;
    bool m_response_is_browser_owned { false };
    Optional<Web::HTML::NavigationPopulationResult> m_result;
    RefPtr<Requests::Request> m_response_body_request;
    RefPtr<HTTP::HeaderList> m_response_header_list;
    Optional<ServerResponseObservation> m_server_response_observation;
    RefPtr<RequestServerInstance> m_response_body_request_server;
    Optional<int> m_response_body_request_server_client_id;
    Optional<u64> m_response_body_request_server_request_id;
    // The top-level site of the document the response creates.
    Optional<Utf16String> m_top_level_site;
    bool m_response_body_was_handed_off { false };
    Function<void(bool)> m_completion_steps;
};

}
