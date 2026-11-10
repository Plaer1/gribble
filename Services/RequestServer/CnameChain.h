/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/ByteString.h>
#include <AK/GenericShorthands.h>
#include <AK/HashTable.h>
#include <AK/Optional.h>
#include <AK/Vector.h>
#include <LibDNS/Message.h>

namespace RequestServer {

// A bounded chain extracted only from the already-completed A/AAAA lookup.
// It never performs another lookup. The reported TTL is the minimum original
// DNS RR TTL, not remaining cache lifetime; callers must not persist/cache this alias.
struct CnameChain {
    Vector<ByteString> names;
    u32 minimum_record_ttl_seconds { 0 };
};

inline constexpr size_t maximum_cname_chain_length = 16;

// DNS canonical names are absolute and end in a root dot. Request and URL
// hostnames use the equivalent spelling without that dot, so remove exactly
// the terminal root label before handing a name to the browser-side matcher.
static Optional<ByteString> matcher_host_name(DNS::Messages::DomainName const& name)
{
    auto canonical = name.canonicalized().to_canonical_string();
    if (canonical.is_empty() || canonical == "."sv || !canonical.ends_with("."sv))
        return {};
    return canonical.substring(0, canonical.length() - 1);
}

Optional<CnameChain> extract_cname_chain(DNS::Messages::DomainName const& original_name, Vector<DNS::Messages::ResourceRecord> const& records);

inline Optional<CnameChain> extract_cname_chain(DNS::Messages::DomainName const& original_name, Vector<DNS::Messages::ResourceRecord> const& records)
{
    using namespace DNS::Messages;
    auto current = original_name.canonicalized();
    if (!current.is_valid())
        return {};
    CnameChain result;
    HashTable<ByteString> visited;
    auto original = current.to_canonical_string();
    auto original_host = matcher_host_name(current);
    if (!original_host.has_value())
        return {};
    visited.set(original);
    bool first = true;

    for (size_t depth = 0; depth < maximum_cname_chain_length; ++depth) {
        Optional<ByteString> matching_target;
        Optional<u32> matching_ttl;
        for (auto const& record : records) {
            if (record.type == ResourceType::CNAME && record.class_ == Class::IN && record.name.equals_ignoring_case(current)) {
                auto cname = record.record.get_pointer<Records::CNAME>();
                if (!cname || !cname->names.is_valid())
                    return {};
                auto canonical_target = cname->names.canonicalized().to_canonical_string();
                if (canonical_target.is_empty())
                    return {};
                if (matching_target.has_value() && *matching_target != canonical_target)
                    return {};
                matching_target = canonical_target;
                matching_ttl = matching_ttl.has_value() ? min(*matching_ttl, record.ttl) : record.ttl;
            }
        }
        if (!matching_target.has_value())
            break;

        auto target_text = *matching_target;
        auto canonical_target = DomainName::from_string(target_text.view());
        if (!canonical_target.is_valid() || visited.contains(target_text))
            return {};
        visited.set(target_text);
        if (first) {
            result.names.append(move(*original_host));
            result.minimum_record_ttl_seconds = *matching_ttl;
            first = false;
        } else {
            result.minimum_record_ttl_seconds = min(result.minimum_record_ttl_seconds, *matching_ttl);
        }
        auto target_host = matcher_host_name(canonical_target);
        if (!target_host.has_value())
            return {};
        result.names.append(move(*target_host));
        current = move(canonical_target);
    }

    // A chain still continuing at the cap is malformed for this contract; fail closed to
    // ordinary original-host behavior rather than returning a partial chain.
    for (auto const& record : records) {
        if (record.type == ResourceType::CNAME && record.class_ == Class::IN && record.name.equals_ignoring_case(current))
            return {};
    }
    if (first)
        return {};
    return result;
}

}
