/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Error.h>
#include <AK/Optional.h>
#include <AK/String.h>
#include <AK/Vector.h>
#include <LibWebView/Customization/ExecutionRegistry.h>
#include <LibWebView/Customization/Store.h>

namespace WebView::Customization {

struct WEBVIEW_API BrokerValueKeyPage {
    Vector<String> keys;
    size_t next_offset { 0 };
    bool has_more { false };
};

// Native, browser-owned bridge between issued value capabilities and profile storage.
// It does not expose a renderer API, evaluate values, or implement structured clone.
class WEBVIEW_API ValueBroker {
public:
    static constexpr size_t maximum_page_size = Store::maximum_value_page_size;
    static constexpr size_t maximum_page_bytes = 128 * 1024;

    ValueBroker(Store&, ExecutionRegistry&);

    ErrorOr<Optional<Value>> get(CapabilityToken const&, ExecutionOwner const&, StringView key);
    ErrorOr<void> set(CapabilityToken const&, ExecutionOwner const&, StringView key, StringView data);
    ErrorOr<Vector<String>> set_many(CapabilityToken const&, ExecutionOwner const&, ReadonlySpan<ValueMutation>);
    ErrorOr<Vector<String>> remove_many(CapabilityToken const&, ExecutionOwner const&, ReadonlySpan<ValueMutation>);
    ErrorOr<BrokerValueKeyPage> list(CapabilityToken const&, ExecutionOwner const&, size_t offset, size_t limit);
    ErrorOr<void> remove(CapabilityToken const&, ExecutionOwner const&, StringView key);

private:
    ErrorOr<Authorization> authorize(CapabilityToken const&, ExecutionOwner const&, Capability, ReadonlySpan<StringView> required_metadata_grants);

    Store& m_store;
    ExecutionRegistry& m_registry;
};

}
