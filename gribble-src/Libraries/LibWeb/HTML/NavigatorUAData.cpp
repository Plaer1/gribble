/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <LibGC/Heap.h>
#include <LibJS/Runtime/Realm.h>
#include <LibWeb/HTML/NavigatorUAData.h>
#include <LibWeb/Fetch/Fetching/ClientContextSnapshots.h>
#include <LibWeb/Identity/RuntimeIdentity.h>
#include <LibWeb/HTML/EventLoop/EventLoop.h>
#include <LibWeb/HTML/EventLoop/Task.h>
#include <LibWeb/HTML/Scripting/Environments.h>
#include <LibWeb/HTML/Scripting/TemporaryExecutionContext.h>
#include <LibWeb/HTML/Window.h>
#include <LibWeb/HTML/WorkerGlobalScope.h>
#include <LibFetch/Loader/LoaderConfig.h>
#include <LibWeb/DOM/Document.h>
#include <LibWeb/WebIDL/Promise.h>

namespace Web::HTML {

GC_DEFINE_ALLOCATOR(NavigatorUAData);

GC::Ref<NavigatorUAData> NavigatorUAData::create(EnvironmentSettingsObject& settings)
{
    // The values are those the requests of the environment carry, so the page and the server see the same browser.
    auto identity = Identity::identity_for_environment(settings);
    auto user_agent = identity && identity->identity.user_agent.has_value()
        ? *identity->identity.user_agent
        : Fetch::Fetching::environment_default_user_agent_value(current_loader_config()->config, settings);
    auto values = Identity::user_agent_client_hints(identity.ptr(), user_agent).value_or({});
    return GC::Heap::the().allocate<NavigatorUAData>(move(values));
}

NavigatorUAData::NavigatorUAData(Identity::UserAgentClientHintValues values)
    : m_values(move(values))
{
}

NavigatorUAData::~NavigatorUAData() = default;

static Vector<Bindings::NavigatorUABrandVersion> to_brand_versions(Vector<Identity::ClientHintBrand> const& brands)
{
    Vector<Bindings::NavigatorUABrandVersion> result;
    result.ensure_capacity(brands.size());
    for (auto const& brand : brands) {
        result.unchecked_append({
            .brand = Utf16String::from_utf8(brand.brand),
            .version = Utf16String::from_utf8(brand.version),
        });
    }
    return result;
}

// https://wicg.github.io/ua-client-hints/#dom-navigatoruadata-brands
Vector<Bindings::NavigatorUABrandVersion> NavigatorUAData::brands() const
{
    // The brands getter steps are to return this's low-entropy brands.
    return to_brand_versions(m_values.brands);
}

// https://wicg.github.io/ua-client-hints/#dom-navigatoruadata-platform
Utf16String NavigatorUAData::platform() const
{
    return Utf16String::from_utf8(m_values.platform);
}

// https://wicg.github.io/ua-client-hints/#dom-navigatoruadata-gethighentropyvalues
GC::Ref<WebIDL::Promise> NavigatorUAData::get_high_entropy_values(JS::Realm& realm, Vector<Utf16String> const& hints) const
{
    // 1. Let p be a new promise created in the current realm.
    auto promise = WebIDL::create_promise(realm);

    // 3. Let uaData be a new UADataValues.
    // 4. Set uaData["brands"] to this's brands.
    // 5. Set uaData["mobile"] to this's mobile.
    // 6. Set uaData["platform"] to this's platform.
    Bindings::UADataValues ua_data;
    ua_data.brands = to_brand_versions(m_values.brands);
    ua_data.mobile = m_values.mobile;
    ua_data.platform = Utf16String::from_utf8(m_values.platform);

    // This permission is defined for Documents, but the API is also exposed on workers. Carry the creator document's
    // effective permission through the serialized owner set; a shared worker requires every registered owner to allow.
    // Unknown and empty owner state fails closed. This does not prevent a worker from sharing values it already read.
    bool may_expose_high_entropy_values = false;
    if (auto* window = Bindings::window_from_global_object(realm.global_object())) {
        auto& document = window->associated_document();
        may_expose_high_entropy_values = document.is_allowed_to_use_feature(DOM::PolicyControlledFeature::ChUaHighEntropyValues);
    } else if (auto* worker = Bindings::worker_global_scope_from_global_object(realm.global_object())) {
        may_expose_high_entropy_values = worker->ch_ua_high_entropy_values_allowed();
    }

    // 7. For each hint of hints, if the user agent decides to expose the hint, set uaData[hint] to its value.
    if (may_expose_high_entropy_values) {
        for (auto const& hint : hints) {
            if (hint == "architecture"sv)
                ua_data.architecture = Utf16String::from_utf8(m_values.architecture);
            else if (hint == "bitness"sv)
                ua_data.bitness = Utf16String::from_utf8(m_values.bitness);
            else if (hint == "formFactors"sv) {
                if (m_values.form_factors.has_value()) {
                    Vector<Utf16String> form_factors;
                    form_factors.ensure_capacity(m_values.form_factors->size());
                    for (auto const& factor : *m_values.form_factors)
                        form_factors.append(Utf16String::from_utf8(factor));
                    ua_data.form_factors = move(form_factors);
                } else {
                    ua_data.form_factors = Vector<Utf16String> { m_values.mobile ? "Mobile"_utf16 : "Desktop"_utf16 };
                }
            } else if (hint == "fullVersionList"sv)
                ua_data.full_version_list = to_brand_versions(m_values.full_version_list);
            else if (hint == "model"sv)
                ua_data.model = Utf16String::from_utf8(m_values.model);
            else if (hint == "platformVersion"sv)
                ua_data.platform_version = Utf16String::from_utf8(m_values.platform_version);
            else if (hint == "wow64"sv)
                ua_data.wow64 = m_values.wow64;
            else if (hint == "uaFullVersion"sv) {
                // The full version of the significant brand: the last one that is not GREASE.
                for (auto const& brand : m_values.full_version_list) {
                    if (!brand.brand.starts_with_bytes("Not"sv))
                        ua_data.ua_full_version = Utf16String::from_utf8(brand.version);
                }
            }
        }
    }

    // 8. Queue a task on the permission task source to resolve p with uaData. Even when policy
    //    denies high-entropy values, the low-entropy-only result follows the same asynchronous path.
    HTML::queue_global_task(HTML::Task::Source::Permissions, realm.global_object(), GC::create_function(GC::Heap::the(), GC::captures(realm, promise, move(ua_data)), [](auto& realm, auto& promise, auto& ua_data) {
        HTML::TemporaryExecutionContext context(realm, HTML::TemporaryExecutionContext::CallbacksEnabled::Yes);
        WebIDL::resolve_promise(promise, Bindings::ua_data_values_to_value(realm, ua_data));
    }));

    // 9. Return p.
    return promise;
}

// https://wicg.github.io/ua-client-hints/#dom-navigatoruadata-tojson
Bindings::UALowEntropyJSON NavigatorUAData::to_json() const
{
    Bindings::UALowEntropyJSON json;
    json.brands = to_brand_versions(m_values.brands);
    json.mobile = m_values.mobile;
    json.platform = Utf16String::from_utf8(m_values.platform);
    return json;
}

}
