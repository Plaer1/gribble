# Copyright (c) 2026-present, the Ladybird developers.
#
# SPDX-License-Identifier: BSD-2-Clause

from __future__ import annotations

from Generators.libweb_bindings.includes import GeneratedIncludes


def wrap_with_extended_attribute_exposure_checks(
    includes: GeneratedIncludes,
    extended_attributes: dict[str, str],
    text: str,
    experimental_name: str | None = None,
) -> str:
    if "SecureContext" in extended_attributes:
        includes.add("LibWeb/Bindings/PrincipalHostDefined.h")
        text = text.replace("\n", "\n    ")
        text = f"""    if (HTML::is_secure_context(Bindings::principal_host_defined_environment_settings_object(realm))) {{
    {text}    }}
"""

    if extended_attributes.get("Exposed") == "Window":
        includes.add("LibWeb/HTML/Scripting/Environments.h")
        text = text.replace("\n", "\n    ")
        text = f"""    if (HTML::window_from_global_object(realm.global_object())) {{
    {text}    }}
"""

    if "NavigatorCompatibilityMode" in extended_attributes:
        # Only the named engine has this member, so it exists only while the navigator claims to be that engine.
        # The realm's identity can claim an engine of its own.
        includes.add("LibWeb/Identity/RuntimeIdentity.h")
        includes.add("LibWebCommon/Loader/NavigatorCompatibilityMode.h")
        mode = extended_attributes["NavigatorCompatibilityMode"]
        explicit_set = "false"
        if "NavigatorIdentityProperty" in extended_attributes:
            property_name = extended_attributes["NavigatorIdentityProperty"]
            allowed_properties = { "AppVersion", "Platform", "Vendor", "Product", "Oscpu", "ProductSub", "BuildID", "UserAgent" }
            if property_name not in allowed_properties:
                raise ValueError(f"Unknown [NavigatorIdentityProperty={property_name}]")
            includes.add("LibWebCommon/Loader/DocumentIdentity.h")
            explicit_set = f"Identity::has_explicit_navigator_scalar_for_realm(realm, Identity::NavigatorScalarProperty::{property_name})"
        text = text.replace("\n", "\n    ")
        text = f"""    if (Identity::navigator_compatibility_mode_for_realm(realm) == NavigatorCompatibilityMode::{mode} || {explicit_set}) {{
    {text}    }}
"""

    if "UserAgentClientHints" in extended_attributes:
        # AD-HOC: Only a navigator whose identity sends User-Agent Client Hints has this member, as only Chromium-based
        #         browsers do.
        includes.add("LibWeb/Identity/RuntimeIdentity.h")
        text = text.replace("\n", "\n    ")
        text = f"""    if (Identity::exposes_user_agent_data_for_realm(realm)) {{
    {text}    }}
"""

    if "NavigatorIdentityProperty" in extended_attributes:
        property_name = extended_attributes["NavigatorIdentityProperty"]
        allowed_properties = { "AppVersion", "Platform", "Vendor", "Product", "Oscpu", "ProductSub", "BuildID", "UserAgent" }
        if property_name not in allowed_properties:
            raise ValueError(f"Unknown [NavigatorIdentityProperty={property_name}]")
        includes.add("LibWeb/Identity/RuntimeIdentity.h")
        includes.add("LibWebCommon/Loader/DocumentIdentity.h")
        text = text.replace("\n", "\n    ")
        text = f"""    if (Identity::exposes_navigator_scalar_for_realm(realm, Identity::NavigatorScalarProperty::{property_name})) {{
    {text}    }}
"""

    if "Experimental" in extended_attributes:
        # The name is what a site-compatibility rule lists to expose this member for the sites it matches.
        if experimental_name is None:
            raise ValueError("[Experimental] members need a name for site-compatibility rules")
        includes.add("LibWeb/Bindings/PrincipalHostDefined.h")
        includes.add("LibWeb/HTML/WindowOrWorkerGlobalScope.h")
        text = text.replace("\n", "\n    ")
        text = f"""    if (HTML::WindowOrWorkerGlobalScopeMixin::expose_experimental_interface(Bindings::principal_host_defined_environment_settings_object(realm), "{experimental_name}"sv)) {{
    {text}    }}
"""

    return text
