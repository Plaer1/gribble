/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Error.h>
#include <AK/kmalloc.h>
#include <AK/NonnullOwnPtr.h>
#include <AK/NonnullRefPtr.h>
#include <AK/String.h>
#include <AK/Utf16String.h>
#include <LibCore/File.h>
#include <LibUserCSSCompilerClient/CompilerIdentity.h>
#include <LibUserCSSCompilerClient/Result.h>
#include <LibJS/Runtime/ExecutionContext.h>
#include <LibJS/Runtime/VM.h>

namespace UserCSSCompiler {

struct ResourceMeasurementFiles {
    NonnullOwnPtr<Core::File> statm;
    NonnullOwnPtr<Core::File> status;
};

class Compiler {
public:
    AK_ALLOC_WITH_KMALLOC;

    static ErrorOr<NonnullOwnPtr<Compiler>> create(CompilerKind kind = CompilerKind::Less);
    static ErrorOr<ResourceMeasurementFiles> open_resource_measurement_files();
    static ErrorOr<NonnullOwnPtr<Compiler>> create(ResourceMeasurementFiles, CompilerKind kind = CompilerKind::Less);
    StringView identity() const { return compiler_identity_for_kind(m_kind); }
    ErrorOr<Result> compile(StringView source, StringView modify_vars_json);
    bool has_resource_limit_baseline() const { return m_has_resource_limit_baseline; }
    u64 resource_limit_baseline_bytes() const { return m_resource_limit_baseline_bytes; }
    bool has_data_limit_baseline() const { return m_has_data_limit_baseline; }
    u64 data_limit_baseline_bytes() const { return m_data_limit_baseline_bytes; }

private:
    Compiler(CompilerKind, NonnullRefPtr<JS::VM>, NonnullOwnPtr<JS::ExecutionContext>);
    ErrorOr<void> initialize(Optional<ResourceMeasurementFiles> = {});

    CompilerKind m_kind { CompilerKind::Less };
    NonnullRefPtr<JS::VM> m_vm;
    NonnullOwnPtr<JS::ExecutionContext> m_execution_context;
    JS::Realm* m_realm { nullptr };
    bool m_has_resource_limit_baseline { false };
    u64 m_resource_limit_baseline_bytes { 0 };
    bool m_has_data_limit_baseline { false };
    u64 m_data_limit_baseline_bytes { 0 };
};

}
