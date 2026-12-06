/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

use super::harness::{TestHttpServer, default_options, network_isolation_key, run_test, start_request};
use crate::ipc_types::{HTTP_Cookie_IncludeCredentials, RequestServer_SiteBinding, request_server};
use request_server::{Message, messages};

#[test]
fn browser_download_consumes_the_admitted_response_once() {
    run_test(default_options(), async |mut service| {
        let http =
            TestHttpServer::start(b"HTTP/1.1 200 OK\r\nContent-Length: 4\r\nConnection: close\r\n\r\ndata").await;
        let mut issuer = service.connect_browser_client().await;
        let consumer = service.connect_client(RequestServer_SiteBinding::Unrestricted).await;
        let mut unrelated = service.connect_browser_client().await;
        let request = start_request(7, &http.url("/download"));
        issuer.post(messages::StartBrowserNavigation {
            request_id: request.request_id,
            url: request.url,
            request_headers: vec![],
            cache_mode: request.cache_mode,
            network_isolation_key: network_isolation_key("http://127.0.0.1", Some("http://127.0.0.1")),
            include_credentials: HTTP_Cookie_IncludeCredentials::No,
            same_site_context: request.same_site_context,
            reload_navigation: false,
            reloaded_document_same_site_status: None,
            permitted_client_id: consumer.id,
            originating_process_id: consumer.id,
            originating_page_id: 1,
        });
        assert!(
            issuer
                .wait_for_response(|reply| match reply {
                    Message::StartBrowserNavigationResponse(r) => Some(r.accepted),
                    _ => None,
                })
                .await
        );
        let head = issuer.wait_for_headers(7).await;
        assert_eq!(head.status_code, Some(200));
        unrelated.post(messages::CancelBrowserNavigation { original_request_id: 7 });
        assert!(
            !unrelated
                .wait_for_response(|reply| match reply {
                    Message::CancelBrowserNavigationResponse(r) => Some(r.canceled),
                    _ => None,
                })
                .await
        );
        issuer.post(messages::BrowserNavigationMetadata { original_request_id: 7 });
        let metadata = issuer
            .wait_for_response(|reply| match reply {
                Message::BrowserNavigationMetadataResponse(r) => Some(r),
                _ => None,
            })
            .await;
        assert!(metadata.found && metadata.headers_ready && metadata.metadata_available);
        assert_eq!(metadata.status_code, Some(200));
        for expected in [true, false] {
            issuer.post(messages::FinishBrowserNavigationAsDownload { original_request_id: 7 });
            assert_eq!(
                issuer
                    .wait_for_response(|reply| match reply {
                        Message::FinishBrowserNavigationAsDownloadResponse(r) => Some(r.finished),
                        _ => None,
                    })
                    .await,
                expected
            );
        }
        assert_eq!(issuer.read_whole_body(7).await, b"data");
        assert_eq!(http.request_heads().len(), 1);
    });
}
