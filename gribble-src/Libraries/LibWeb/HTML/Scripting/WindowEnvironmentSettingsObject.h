/*
 * Copyright (c) 2021, Luke Wilde <lukew@serenityos.org>
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <LibWeb/HTML/Scripting/Environments.h>

namespace Web::HTML {

class WindowEnvironmentSettingsObject final : public EnvironmentSettingsObject {
    GC_CELL(WindowEnvironmentSettingsObject, EnvironmentSettingsObject);
    GC_DECLARE_ALLOCATOR(WindowEnvironmentSettingsObject);

public:
    enum class SensitiveActivity : u8 {
        WebSocket = 1 << 0,
        AudioContext = 1 << 1,
        WebLock = 1 << 2,
        MediaCapture = 1 << 3,
        IndexedDB = 1 << 4,
        UnsafeRequest = 1 << 5,
    };

    static WEB_API void setup(Page&, URL::URL const& creation_url, GC::Ref<GC::Cell>, GC::Ptr<BrowsingContext> target_browsing_context, URL::URL top_level_creation_url, URL::Origin top_level_origin, Optional<u64> agent_cluster_id, CrossOriginIsolationMode agent_cluster_cross_origin_isolation_mode, Optional<EnvironmentId> environment_id = {});
    static WEB_API void setup(Page&, URL::URL const& creation_url, GC::Ref<GC::Cell>, URL::URL const& top_level_creation_url, URL::Origin const& top_level_origin, Optional<u64> agent_cluster_id, CrossOriginIsolationMode agent_cluster_cross_origin_isolation_mode, Optional<EnvironmentId> environment_id = {});

    // Marking is a no-op when the settings object has no associated Window environment. Querying is conservative:
    // an unresolvable/non-window environment is treated as having sensitive activity.
    static WEB_API void note_sensitive_activity(EnvironmentSettingsObject&, SensitiveActivity);
    static WEB_API bool has_sensitive_activity(EnvironmentSettingsObject&, SensitiveActivity);

    virtual ~WindowEnvironmentSettingsObject() override;

    virtual GC::Ptr<DOM::Document> responsible_document() override;
    virtual NonnullRefPtr<PolicyContainer> policy_container() const override;

    // https://html.spec.whatwg.org/multipage/webappapis.html#is-origin-keyed
    bool agent_cluster_is_origin_keyed() const { return m_core.agent_cluster_is_origin_keyed; }

private:
    static WindowEnvironmentSettingsObject* actual_window_environment(EnvironmentSettingsObject&);


    u8 m_sensitive_activity_flags { 0 };
    WindowEnvironmentSettingsObject(GC::Ref<Page>, Window&, GC::Ref<GC::Cell>, Optional<u64> agent_cluster_id, CrossOriginIsolationMode agent_cluster_cross_origin_isolation_mode);

    Window& window() const;
};

}
