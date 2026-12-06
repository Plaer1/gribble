/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Error.h>
#include <AK/HashMap.h>
#include <AK/Optional.h>
#include <AK/String.h>
#include <AK/StringView.h>
#include <AK/Vector.h>
#include <LibWebCommon/Export.h>

namespace Web {

enum class DynamicBlockingAction {
    Block,
    Allow,
    Noop,
};

struct WEBCOMMON_API DynamicBlockingRule {
    String source_host;
    String destination_host;
    String type;
    DynamicBlockingAction action;

    bool operator==(DynamicBlockingRule const&) const = default;
};

struct WEBCOMMON_API DynamicBlockingDiagnostic {
    size_t line_number { 0 };
    String message;
};

struct WEBCOMMON_API DynamicBlockingImportResult {
    Vector<DynamicBlockingDiagnostic> diagnostics;
    size_t imported_rule_count { 0 };
};

struct WEBCOMMON_API DynamicBlockingDecision {
    DynamicBlockingAction action { DynamicBlockingAction::Noop };
    Optional<DynamicBlockingRule> matched_rule;
};

// Each instance is an isolated profile's working and permanent rule set.
class WEBCOMMON_API DynamicContentBlockingRules {
public:
    static constexpr size_t maximum_import_bytes = 1024 * 1024;
    static constexpr size_t maximum_rules = 10'000;

    ErrorOr<DynamicBlockingImportResult> replace_rules(StringView);
    ErrorOr<void> set_rule(StringView source_host, StringView destination_host, StringView type, DynamicBlockingAction);
    ErrorOr<bool> remove_rule(StringView source_host, StringView destination_host, StringView type);
    ErrorOr<void> commit();
    ErrorOr<void> revert();

    DynamicBlockingDecision evaluate(StringView source_url, StringView destination_url, StringView type) const;
    String export_rules() const;
    size_t rule_count() const { return m_working_rules.size(); }

private:
    Vector<DynamicBlockingRule> m_permanent_rules;
    Vector<DynamicBlockingRule> m_working_rules;
    HashMap<String, DynamicBlockingRule> m_permanent_index;
    HashMap<String, DynamicBlockingRule> m_working_index;
};

}
