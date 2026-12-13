/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/ByteString.h>
#include <AK/Function.h>
#include <AK/HashMap.h>
#include <AK/Optional.h>
#include <AK/RefPtr.h>
#include <AK/String.h>
#include <AK/StringView.h>
#include <AK/Vector.h>
#include <LibURL/URL.h>
#include <LibWeb/Export.h>
#include <LibWeb/Forward.h>
#include <LibWebCommon/Loader/DocumentIdentity.h>
#include <LibWebCommon/Loader/IdentityClientHints.h>
#include <LibWebCommon/Loader/LoaderConfigSnapshot.h>
#include <LibWebCommon/Loader/NavigatorCompatibilityMode.h>

namespace Web::Identity {

// The identity a page presents for documents whose top-level document has the given URL. The browser resolves it from
// the user's identity policy; the hook returns null for the native identity.
using IdentityResolver = Function<RefPtr<SharedDocumentIdentity const>(Page&, URL::URL const& top_level_url)>;
WEB_API void set_identity_resolver(IdentityResolver);

// Keeps environment identities only for the lifetime of the owning environment. The environment settings object
// removes its entry from finalize(); entries are never evicted while their environments remain alive.
class WEB_API EnvironmentIdentityCache {
public:
    Optional<RefPtr<SharedDocumentIdentity const>> get(StringView environment_id) const;
    void set(String environment_id, RefPtr<SharedDocumentIdentity const>);
    void remove(StringView environment_id);

private:
    struct Entry {
        RefPtr<SharedDocumentIdentity const> identity;
    };
    HashMap<String, Entry> m_entries;
};

// The identity of a page's top-level document at the given URL.
WEB_API RefPtr<SharedDocumentIdentity const> identity_for_top_level_url(Page&, URL::URL const&);

// The identity of an environment, resolved once from its top-level creation URL and kept for its lifetime, so that its
// navigator and every request it makes agree.
WEB_API RefPtr<SharedDocumentIdentity const> identity_for_environment(HTML::EnvironmentSettingsObject&);
WEB_API void forget_environment_identity(HTML::EnvironmentSettingsObject const&);

// The identity a request is made with. A top-level navigation resolves its identity once and retains it through
// redirects and request clones; every other request takes the identity of its client.
WEB_API RefPtr<SharedDocumentIdentity const> identity_for_request(HTML::EnvironmentSettingsObject&, Fetch::Infrastructure::Request&);

// The default `User-Agent` value for a URL under an identity: the identity's own string, or the loader's otherwise.
WEB_API String user_agent_for_url(SharedDocumentIdentity const*, LoaderConfig const&, URL::URL const&);

WEB_API NavigatorCompatibilityMode navigator_compatibility_mode(SharedDocumentIdentity const*);
WEB_API NavigatorCompatibilityMode navigator_compatibility_mode_for_environment(HTML::EnvironmentSettingsObject&);

WEB_API bool exposes_user_agent_data_for_environment(HTML::EnvironmentSettingsObject&);
WEB_API bool exposes_navigator_scalar_for_environment(HTML::EnvironmentSettingsObject&, NavigatorScalarProperty);
WEB_API bool has_explicit_navigator_scalar_for_environment(HTML::EnvironmentSettingsObject&, NavigatorScalarProperty);

}
