/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/JsonValue.h>
#include <AK/OwnPtr.h>
#include <AK/Weakable.h>
#include <LibWebView/WebUI.h>

namespace WebView {

class BrowsingSession;

// about:identity: the identity profiles, default identity, site rules and exclusions of the user's identity policy,
// the per-tab switcher and the diagnostics of the identity a tab presents.
class WEBVIEW_API IdentityUI final : public WebUI
    , public Weakable<IdentityUI> {
public:
    static NonnullRefPtr<IdentityUI> create(WebContentClient&, Web::PageId page_id, NonnullOwnPtr<IPC::Transport>, String host);
    virtual ~IdentityUI() override;

private:
    struct RemotePolicyState;

    IdentityUI(WebContentClient&, Web::PageId page_id, NonnullOwnPtr<IPC::Transport>, String host);

    virtual void register_interfaces() override;
    BrowsingSession* browsing_session() const;

    void load_identity(JsonValue const&);
    void save_configuration(JsonValue const&);
    void set_tab_identity(JsonValue const&);
    void rotate_custom_pools(JsonValue const&);
    void clear_all_tab_identity_overrides(JsonValue const&);
    void preview_identity(JsonValue const&);
    void import_configuration(JsonValue const&);
    void preview_google_import(JsonValue const&);
    void apply_google_import(JsonValue const&);
    void preview_google_selector_import(JsonValue const&);
    void apply_google_selector_import(JsonValue const&);
    void export_google_supported_configuration(JsonValue const&);
    void preview_ray_import(JsonValue const&);
    void apply_ray_import(JsonValue const&);
    void preview_ray_backup_settings(JsonValue const&);
    void apply_ray_backup_settings(JsonValue const&);
    void export_ray_supported_backup(JsonValue const&);
    void export_configuration(JsonValue const&);
    void fetch_remote_configuration(JsonValue const&);
    void apply_remote_configuration(JsonValue const&);
    void cancel_remote_configuration(JsonValue const&);
    void save_remote_source_settings(JsonValue const&);

    void send_state(Optional<u64> tab_id, Optional<u64> request_id = {});
    void send_error(StringView operation, StringView message, Optional<u64> request_id = {}, Optional<u64> current_revision = {});

    OwnPtr<RemotePolicyState> m_remote_policy_state;
};

}
