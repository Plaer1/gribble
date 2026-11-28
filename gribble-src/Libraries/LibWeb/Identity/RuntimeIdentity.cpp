/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/HashMap.h>
#include <AK/Utf16FlyString.h>
#include <AK/Utf16String.h>
#include <AK/Utf16View.h>
#include <LibJS/Runtime/JSONObject.h>
#include <LibJS/Runtime/PrimitiveString.h>
#include <LibJS/Runtime/Realm.h>
#include <LibWeb/Bindings/PrincipalHostDefined.h>
#include <LibWeb/DOM/Document.h>
#include <LibWeb/Fetch/Fetching/ClientContextSnapshots.h>
#include <LibWeb/Fetch/Infrastructure/HTTP.h>
#include <LibWeb/Fetch/Infrastructure/HTTP/Requests.h>
#include <LibWeb/HTML/Scripting/Environments.h>
#include <LibWeb/HTML/Scripting/TemporaryExecutionContext.h>
#include <LibWeb/HTML/Scripting/FetchClient.h>
#include <LibWeb/Identity/RuntimeIdentity.h>
#include <LibWeb/Loader/LoaderConfig.h>
#include <LibWeb/Loader/ResourceLoader.h>
#include <LibWeb/Page/Page.h>
#include <LibWebCommon/Loader/UserAgent.h>

