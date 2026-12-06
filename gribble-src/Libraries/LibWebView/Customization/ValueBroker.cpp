/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/Array.h>
#include <AK/Checked.h>
#include <LibWebView/Customization/ValueBroker.h>

namespace WebView::Customization {

ValueBroker::ValueBroker(Store& store, ExecutionRegistry& registry)
    : m_store(store)
    , m_registry(registry)
{
}

static Error authorization_error(ValidationError error)
{
    switch (error) {
    case ValidationError::UnknownToken:
        return Error::from_string_literal("Customization value capability is unknown");
    case ValidationError::WrongOwner:
        return Error::from_string_literal("Customization value capability belongs to another owner");
    case ValidationError::StaleContext:
        return Error::from_string_literal("Customization value capability context is stale");
    case ValidationError::RevokedDuringValidation:
        return Error::from_string_literal("Customization value capability was revoked during validation");
    case ValidationError::MissingCapability:
        return Error::from_string_literal("Customization value capability was not granted");
    }
    VERIFY_NOT_REACHED();
}

ErrorOr<Authorization> ValueBroker::authorize(CapabilityToken const& token, ExecutionOwner const& owner, Capability capability, ReadonlySpan<StringView> required_metadata_grants)
{
    auto authorization_result = m_registry.validate(token, owner, capability);
    if (authorization_result.is_error())
        return authorization_error(authorization_result.error());
    auto authorization = authorization_result.release_value();

    auto active = TRY(m_store.active_revisioned_installation(authorization.installation_id));
    if (!active.has_value() || !active->is_active || active->installation.kind != Kind::Script || !active->installation.enabled || active->revision != authorization.revision)
        return Error::from_string_literal("Customization value capability no longer matches an enabled script revision");

    bool metadata_grant_present = false;
    for (auto const& grant : active->installation.grants) {
        for (auto required_grant : required_metadata_grants) {
            if (grant == required_grant) {
                metadata_grant_present = true;
                break;
            }
        }
        if (metadata_grant_present)
            break;
    }
    if (!metadata_grant_present)
        return Error::from_string_literal("Customization script metadata does not grant this value operation");

    return authorization;
}

ErrorOr<Optional<Value>> ValueBroker::get(CapabilityToken const& token, ExecutionOwner const& owner, StringView key)
{
    auto required_grants = Array { "GM_getValue"sv, "GM.getValue"sv, "GM_getValues"sv, "GM.getValues"sv };
    auto authorization = TRY(authorize(token, owner, Capability::ValueRead, required_grants));
    return m_store.get_value(authorization.installation_id, key);
}

ErrorOr<void> ValueBroker::set(CapabilityToken const& token, ExecutionOwner const& owner, StringView key, StringView data)
{
    auto required_grants = Array { "GM_setValue"sv, "GM.setValue"sv };
    auto authorization = TRY(authorize(token, owner, Capability::ValueWrite, required_grants));
    return m_store.set_value(authorization.installation_id, key, data);
}

ErrorOr<Vector<String>> ValueBroker::set_many(CapabilityToken const& token, ExecutionOwner const& owner, ReadonlySpan<ValueMutation> mutations)
{
    auto required_grants = Array { "GM_setValues"sv, "GM.setValues"sv };
    auto authorization = TRY(authorize(token, owner, Capability::ValueWrite, required_grants));
    for (auto const& mutation : mutations) {
        if (!mutation.data.has_value())
            return Error::from_string_literal("GM.setValues batch contains a deletion");
    }
    return m_store.apply_value_mutations(authorization.installation_id, mutations);
}

ErrorOr<Vector<String>> ValueBroker::remove_many(CapabilityToken const& token, ExecutionOwner const& owner, ReadonlySpan<ValueMutation> mutations)
{
    auto required_grants = Array { "GM_deleteValues"sv, "GM.deleteValues"sv };
    auto authorization = TRY(authorize(token, owner, Capability::ValueWrite, required_grants));
    for (auto const& mutation : mutations) {
        if (mutation.data.has_value())
            return Error::from_string_literal("GM.deleteValues batch contains a stored value");
    }
    return m_store.apply_value_mutations(authorization.installation_id, mutations);
}

ErrorOr<BrokerValueKeyPage> ValueBroker::list(CapabilityToken const& token, ExecutionOwner const& owner, size_t offset, size_t limit)
{
    if (limit == 0 || limit > maximum_page_size)
        return Error::from_string_literal("Customization value page limit must be between 1 and 100");
    Checked<size_t> end_offset = offset;
    end_offset += limit;
    if (end_offset.has_overflow())
        return Error::from_string_literal("Customization value page offset is out of range");

    auto required_grants = Array { "GM_listValues"sv, "GM.listValues"sv };
    auto authorization = TRY(authorize(token, owner, Capability::ValueRead, required_grants));
    auto stored_page = TRY(m_store.list_value_keys(authorization.installation_id, offset, limit));

    BrokerValueKeyPage result;
    size_t result_bytes = 0;
    for (auto& key : stored_page.keys) {
        Checked<size_t> next_bytes = result_bytes;
        next_bytes += key.bytes().size();
        if (next_bytes.has_overflow())
            return Error::from_string_literal("Customization value page byte count overflowed");
        if (next_bytes.value() > maximum_page_bytes) {
            result.has_more = true;
            break;
        }
        result_bytes = next_bytes.value();
        result.keys.append(move(key));
    }
    result.has_more = result.has_more || stored_page.has_more;
    result.next_offset = offset + result.keys.size();
    return result;
}

ErrorOr<void> ValueBroker::remove(CapabilityToken const& token, ExecutionOwner const& owner, StringView key)
{
    auto required_grants = Array { "GM_deleteValue"sv, "GM.deleteValue"sv };
    auto authorization = TRY(authorize(token, owner, Capability::ValueWrite, required_grants));
    return m_store.remove_value(authorization.installation_id, key);
}

}
