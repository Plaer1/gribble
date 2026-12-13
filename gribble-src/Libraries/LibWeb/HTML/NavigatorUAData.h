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
    // The NavigatorUAData of a navigator whose relevant settings object is the given one.
    [[nodiscard]] static GC::Ref<NavigatorUAData> create(EnvironmentSettingsObject&);

    virtual ~NavigatorUAData() override;

    bool mobile() const { return m_values.mobile; }
    Utf16String platform() const { return Utf16String::from_utf8(m_values.platform); }
    Identity::UserAgentClientHintValues const& values() const { return m_values; }

private:
    explicit NavigatorUAData(Identity::UserAgentClientHintValues);

    Identity::UserAgentClientHintValues m_values;
};

}
