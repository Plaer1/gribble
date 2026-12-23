/*
 * Copyright (c) 2022, Andrew Kaster <akaster@serenityos.org>
 * Copyright (c) 2022, Linus Groh <linusg@serenityos.org>
 * Copyright (c) 2024, Jamie Mansfield <jmansfield@cadixdev.org>
 * Copyright (c) 2025, Jelle Raaijmakers <jelle@ladybird.org>
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <LibCore/System.h>
#include <LibFetch/Loader/LoaderConfig.h>
#include <LibWeb/Fetch/Fetching/ClientContextSnapshots.h>
#include <LibWeb/HTML/NavigatorUAData.h>
#include <LibWeb/Identity/RuntimeIdentity.h>
#include <LibWeb/HTML/Scripting/Environments.h>
#include <LibWeb/Loader/ResourceLoader.h>
#include <LibWebCommon/Loader/UserAgent.h>

namespace Web::HTML {

extern "C" NavigatorUAData* web_html_create_navigator_ua_data(EnvironmentSettingsObject*);
extern "C" NavigatorUAData* web_html_create_navigator_ua_data(EnvironmentSettingsObject* settings)
{
    return NavigatorUAData::create(*settings).ptr();
}

extern "C" {

// Called by Bindings/Rust/src/html/navigator_mixins.rs.
bool web_html_navigator_scalar_override(EnvironmentSettingsObject*, Identity::NavigatorScalarProperty, void* context, void (*on_value)(void*, ReadonlyBytes));
u8 web_html_navigator_compatibility_mode(EnvironmentSettingsObject*);
void web_html_environment_default_user_agent_value(EnvironmentSettingsObject*, void* context, void (*on_value)(void*, ReadonlyBytes));
void web_html_default_platform(void* context, void (*on_value)(void*, ReadonlyBytes));
void web_html_preferred_languages(void* context, void (*on_language)(void*, ReadonlyBytes));
bool web_html_global_privacy_control_enabled();
u32 web_html_hardware_concurrency();
u64 web_html_physical_memory_bytes();
}

bool web_html_navigator_scalar_override(EnvironmentSettingsObject* settings, Identity::NavigatorScalarProperty property, void* context, void (*on_value)(void*, ReadonlyBytes))
{
    auto identity = Identity::identity_for_environment(*settings);
    if (!identity)
        return false;
    if (identity->identity.deletes_navigator_property(property))
        return true;
    if (auto value = identity->identity.navigator_override(property); value.has_value()) {
        on_value(context, value->bytes());
        return true;
    }
    return false;
}

u8 web_html_navigator_compatibility_mode(EnvironmentSettingsObject* settings)
{
    return to_underlying(Identity::navigator_compatibility_mode(Identity::identity_for_environment(*settings).ptr()));
}

void web_html_environment_default_user_agent_value(EnvironmentSettingsObject* settings, void* context, void (*on_value)(void*, ReadonlyBytes))
{
    auto identity = Identity::identity_for_environment(*settings);
    auto user_agent = identity && identity->identity.user_agent.has_value()
        ? *identity->identity.user_agent
        : Fetch::Fetching::environment_default_user_agent_value(current_loader_config()->config, *settings);
    on_value(context, user_agent.bytes());
}

void web_html_default_platform(void* context, void (*on_value)(void*, ReadonlyBytes))
{
    on_value(context, default_platform.bytes());
}

void web_html_preferred_languages(void* context, void (*on_language)(void*, ReadonlyBytes))
{
    auto loader_config = current_loader_config();
    for (auto const& preferred_language : loader_config->config.preferred_languages)
        on_language(context, preferred_language.bytes());
}

bool web_html_global_privacy_control_enabled()
{
    return current_loader_config()->config.enable_global_privacy_control;
}

u32 web_html_hardware_concurrency()
{
    return Core::System::hardware_concurrency();
}

u64 web_html_physical_memory_bytes()
{
    return Core::System::physical_memory_bytes();
}

}
