/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/Array.h>
#include <AK/CharacterTypes.h>
#include <AK/StringBuilder.h>
#include <LibWebCommon/Loader/IdentityClientHints.h>
#include <LibWebCommon/Loader/UserAgent.h>

namespace Web::Identity {

static Optional<StringView> product_major_version(StringView user_agent, StringView product)
{
    auto index = user_agent.find(product);
    if (!index.has_value())
        return {};

    auto version = user_agent.substring_view(*index + product.length());
    size_t length = 0;
    while (length < version.length() && is_ascii_digit(version[length]))
        ++length;
    if (length == 0)
        return {};

    return version.substring_view(0, length);
}

static Optional<StringView> product_full_version(StringView user_agent, StringView product)
{
    auto index = user_agent.find(product);
    if (!index.has_value())
        return {};

    auto version = user_agent.substring_view(*index + product.length());
    size_t length = 0;
    while (length < version.length() && (is_ascii_digit(version[length]) || version[length] == '.'))
        ++length;
    if (length == 0)
        return {};

    return version.substring_view(0, length);
}

// The GREASE brand Chrome generates for a major version, so that nothing can hardcode the brand list. Both the
// punctuation and the version fall out of the major version alone. Blink GetGreasedUserAgentBrandVersion in
// components/embedder_support/user_agent_utils.cc.
// https://wicg.github.io/ua-client-hints/#create-arbitrary-brands-section
static ClientHintBrand greased_brand(u32 seed, bool full_version)
{
    static constexpr Array greasey_chars { " "sv, "("sv, ":"sv, "-"sv, "."sv, "/"sv, ")"sv, ";"sv, "="sv, "?"sv, "_"sv };
    static constexpr Array greased_versions { "8"sv, "99"sv, "24"sv };

    auto brand = MUST(String::formatted("Not{}A{}Brand", greasey_chars[seed % greasey_chars.size()], greasey_chars[(seed + 1) % greasey_chars.size()]));
    auto version = greased_versions[seed % greased_versions.size()];
    return { move(brand), full_version ? MUST(String::formatted("{}.0.0.0", version)) : MUST(String::from_utf8(version)) };
}

// Where each brand lands once the list is permuted by the major version, so the GREASE entry doesn't sit in a
// fixed slot. Blink GetRandomOrder/ShuffleBrandList in components/embedder_support/user_agent_utils.cc.
static Vector<size_t> brand_list_order(u32 seed, size_t size)
{
    VERIFY(size == 2 || size == 3);

    static constexpr Array<Array<size_t, 3>, 6> orders { { { 0, 1, 2 }, { 0, 2, 1 }, { 1, 0, 2 }, { 1, 2, 0 }, { 2, 0, 1 }, { 2, 1, 0 } } };

    Vector<size_t> order;
    if (size == 2) {
        order.append(seed % size);
        order.append((seed + 1) % size);
    } else {
        for (auto slot : orders[seed % orders.size()])
            order.append(slot);
    }

    // Blink writes list[i] into slot order[i], so invert that to read the list in output order.
    Vector<size_t> indices;
    indices.resize(size);
    for (size_t i = 0; i < size; ++i)
        indices[order[i]] = i;
    return indices;
}

static Optional<UserAgentClientHintValues> derive_user_agent_client_hints(StringView user_agent)
{
    auto chrome_version = product_major_version(user_agent, "Chrome/"sv);
    if (!chrome_version.has_value())
        return {};

    auto seed = chrome_version->to_number<u32>();
    if (!seed.has_value())
        return {};

    auto chrome_full_version = product_full_version(user_agent, "Chrome/"sv).value_or(*chrome_version);

    // A Chromium-based browser at this major version sends exactly this list, in this order, so a server that
    // checks the GREASE entry against the version it claims sees what it expects.
    Vector<ClientHintBrand> brand_list;
    Vector<ClientHintBrand> full_version_list;
    brand_list.append(greased_brand(*seed, false));
    full_version_list.append(greased_brand(*seed, true));
    brand_list.append({ "Chromium"_string, MUST(String::from_utf8(*chrome_version)) });
    full_version_list.append({ "Chromium"_string, MUST(String::from_utf8(chrome_full_version)) });
    if (auto version = product_major_version(user_agent, "Edg/"sv); version.has_value()) {
        brand_list.append({ "Microsoft Edge"_string, MUST(String::from_utf8(*version)) });
        full_version_list.append({ "Microsoft Edge"_string, MUST(String::from_utf8(product_full_version(user_agent, "Edg/"sv).value_or(*version))) });
    } else if (auto version = product_major_version(user_agent, BROWSER_NAME "/"sv); version.has_value()) {
        brand_list.append({ BROWSER_NAME ""_string, MUST(String::from_utf8(*version)) });
        full_version_list.append({ BROWSER_NAME ""_string, MUST(String::from_utf8(product_full_version(user_agent, BROWSER_NAME "/"sv).value_or(*version))) });
    }

    UserAgentClientHintValues values;
    for (auto index : brand_list_order(*seed, brand_list.size())) {
        values.brands.append(brand_list[index]);
        values.full_version_list.append(full_version_list[index]);
    }

    values.platform = [&] {
        if (user_agent.contains("Android"sv))
            return "Android"_string;
        if (user_agent.contains("iPhone"sv) || user_agent.contains("iPad"sv))
            return "iOS"_string;
        if (user_agent.contains("CrOS"sv))
            return "Chrome OS"_string;
        if (user_agent.contains("Macintosh"sv))
            return "macOS"_string;
        if (user_agent.contains("Windows"sv))
            return "Windows"_string;
        if (user_agent.contains("X11"sv) || user_agent.contains("Linux"sv))
            return "Linux"_string;
        return "Unknown"_string;
    }();
    values.mobile = user_agent.contains("Mobile"sv);
    if (values.platform == "Windows"sv) {
        values.platform_version = "10.0.0"_string;
        values.architecture = "x86"_string;
        values.bitness = "64"_string;
    } else if (values.platform == "macOS"sv) {
        values.platform_version = "10.15.7"_string;
        values.architecture = "arm"_string;
        values.bitness = "64"_string;
    } else if (values.platform == "Linux"sv) {
        values.architecture = "x86"_string;
        values.bitness = "64"_string;
    }
    return values;
}

Optional<UserAgentClientHintValues> user_agent_client_hints(SharedDocumentIdentity const* identity, StringView user_agent)
{
    if (!identity)
        return derive_user_agent_client_hints(user_agent);

    auto const& hints = identity->identity.client_hints;
    switch (hints.mode) {
    case ClientHintsMode::Derive:
        return derive_user_agent_client_hints(user_agent);
    case ClientHintsMode::Omit:
        return {};
    case ClientHintsMode::Explicit:
        break;
    }

    UserAgentClientHintValues values;
    values.brands = hints.brands;
    values.full_version_list = hints.full_version_list.is_empty() ? hints.brands : hints.full_version_list;
    values.mobile = hints.mobile;
    values.platform = hints.platform;
    values.platform_version = hints.platform_version;
    values.architecture = hints.architecture;
    values.bitness = hints.bitness;
    values.model = hints.model;
    values.wow64 = hints.wow64;
    values.form_factors = hints.form_factors;
    return values;
}

// https://www.rfc-editor.org/rfc/rfc8941.html#name-lists
ByteString serialize_client_hint_brand_list(Vector<ClientHintBrand> const& brands)
{
    StringBuilder builder;
    bool first = true;
    for (auto const& brand : brands) {
        if (!first)
            builder.append(", "sv);
        builder.appendff("\"{}\";v=\"{}\"", brand.brand, brand.version);
        first = false;
    }
    return builder.to_byte_string();
}


}
