/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <LibCore/EventLoop.h>
#include <LibUserCSSCompilerClient/Client.h>

namespace UserCSSCompiler {

Client::Client(NonnullOwnPtr<IPC::Transport> transport, CompilerKind expected_kind)
    : IPC::ConnectionToServer<UserCSSCompilerClientEndpoint, UserCSSCompilerServerEndpoint>(*this, move(transport))
    , m_expected_kind(expected_kind)
{
}

void Client::die()
{
    if (auto callback = move(on_result))
        Core::deferred_invoke([callback = move(callback)]() mutable { callback(Result { false, {}, "helper-disconnected"_string, 0, 0 }); });
}

void Client::compile(u64 request_id, String source, String modify_vars_json)
{
    VERIFY(!m_expected_request_id.has_value());
    m_expected_request_id = request_id;
    async_compile(request_id, move(source), move(modify_vars_json));
}

void Client::compiled(u64 request_id, bool success, String css, String error_code, u32 line, u32 column, String compiler_identity)
{
    if (!m_expected_request_id.has_value() || *m_expected_request_id != request_id || !on_result)
        return;
    m_expected_request_id.clear();
    auto callback = move(on_result);
    if (compiler_identity != compiler_identity_for_kind(m_expected_kind)) {
        success = false;
        css = {};
        error_code = "compiler-identity-mismatch"_string;
    }
    callback(Result { success, move(css), move(error_code), line, column, move(compiler_identity) });
}

}
