/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Utf16String.h>
#include <AK/Vector.h>
#include <LibWeb/Bindings/NavigatorUAData.h>
#include <LibWeb/Bindings/Wrappable.h>
#include <LibWeb/Forward.h>
#include <LibWeb/Identity/RuntimeIdentity.h>

namespace Web::HTML {

// https://wicg.github.io/ua-client-hints/#navigatoruadata
class NavigatorUAData final : public Bindings::GCAllocatedWrappable {
    WEB_WRAPPABLE(NavigatorUAData, Bindings::GCAllocatedWrappable);
    GC_DECLARE_ALLOCATOR(NavigatorUAData);

public:
    // The NavigatorUAData of a navigator whose relevant settings object is the given one, and whose default
    // `User-Agent` value is the given one.
    [[nodiscard]] static GC::Ref<NavigatorUAData> create(EnvironmentSettingsObject&, URL::URL const&);

    virtual ~NavigatorUAData() override;

    Vector<Bindings::NavigatorUABrandVersion> brands() const;
    bool mobile() const { return m_values.mobile; }
    Utf16String platform() const;
    GC::Ref<WebIDL::Promise> get_high_entropy_values(JS::Realm&, Vector<Utf16String> const& hints) const;
    Bindings::UALowEntropyJSON to_json() const;

private:
    explicit NavigatorUAData(Identity::UserAgentClientHintValues);

    Identity::UserAgentClientHintValues m_values;
};

}