namespace Web::Identity {

static IdentityResolver& identity_resolver()
{
#ifdef AK_COMPILER_CLANG
    AK_IGNORE_DIAGNOSTIC("-Wexit-time-destructors", static thread_local IdentityResolver resolver)
#else
    static thread_local IdentityResolver resolver;
#endif
    return resolver;
}

void set_identity_resolver(IdentityResolver resolver)
{
    identity_resolver() = move(resolver);
}

RefPtr<SharedDocumentIdentity const> identity_for_top_level_url(Page& page, URL::URL const& url)
{
    auto& resolver = identity_resolver();
    if (!resolver)
        return nullptr;
    auto identity = resolver(page, url);
    return identity;
}

static EnvironmentIdentityCache& environment_identities()
{
#ifdef AK_COMPILER_CLANG
    AK_IGNORE_DIAGNOSTIC("-Wexit-time-destructors", static thread_local EnvironmentIdentityCache identities)
#else
    static thread_local EnvironmentIdentityCache identities;
#endif
    return identities;
}

Optional<RefPtr<SharedDocumentIdentity const>> EnvironmentIdentityCache::get(StringView environment_id) const
{
    if (auto entry = m_entries.get(environment_id); entry.has_value())
        return entry->identity;
    return {};
}

void EnvironmentIdentityCache::set(String environment_id, RefPtr<SharedDocumentIdentity const> identity)
{
    m_entries.set(move(environment_id), { move(identity) });
}

void EnvironmentIdentityCache::remove(StringView environment_id)
{
    m_entries.remove(environment_id);
}

RefPtr<SharedDocumentIdentity const> identity_for_environment(HTML::EnvironmentSettingsObject& settings)
{
    // A committed Document carries the browser-issued snapshot for its navigation. Read it before the legacy URL
    // resolver/cache so policy edits cannot change a document that is already active.
    if (auto document = settings.responsible_document(); document && document->document_identity())
        return document->document_identity();

    auto& identities = environment_identities();
    auto const& key = settings.id.to_string();
    if (!key.is_empty()) {
        if (auto cached = identities.get(key); cached.has_value())
            return cached.release_value();
    }

    if (!identity_resolver())
        return nullptr;

    // A document's identity follows its top-level document, as a switcher applies its choice to the whole tab.
    auto const& top_level_url = settings.top_level_creation_url.has_value() ? *settings.top_level_creation_url : settings.creation_url;
    auto identity = identity_for_top_level_url(Bindings::principal_host_defined_page(settings.realm()), top_level_url);

    if (!key.is_empty())
        identities.set(key, identity);
    return identity;
}

void forget_environment_identity(HTML::EnvironmentSettingsObject const& settings)
{
    auto const& key = settings.id.to_string();
    if (!key.is_empty())
        environment_identities().remove(key);
}

RefPtr<SharedDocumentIdentity const> identity_for_request(JS::Realm& realm, Fetch::Infrastructure::Request& request)
{
    // A top-level navigation loads a new document, which presents the identity of the URL being loaded.
    if (request.mode() == Fetch::Infrastructure::Request::Mode::Navigate && request.destination() == Fetch::Infrastructure::Request::Destination::Document) {
        if (request.has_resolved_document_identity())
            return request.document_identity();

        // Cache null too: native identity is an explicit resolution, not a signal to re-evaluate a later redirect URL.
        auto identity = identity_resolver()
            ? identity_for_top_level_url(Bindings::principal_host_defined_page(realm), request.current_url())
            : nullptr;
        request.set_document_identity(identity);
        return identity;
    }

    // Anything else, including a nested navigation, is made with the identity of the environment that makes it.
    // A worker's browser-authorized snapshot is in this thread's environment cache; the page resolver need not exist
    // on this agent thread.
    auto client = Fetch::Fetching::resolve_fetch_client(request);
    if (auto settings = HTML::settings_object_of_fetch_client(client))
        return identity_for_environment(*settings);

    if (!identity_resolver())
        return nullptr;

    // A client another process hosts is known by its snapshot.
    if (auto const& snapshot = request.client_snapshot()) {
        auto const& top_level_url = snapshot->top_level_creation_url.has_value() ? *snapshot->top_level_creation_url : snapshot->creation_url;
        return identity_for_top_level_url(Bindings::principal_host_defined_page(realm), top_level_url);
    }
    return nullptr;
}

String user_agent_for_url(SharedDocumentIdentity const* identity, LoaderConfig const& loader_config, URL::URL const& url)
{
    if (identity && identity->identity.user_agent.has_value())
        return *identity->identity.user_agent;
    return loader_config.user_agent_for(url.origin(), url.origin());
}

NavigatorCompatibilityMode navigator_compatibility_mode(SharedDocumentIdentity const* identity)
{
    if (identity && identity->identity.compatibility_mode.has_value())
        return *identity->identity.compatibility_mode;
    return ResourceLoader::navigator_compatibility_mode();
}

NavigatorCompatibilityMode navigator_compatibility_mode_for_realm(JS::Realm& realm)
{
    if (!realm.host_defined())
        return ResourceLoader::navigator_compatibility_mode();
    auto& settings = const_cast<HTML::EnvironmentSettingsObject&>(Bindings::principal_host_defined_environment_settings_object(const_cast<JS::Realm const&>(realm)));
    auto identity = identity_for_environment(settings);
    return navigator_compatibility_mode(identity.ptr());
}

bool exposes_user_agent_data_for_realm(JS::Realm& realm)
{
    if (!realm.host_defined())
        return true;
    auto& settings = const_cast<HTML::EnvironmentSettingsObject&>(Bindings::principal_host_defined_environment_settings_object(const_cast<JS::Realm const&>(realm)));
    auto identity = identity_for_environment(settings);
    if (!identity)
        return user_agent_client_hints(nullptr, Fetch::Infrastructure::environment_default_user_agent_value(current_loader_config()->config, settings)).has_value();
    if (identity->identity.client_hints.mode == ClientHintsMode::Omit)
        return false;
    if (identity->identity.client_hints.mode == ClientHintsMode::Explicit)
        return true;
    auto user_agent = identity->identity.user_agent.value_or(Fetch::Infrastructure::environment_default_user_agent_value(current_loader_config()->config, settings));
    return user_agent_client_hints(identity.ptr(), user_agent).has_value();
}

bool exposes_navigator_scalar_for_realm(JS::Realm& realm, NavigatorScalarProperty property)
{
    if (!realm.host_defined())
        return true;
    auto& settings = const_cast<HTML::EnvironmentSettingsObject&>(Bindings::principal_host_defined_environment_settings_object(const_cast<JS::Realm const&>(realm)));
    auto identity = identity_for_environment(settings);
    return !identity || !identity->identity.deletes_navigator_property(property);
}

void apply_custom_navigator_properties_to_realm_prototype(JS::Realm& realm, JS::Object& prototype)
{
    if (!realm.host_defined())
        return;
    auto& settings = const_cast<HTML::EnvironmentSettingsObject&>(Bindings::principal_host_defined_environment_settings_object(realm));
    auto identity = identity_for_environment(settings);
    if (!identity)
        return;

    for (auto const& property : identity->identity.navigator_custom_properties) {
        auto key = Utf16FlyString::from_utf8(property.property);
        if (property.action == NavigatorCustomPropertyAction::Delete) {
            (void)MUST(prototype.internal_delete(JS::PropertyKey { key }));
            continue;
        }
        JS::Value value;
        if (property.action == NavigatorCustomPropertyAction::Empty) {
            value = JS::PrimitiveString::create(realm.vm(), Utf16String {});
        } else {
            // Parsing the bounded serialized JSON uses the target realm's native JSON parser. With no reviver,
            // `__proto__` remains an own data property and no page-provided code can run.
            auto serialized = Utf16String::from_utf8(property.value.serialized());
            HTML::TemporaryExecutionContext execution_context(realm);
            value = MUST(JS::JSONObject::parse_json(realm.vm(), serialized.utf16_view(), nullptr));
        }
        // This is an own data property on this realm's Navigator prototype, not assignment through __proto__ or a page script.
        prototype.define_direct_property(key, value, JS::Attribute::Enumerable | JS::Attribute::Configurable);
    }
}

bool has_explicit_navigator_scalar_for_realm(JS::Realm& realm, NavigatorScalarProperty property)
{
    if (!realm.host_defined())
        return false;
    auto& settings = const_cast<HTML::EnvironmentSettingsObject&>(Bindings::principal_host_defined_environment_settings_object(const_cast<JS::Realm const&>(realm)));
    auto identity = identity_for_environment(settings);
    return identity && identity->identity.navigator_override(property).has_value();
}


}
