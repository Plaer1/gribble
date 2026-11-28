/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <LibCore/Process.h>
#include <UserCSSCompiler/Compiler.h>
#include <UserCSSCompiler/ConnectionFromClient.h>

namespace UserCSSCompiler {

ConnectionFromClient::ConnectionFromClient(NonnullOwnPtr<IPC::Transport> transport, Compiler& compiler)
    : IPC::ConnectionFromClient<UserCSSCompilerClientEndpoint, UserCSSCompilerServerEndpoint>(*this, move(transport), 0)
    , m_compiler(compiler)
{
    set_peer_owns_this_process(true);
}

void ConnectionFromClient::compile(u64 request_id, String source, String modify_vars_json)
{
    if (m_received_request) {
        did_misbehave("one-shot compiler accepts one request");
        return;
    }
    m_received_request = true;

    auto result = m_compiler.compile(source.bytes_as_string_view(), modify_vars_json.bytes_as_string_view());
    if (result.is_error()) {
        async_compiled(request_id, false, {}, "compile-failed"_string, 0, 0, MUST(String::from_utf8(m_compiler.identity())));
        return;
    }
    auto compiled = result.release_value();
    async_compiled(request_id, compiled.success, move(compiled.css), move(compiled.error_code), compiled.line, compiled.column, MUST(String::from_utf8(m_compiler.identity())));
}

void ConnectionFromClient::die()
{
    Core::Process::terminate_immediately(0);
}

}
