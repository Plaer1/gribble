/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

//! Browser-owned requests carry a restricted transfer lease until the UI makes a routing decision.
use super::*;
use crate::ipc_types::{HTTP_NetworkIsolationKey, Requests_CacheState};
use libhttp_rust::cache::CacheMode;
use liburl_rust::origin::Origin;
use request_server::messages::{
    BrowserNavigationMetadataResponse as Metadata, StartBrowserNavigation, StartBrowserNavigationResponse,
};

pub(super) struct Navigation {
    pub consumer: i32,
    pub final_client: Option<i32>,
    pub final_adopted: bool,
    pub redirect: Option<Metadata>,
    key: HTTP_NetworkIsolationKey,
    timer: tokio::task::JoinHandle<()>,
}

impl Drop for Navigation {
    fn drop(&mut self) {
        self.timer.abort();
    }
}

impl Server {
    fn navigation_target(&self, id: i32, key: &HTTP_NetworkIsolationKey) -> bool {
        self.clients.borrow().get(&id).is_some_and(|client| {
            !client.is_private
                && !client.is_browser.get()
                && client.may_use_network_isolation_key(key, self.process_top_level_site.borrow().as_ref())
        })
    }

    fn admits_navigation(&self, client: &Client, message: &StartBrowserNavigation, url: &Url) -> bool {
        let key = &message.network_isolation_key;
        if client.is_private
            || !client.is_browser.get()
            || !is_fetchable_url(url)
            || !url.username().is_empty()
            || !url.password().is_empty()
            || message.url.serialized.0.len() > 16 * 1024
            || self.is_live_request_id(client, message.request_id)
            || !are_valid_headers(&message.request_headers)
            || message.request_headers.len() > 256
            || message.reload_navigation != message.reloaded_document_same_site_status.is_some()
            || (message.reload_navigation
                && (!message.same_site_context.is_safe_method
                    || !message.same_site_context.is_top_level_navigation
                    || !matches!(
                        message.cache_mode.0,
                        CacheMode::NoCache | CacheMode::Reload | CacheMode::NoStore
                    )))
        {
            return false;
        }
        let mut bytes = 0;
        for header in &message.request_headers {
            let length = header.name.0.len() + header.value.0.len();
            bytes += length;
            if length > 8 * 1024 || bytes > 64 * 1024 {
                return false;
            }
        }
        let Origin::Tuple { scheme, host, .. } = url.origin() else {
            return false;
        };
        let domain = host.registrable_domain().unwrap_or(host.serialization);
        let site = Utf16String(format!("{scheme}://{domain}").encode_utf16().collect());
        if key.top_level_site != site
            || key.frame_site.as_ref() != Some(&site)
            || key.is_subframe_document
            || key.has_cross_site_ancestor
            || self
                .process_top_level_site
                .borrow()
                .as_ref()
                .is_some_and(|bound| *bound != site)
            || !self.navigation_target(message.permitted_client_id, key)
        {
            return false;
        }
        let leases = self.transfer_leases.borrow();
        let mut total = 0;
        let mut issuer = 0;
        for ((id, _), lease) in leases.iter() {
            if lease.navigation.is_some() {
                total += 1;
                if *id == client.id {
                    issuer += 1;
                }
            }
        }
        total < 256 && issuer < 64
    }

    pub(super) fn start_browser_navigation(
        self: &Rc<Self>,
        client: &Rc<Client>,
        message: StartBrowserNavigation,
    ) -> StartBrowserNavigationResponse {
        let id = message.request_id;
        if !client.is_browser.get() || client.last_navigation_id.get().is_some_and(|last| id <= last) {
            return StartBrowserNavigationResponse { accepted: false };
        }
        client.last_navigation_id.set(Some(id));
        let Some(url) = parse_url(&message.url).filter(|url| self.admits_navigation(client, &message, url)) else {
            return StartBrowserNavigationResponse { accepted: false };
        };
        let key = self.create_transfer_lease(client, id);
        let weak = self.this.clone();
        let timer = tokio::task::spawn_local(async move {
            tokio::time::sleep(std::time::Duration::from_secs(120)).await;
            if let Some(server) = weak.upgrade() {
                server.cancel_navigation(key);
            }
        });
        self.transfer_leases.borrow_mut().get_mut(&key).unwrap().navigation = Some(Navigation {
            consumer: message.permitted_client_id,
            key: message.network_isolation_key.clone(),
            final_client: None,
            final_adopted: false,
            redirect: None,
            timer,
        });
        self.transfer_leases.borrow_mut().get_mut(&key).unwrap().adopter = Some(RequestAdopter {
            client_id: message.permitted_client_id,
            body_only: false,
        });
        let request = Request::pending_navigation(
            self,
            client,
            FetchParameters {
                request_id: id,
                url,
                wire_url: message.url,
                method: b"GET".to_vec(),
                request_headers: message
                    .request_headers
                    .into_iter()
                    .map(|h| Header::new(h.name.0, h.value.0))
                    .collect::<Vec<_>>()
                    .into(),
                request_body: Vec::new(),
                cache_mode: message.cache_mode.0,
                network_isolation_key: Some(message.network_isolation_key),
                include_credentials: message.include_credentials,
                same_site_context: message.same_site_context,
                transfer_lease: Some(key),
                address_selection_hint: None,
                notify_on_cache_miss: false,
                originating_page_id: Some(message.originating_page_id),
                web_request: Some(WebRequestHints {
                    resource_type: b"main_frame".to_vec(),
                    document_url: None,
                    document_id: None,
                    chain_id: 0,
                    allows_http_authentication: false,
                }),
                authentication_entry_id: None,
            },
            (message.originating_process_id, message.originating_page_id),
        );
        self.keep_request(client, id, request.clone());
        client.request_bursts.note_request_started(client.id);
        // The sync handler sends admission before any response callbacks.
        let pending = Rc::downgrade(&request);
        tokio::task::spawn_local(async move {
            if let Some(request) = pending.upgrade() {
                request.borrow_mut().begin_navigation();
            }
        });
        StartBrowserNavigationResponse { accepted: true }
    }

