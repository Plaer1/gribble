/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/NumericLimits.h>
#include <AK/JsonObject.h>
#include <AK/JsonParser.h>
#include <AK/JsonValue.h>
#include <AK/StdLibExtras.h>
#include <LibWebCommon/Customization/PendingDocumentScriptSnapshotCache.h>

namespace Web::Customization {

static bool add_size(size_t& total, size_t amount)
{
    if (amount > NumericLimits<size_t>::max() - total)
        return false;
    total += amount;
    return true;
}

static bool has_issue_for(ReadonlySpan<WireDocumentScriptSnapshotIssue> issues, WireDocumentScriptDescriptor const& descriptor)
{
    for (auto const& issue : issues) {
        if (issue.installation_id == descriptor.installation_id && issue.revision == descriptor.revision)
            return true;
    }
    return false;
}

static void add_capacity_issue(Vector<WireDocumentScriptSnapshotIssue>& issues, WireDocumentScriptDescriptor const& descriptor)
{
    if (!has_issue_for(issues, descriptor))
        issues.append({ descriptor.installation_id, descriptor.revision, "pending-snapshot-capacity"_string });
}

static Optional<size_t> decoded_values_size(ReadonlySpan<WireDocumentScriptValueSet> value_sets)
{
    size_t size = 0;
    for (auto const& set : value_sets) {
        for (auto const& value : set.values) {
            if (!add_size(size, value.key.bytes().size()) || !add_size(size, value.serialized_value.bytes().size()))
                return {};
        }
    }
    return size;
}

static Optional<String> descriptor_incarnation(WireDocumentScriptDescriptor const& descriptor)
{
    if (descriptor.gm.is_empty())
        return {};
    auto parsed = JsonParser::parse(descriptor.gm.bytes_as_string_view());
    if (parsed.is_error() || !parsed.value().is_object())
        return {};
    auto data = parsed.value().as_object().get_object("data"sv);
    if (!data.has_value())
        return {};
    auto incarnation = data->get_string("installationIncarnation"sv);
    if (!incarnation.has_value() || incarnation->is_empty())
        return {};
    return *incarnation;
}

static bool descriptor_matches_incarnation(WireDocumentScriptDescriptor const& descriptor, StringView incarnation)
{
    auto current = descriptor_incarnation(descriptor);
    return current.has_value() && *current == incarnation;
}

static bool refresh_retained_size(PendingDocumentScriptSnapshot& snapshot)
{
    auto descriptors = serialize_wire_document_script_descriptors(snapshot.descriptors);
    if (descriptors.is_error())
        return false;
    auto values = serialize_wire_document_script_values(snapshot.value_sets, snapshot.descriptors);
    if (values.is_error())
        return false;
    auto decoded_size = decoded_values_size(snapshot.value_sets);
    if (!decoded_size.has_value())
        return false;

    size_t retained_size = descriptors.value().bytes().size();
    if (!add_size(retained_size, values.value().size()) || !add_size(retained_size, decoded_size.value()))
        return false;
    snapshot.retained_bytes = retained_size;
    return true;
}

static bool filter_stale_installation(PendingDocumentScriptSnapshot& snapshot, StringView installation_id, StringView current_incarnation)
{
    Vector<WireDocumentScriptSnapshotIssue> stale;
    for (auto const& descriptor : snapshot.descriptors) {
        if (descriptor.installation_id != installation_id || descriptor_matches_incarnation(descriptor, current_incarnation))
            continue;
        stale.append({ descriptor.installation_id, descriptor.revision, "installation-incarnation-stale"_string });
    }
    if (stale.is_empty())
        return false;
    for (auto const& issue : stale) {
        if (!snapshot.issues.contains([&](auto const& existing) { return existing.installation_id == issue.installation_id && existing.revision == issue.revision; }))
            snapshot.issues.append(issue);
    }
    snapshot.descriptors.remove_all_matching([&](auto const& descriptor) {
        return descriptor.installation_id == installation_id && !descriptor_matches_incarnation(descriptor, current_incarnation);
    });
    snapshot.value_sets.remove_all_matching([&](auto const& values) {
        return values.installation_id == installation_id
            && !snapshot.descriptors.contains([&](auto const& descriptor) {
                return descriptor.installation_id == values.installation_id && descriptor.revision == values.revision && descriptor.needs_values;
            });
    });
    return true;
}

static bool filter_untracked_installations(PendingDocumentScriptSnapshot& snapshot, HashMap<String, String> const& tracked_incarnations)
{
    Vector<WireDocumentScriptSnapshotIssue> untracked;
    for (auto const& descriptor : snapshot.descriptors) {
        if (tracked_incarnations.contains(descriptor.installation_id))
            continue;
        untracked.append({ descriptor.installation_id, descriptor.revision, "installation-incarnation-gate-full"_string });
    }
    if (untracked.is_empty())
        return false;
    for (auto const& issue : untracked) {
        if (!snapshot.issues.contains([&](auto const& existing) { return existing.installation_id == issue.installation_id && existing.revision == issue.revision; }))
            snapshot.issues.append(issue);
    }
    snapshot.descriptors.remove_all_matching([&](auto const& descriptor) {
        return !tracked_incarnations.contains(descriptor.installation_id);
    });
    snapshot.value_sets.remove_all_matching([&](auto const& values) {
        return !snapshot.descriptors.contains([&](auto const& descriptor) {
            return descriptor.installation_id == values.installation_id && descriptor.revision == values.revision && descriptor.needs_values;
        });
    });
    return true;
}

PendingDocumentScriptSnapshotAdmission PendingDocumentScriptSnapshotCache::admit(HTML::CrossProcessId document_id,
    HTML::CrossProcessId navigable_id,
    Utf16String navigation_id,
    Vector<WireDocumentScriptDescriptor>&& descriptors,
    Vector<WireDocumentScriptValueSet>&& value_sets,
    Vector<WireDocumentScriptSnapshotIssue>&& issues,
    size_t encoded_descriptor_bytes,
    size_t encoded_sidecar_bytes)
{
    if (m_entries.contains(document_id)) {
        remove_entry(document_id);
        return { .result = PendingDocumentScriptSnapshotAdmission::Result::DuplicateDocumentId, .issues_to_report = {} };
    }

    bool any_incarnation_filtered = false;
    for (auto const& descriptor : descriptors) {
        auto current = m_current_installation_incarnations.get(descriptor.installation_id);
        bool is_stale = current.has_value()
            ? (current->is_empty() || !descriptor_matches_incarnation(descriptor, *current))
            : m_installation_incarnation_gate_is_saturated;
        if (!is_stale)
            continue;
        if (!has_issue_for(issues, descriptor)) {
            auto code = current.has_value() ? "installation-incarnation-stale"_string : "installation-incarnation-gate-full"_string;
            issues.append({ descriptor.installation_id, descriptor.revision, move(code) });
        }
        any_incarnation_filtered = true;
    }
    if (any_incarnation_filtered) {
        descriptors.remove_all_matching([&](auto const& descriptor) {
            auto current = m_current_installation_incarnations.get(descriptor.installation_id);
            return current.has_value()
                ? (current->is_empty() || !descriptor_matches_incarnation(descriptor, *current))
                : m_installation_incarnation_gate_is_saturated;
        });
        value_sets.remove_all_matching([&](auto const& values) {
            return !descriptors.contains([&](auto const& descriptor) {
                return descriptor.installation_id == values.installation_id && descriptor.revision == values.revision && descriptor.needs_values;
            });
        });
        auto encoded_descriptors = serialize_wire_document_script_descriptors(descriptors);
        auto encoded_values = serialize_wire_document_script_values(value_sets, descriptors);
        if (!encoded_descriptors.is_error() && !encoded_values.is_error()) {
            encoded_descriptor_bytes = encoded_descriptors.value().bytes().size();
            encoded_sidecar_bytes = encoded_values.value().size();
        }
    }

    size_t encoded_size = 0;
    auto decoded_size = decoded_values_size(value_sets);
    bool size_valid = decoded_size.has_value()
        && add_size(encoded_size, encoded_descriptor_bytes)
        && add_size(encoded_size, encoded_sidecar_bytes);

    size_t retained_size = encoded_size;
    if (size_valid)
        size_valid = add_size(retained_size, decoded_size.value());

    bool retained_fits = size_valid && retained_size <= m_maximum_retained_bytes
        && m_retained_bytes <= m_maximum_retained_bytes - retained_size;
    if (!retained_fits) {
        for (auto const& descriptor : descriptors) {
            if (descriptor.needs_values && !has_issue_for(issues, descriptor))
                issues.append({ descriptor.installation_id, descriptor.revision, "pending-value-budget"_string });
        }
        descriptors.remove_all_matching([](auto const& descriptor) { return descriptor.needs_values; });
        value_sets.clear();
        encoded_size = encoded_descriptor_bytes;
        retained_size = encoded_descriptor_bytes;
    }

    bool capacity_available = m_entries.size() < m_maximum_entries
        && encoded_size <= m_maximum_retained_bytes
        && m_retained_bytes <= m_maximum_retained_bytes - encoded_size;
    if (!capacity_available) {
        for (auto const& descriptor : descriptors)
            add_capacity_issue(issues, descriptor);
        descriptors.remove_all_matching([](auto const& descriptor) { return descriptor.needs_values; });
        value_sets.clear();
        encoded_size = encoded_descriptor_bytes;
        retained_size = encoded_descriptor_bytes;

        capacity_available = m_entries.size() < m_maximum_entries
            && encoded_size <= m_maximum_retained_bytes
            && m_retained_bytes <= m_maximum_retained_bytes - encoded_size;
        if (!capacity_available) {
            for (auto const& descriptor : descriptors)
                add_capacity_issue(issues, descriptor);
            return {
                .result = PendingDocumentScriptSnapshotAdmission::Result::RejectedCapacity,
                .issues_to_report = move(issues),
            };
        }
    }

    m_retained_bytes += retained_size;
    m_entries.set(document_id, {
                                   .document_id = document_id,
                                   .navigable_id = navigable_id,
                                   .navigation_id = move(navigation_id),
                                   .descriptors = move(descriptors),
                                   .value_sets = move(value_sets),
                                   .issues = move(issues),
                                   .retained_bytes = retained_size,
                               });
    return {
        .result = PendingDocumentScriptSnapshotAdmission::Result::Stored,
        .issues_to_report = {},
    };
}

bool PendingDocumentScriptSnapshotCache::set_installation_incarnation(StringView installation_id, String incarnation)
{
    auto key = MUST(String::from_utf8(installation_id));
    if (!m_current_installation_incarnations.contains(key)) {
        if (m_current_installation_incarnations.size() >= maximum_installation_incarnation_entries) {
            if (m_installation_incarnation_gate_is_saturated)
                return false;
            m_installation_incarnation_gate_is_saturated = true;
            for (auto& entry : m_entries) {
                auto old_retained_size = entry.value.retained_bytes;
                if (!filter_untracked_installations(entry.value, m_current_installation_incarnations))
                    continue;
                if (!refresh_retained_size(entry.value) || entry.value.retained_bytes > old_retained_size) {
                    entry.value.retained_bytes = old_retained_size;
                    continue;
                }
                VERIFY(m_retained_bytes >= old_retained_size);
                m_retained_bytes -= old_retained_size;
                m_retained_bytes += entry.value.retained_bytes;
            }
            return false;
        }
    }
    m_current_installation_incarnations.set(key, move(incarnation));

    for (auto& entry : m_entries) {
        auto old_retained_size = entry.value.retained_bytes;
        auto changed = filter_stale_installation(entry.value, installation_id, *m_current_installation_incarnations.get(key));
        if (!changed)
            continue;
        if (!refresh_retained_size(entry.value))
            continue;
        // Re-serialization after filtering should never grow the proxy. If it does,
        // retaining the old (larger) charge is conservative and keeps quota accounting safe.
        if (entry.value.retained_bytes > old_retained_size) {
            entry.value.retained_bytes = old_retained_size;
            continue;
        }
        VERIFY(m_retained_bytes >= old_retained_size);
        m_retained_bytes -= old_retained_size;
        m_retained_bytes += entry.value.retained_bytes;
    }
    return true;
}

Optional<PendingDocumentScriptSnapshot> PendingDocumentScriptSnapshotCache::take(HTML::CrossProcessId document_id)
{
    auto snapshot = m_entries.take(document_id);
    if (!snapshot.has_value())
        return {};
    VERIFY(m_retained_bytes >= snapshot->retained_bytes);
    m_retained_bytes -= snapshot->retained_bytes;
    return snapshot;
}

bool PendingDocumentScriptSnapshotCache::discard(HTML::CrossProcessId document_id)
{
    if (!m_entries.contains(document_id))
        return false;
    remove_entry(document_id);
    return true;
}

Optional<PendingDocumentScriptSnapshot> PendingDocumentScriptSnapshotCache::discard_and_take(HTML::CrossProcessId document_id)
{
    return take(document_id);
}

Vector<PendingDocumentScriptSnapshot> PendingDocumentScriptSnapshotCache::take_for_navigation(HTML::CrossProcessId navigable_id, Utf16String const& navigation_id)
{
    Vector<HTML::CrossProcessId> document_ids;
    for (auto const& entry : m_entries) {
        if (entry.value.navigable_id == navigable_id && entry.value.navigation_id == navigation_id)
            document_ids.append(entry.key);
    }
    Vector<PendingDocumentScriptSnapshot> snapshots;
    snapshots.ensure_capacity(document_ids.size());
    for (auto document_id : document_ids) {
        auto snapshot = take(document_id);
        if (snapshot.has_value())
            snapshots.append(snapshot.release_value());
    }
    return snapshots;
}

size_t PendingDocumentScriptSnapshotCache::remove_for_navigation(HTML::CrossProcessId navigable_id, Utf16String const& navigation_id)
{
    Vector<HTML::CrossProcessId> document_ids;
    for (auto const& entry : m_entries) {
        if (entry.value.navigable_id == navigable_id && entry.value.navigation_id == navigation_id)
            document_ids.append(entry.key);
    }
    for (auto document_id : document_ids)
        remove_entry(document_id);
    return document_ids.size();
}

void PendingDocumentScriptSnapshotCache::remove_entry(HTML::CrossProcessId document_id)
{
    auto snapshot = m_entries.take(document_id);
    if (!snapshot.has_value())
        return;
    VERIFY(m_retained_bytes >= snapshot->retained_bytes);
    m_retained_bytes -= snapshot->retained_bytes;
}

}
