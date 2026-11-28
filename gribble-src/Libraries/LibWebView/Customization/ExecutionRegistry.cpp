/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/Random.h>
#include <AK/StdLibExtras.h>
#include <LibWebView/Customization/ExecutionRegistry.h>

namespace WebView::Customization {

NonnullRefPtr<ExecutionOwner> ExecutionOwner::create()
{
    return adopt_ref(*new ExecutionOwner);
}

static bool valid_installation_id(StringView id)
{
    if (id.is_empty() || id.length() > ExecutionRegistry::maximum_installation_id_bytes)
        return false;
    for (auto ch : id.bytes()) {
        if (!((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || ch == '-' || ch == '_'))
            return false;
    }
    return true;
}

u64 ExecutionRegistry::token_key(CapabilityToken const& token)
{
    u64 key = 0;
    for (size_t i = 0; i < sizeof(key); ++i)
        key |= static_cast<u64>(token.bytes[i]) << (i * 8);
    return key;
}

bool ExecutionRegistry::is_known_capability(Capability capability)
{
    switch (capability) {
    case Capability::ValueRead:
    case Capability::ValueWrite:
    case Capability::AddStyle:
    case Capability::Menu:
    case Capability::OpenTab:
    case Capability::Clipboard:
    case Capability::Notification:
    case Capability::Network:
    case Capability::Download:
    case Capability::Resources:
    case Capability::TabStorage:
        return true;
    }
    return false;
}

bool ExecutionRegistry::has_capability(ReadonlySpan<Capability> capabilities, Capability requested)
{
    return capabilities.contains_slow(requested);
}

ErrorOr<CapabilityToken, IssueError> ExecutionRegistry::issue(NonnullRefPtr<ExecutionOwner> owner, String installation_id, u64 revision, ExecutionContext context, ReadonlySpan<Capability> grants)
{
    if (installation_id.is_empty() || !valid_installation_id(installation_id))
        return IssueError::InvalidInstallationId;
    if (revision == 0)
        return IssueError::InvalidRevision;
    if (context.tab_id <= 0 || context.frame_id.namespace_id == 0 || context.frame_id.local_id == 0 || context.document_id.namespace_id == 0 || context.document_id.local_id == 0)
        return IssueError::InvalidContext;
    if (m_records.size() >= maximum_live_handles)
        return IssueError::CapacityExceeded;

    Vector<Capability> copied_grants;
    copied_grants.ensure_capacity(grants.size());
    for (auto grant : grants) {
        if (!is_known_capability(grant))
            return IssueError::UnknownCapability;
        if (has_capability(copied_grants, grant))
            return IssueError::DuplicateCapability;
        copied_grants.append(grant);
    }

    CapabilityToken token;
    u64 key = 0;
    bool found_unique_key = false;
    for (size_t attempt = 0; attempt < 16; ++attempt) {
        token.bytes = get_random<Array<u8, 32>>();
        key = token_key(token);
        if (!m_records.contains(key)) {
            found_unique_key = true;
            break;
        }
    }
    if (!found_unique_key)
        return IssueError::TokenGenerationFailed;

    m_records.set(key, Record {
                           .token = token,
                           .owner = move(owner),
                           .installation_id = move(installation_id),
                           .revision = revision,
                           .context = context,
                           .grants = move(copied_grants),
                       });
    return token;
}

bool ExecutionRegistry::still_matches(Record const& record, CapabilityToken const& token, ExecutionOwner const& owner, ExecutionContext const& context, StringView installation_id, u64 revision) const
{
    return record.token == token
        && record.owner.ptr() == &owner
        && record.context == context
        && record.installation_id == installation_id
        && record.revision == revision;
}

ErrorOr<Authorization, ValidationError> ExecutionRegistry::validate(CapabilityToken const& token, ExecutionOwner const& owner, Capability requested)
{
    auto key = token_key(token);
    auto it = m_records.find(key);
    if (it == m_records.end() || it->value.token != token)
        return ValidationError::UnknownToken;

    // Copy all state before invoking browser lifecycle code. The callback may reenter
    // the registry and revoke this record, so no map reference survives the call.
    auto snapshot = it->value;
    bool is_current = m_is_context_current(snapshot.context);

    it = m_records.find(key);
    if (it == m_records.end() || !still_matches(it->value, snapshot.token, *snapshot.owner, snapshot.context, snapshot.installation_id, snapshot.revision))
        return ValidationError::RevokedDuringValidation;
    if (snapshot.owner.ptr() != &owner)
        return ValidationError::WrongOwner;
    if (!is_current)
        return ValidationError::StaleContext;
    if (!is_known_capability(requested) || !has_capability(snapshot.grants, requested))
        return ValidationError::MissingCapability;

    return Authorization {
        .token = snapshot.token,
        .installation_id = snapshot.installation_id,
        .revision = snapshot.revision,
        .context = snapshot.context,
        .capability = requested,
    };
}

void ExecutionRegistry::revoke(CapabilityToken const& token)
{
    auto key = token_key(token);
    auto it = m_records.find(key);
    if (it != m_records.end() && it->value.token == token)
        m_records.remove(key);
}

void ExecutionRegistry::revoke_document(Web::HTML::CrossProcessId const& document_id)
{
    Vector<u64> keys_to_remove;
    for (auto const& record : m_records) {
        if (record.value.context.document_id == document_id)
            keys_to_remove.append(record.key);
    }
    for (auto key : keys_to_remove)
        m_records.remove(key);
}

void ExecutionRegistry::revoke_installation(StringView installation_id)
{
    Vector<u64> keys_to_remove;
    for (auto const& record : m_records) {
        if (record.value.installation_id == installation_id)
            keys_to_remove.append(record.key);
    }
    for (auto key : keys_to_remove)
        m_records.remove(key);
}

void ExecutionRegistry::revoke_owner(ExecutionOwner const& owner)
{
    Vector<u64> keys_to_remove;
    for (auto const& record : m_records) {
        if (record.value.owner.ptr() == &owner)
            keys_to_remove.append(record.key);
    }
    for (auto key : keys_to_remove)
        m_records.remove(key);
}

}