    pub(super) fn navigation_metadata(&self, issuer: i32, id: u64) -> Metadata {
        let leases = self.transfer_leases.borrow();
        if let Some(lease) = leases.get(&(issuer, id))
            && let Some(nav) = &lease.navigation
        {
            if let Some(saved) = &nav.redirect {
                return Metadata {
                    found: true,
                    metadata_available: true,
                    url: saved.url.clone(),
                    method: saved.method.clone(),
                    status_code: saved.status_code,
                    response_headers: saved.response_headers.clone(),
                    cache_state: saved.cache_state,
                    headers_ready: saved.headers_ready,
                    complete: saved.complete,
                };
            }
            if let Some(request) = lease.owner.requests.borrow().get(&lease.request_id) {
                return request.borrow().navigation_metadata();
            }
        }
        Metadata {
            found: false,
            metadata_available: false,
            url: None,
            method: None,
            status_code: None,
            response_headers: vec![],
            cache_state: Requests_CacheState::NotCached,
            headers_ready: false,
            complete: false,
        }
    }

    pub(super) fn cancel_navigation(&self, key: TransferLeaseKey) -> bool {
        if !self
            .transfer_leases
            .borrow()
            .get(&key)
            .is_some_and(|lease| lease.navigation.is_some())
        {
            return false;
        }
        let lease = self.transfer_leases.borrow_mut().remove(&key).unwrap();
        let current_matches = lease.navigation.as_ref().is_some_and(|nav| nav.redirect.is_none())
            && lease
                .owner
                .requests
                .borrow()
                .get(&lease.request_id)
                .is_some_and(|r| r.borrow().transfer_lease() == Some(key));
        if current_matches && let Some(request) = lease.owner.requests.borrow_mut().remove(&lease.request_id) {
            if !request.borrow().is_complete() {
                lease
                    .owner
                    .post(failed_request(lease.request_id, Requests_NetworkError::Unknown));
            }
            lease.owner.post(request_client::messages::RequestTransferred {
                request_id: lease.request_id,
            });
        }
        true
    }

    pub(super) fn seal_navigation(&self, client: &Client, id: u64, target: i32) -> bool {
        let meta = self.navigation_metadata(client.id, id);
        if !(meta.metadata_available && meta.headers_ready && meta.status_code.is_some()) {
            return false;
        }
        let mut leases = self.transfer_leases.borrow_mut();
        let Some(lease) = leases.get_mut(&(client.id, id)) else {
            return false;
        };
        let Some(nav) = &mut lease.navigation else {
            return false;
        };
        if lease.owner.id != client.id
            || nav.redirect.is_some()
            || nav.final_client.is_some()
            || !self.navigation_target(target, &nav.key)
        {
            return false;
        }
        nav.final_client = Some(target);
        lease.adopter = Some(RequestAdopter {
            client_id: target,
            body_only: false,
        });
        true
    }

    pub(super) fn finish_navigation_download(&self, client: &Client, id: u64) -> bool {
        let meta = self.navigation_metadata(client.id, id);
        if !(meta.metadata_available && meta.headers_ready && meta.status_code.is_some()) {
            return false;
        }
        let mut leases = self.transfer_leases.borrow_mut();
        let key = (client.id, id);
        let Some(lease) = leases.get(&key) else {
            return false;
        };
        let Some(nav) = &lease.navigation else {
            return false;
        };
        if lease.owner.id != client.id || nav.redirect.is_some() || (nav.final_client.is_some() && !nav.final_adopted) {
            return false;
        }
        let lease = leases.remove(&key).unwrap();
        drop(leases);
        if let Some(request) = client.requests.borrow().get(&lease.request_id) {
            let mut request = request.borrow_mut();
            request.release_transfer_lease();
            if request.is_complete() {
                client.remove_completed_request_later(lease.request_id, RequestType::Fetch);
            }
        }
        true
    }

    pub(super) fn stop_navigation(&self, key: TransferLeaseKey, client: &Client, request: &Request) {
        let mut leases = self.transfer_leases.borrow_mut();
        if let Some(lease) = leases.get_mut(&key)
            && let Some(nav) = &mut lease.navigation
            && nav.final_client.is_none()
            && nav.consumer == client.id
            && lease.owner.id == client.id
        {
            let meta = request.navigation_metadata();
            if meta.metadata_available
                && meta.headers_ready
                && matches!(meta.status_code, Some(301 | 302 | 303 | 307 | 308))
            {
                nav.redirect = Some(meta);
                return;
            }
        }
        leases.remove(&key);
    }
}

impl Navigation {
    pub(super) fn did_adopt_final(&mut self) {
        self.final_adopted = true;
        self.timer.abort();
    }
}
