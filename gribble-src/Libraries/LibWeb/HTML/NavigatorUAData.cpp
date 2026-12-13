/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <LibGC/Heap.h>
#include <LibWeb/HTML/NavigatorUAData.h>
#include <LibWeb/Fetch/Fetching/ClientContextSnapshots.h>
#include <LibWeb/Identity/RuntimeIdentity.h>
#include <LibWeb/HTML/Scripting/Environments.h>
#include <LibWeb/HTML/Window.h>
#include <LibWeb/HTML/WorkerGlobalScope.h>
#include <LibFetch/Loader/LoaderConfig.h>
#include <LibWeb/DOM/Document.h>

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

extern "C" bool web_navigator_ua_high_entropy_allowed(EnvironmentSettingsObject* settings);
extern "C" void web_navigator_ua_visit_values(NavigatorUAData const*, void*, void (*)(void*, u8 field, FlatPtr value, FlatPtr version));

bool web_navigator_ua_high_entropy_allowed(EnvironmentSettingsObject* settings)
{
    auto& global = settings->global_object_impl();
    if (auto* window = as_if<Window>(global))
        return window->associated_document().is_allowed_to_use_feature(DOM::PolicyControlledFeature::ChUaHighEntropyValues);
    if (auto* worker = as_if<WorkerGlobalScope>(global))
        return worker->ch_ua_high_entropy_values_allowed();
    return false;
}

void web_navigator_ua_visit_values(NavigatorUAData const* data, void* context, void (*visit)(void*, u8, FlatPtr, FlatPtr))
{
    auto const& values = data->values();
    auto emit = [&](u8 field, StringView value, StringView version = {}) {
        auto text = Utf16String::from_utf8(value);
        auto version_text = Utf16String::from_utf8(version);
        visit(context, field, text.raw_identity(), version_text.raw_identity());
    };
    for (auto const& brand : values.brands)
        emit(0, brand.brand, brand.version);
    for (auto const& brand : values.full_version_list) {
        emit(1, brand.brand, brand.version);
        if (!brand.brand.starts_with_bytes("Not"sv))
            emit(2, brand.version);
    }
    if (values.form_factors.has_value()) {
        for (auto const& factor : *values.form_factors)
            emit(3, factor);
    } else {
        emit(3, values.mobile ? "Mobile"sv : "Desktop"sv);
    }
    emit(4, values.platform);
    emit(5, values.platform_version);
    emit(6, values.architecture);
    emit(7, values.bitness);
    emit(8, values.model);
    if (values.mobile)
        emit(9, {});
    if (values.wow64)
        emit(10, {});
}

}
