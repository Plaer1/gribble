/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Function.h>
#include <AK/NonnullOwnPtr.h>
#include <AK/String.h>
#include <LibIPC/ConnectionToServer.h>
#include <LibWebView/ChildIdentity.h>
#include <LibUserCSSCompilerClient/CompilerIdentity.h>
#include <LibUserCSSCompilerClient/Result.h>
#include <UserCSSCompiler/UserCSSCompilerClientEndpoint.h>
#include <UserCSSCompiler/UserCSSCompilerServerEndpoint.h>

namespace UserCSSCompiler {

class Client final
    : public IPC::ConnectionToServer<UserCSSCompilerClientEndpoint, UserCSSCompilerServerEndpoint>
    , public UserCSSCompilerServerEndpoint {
public:
    explicit Client(NonnullOwnPtr<IPC::Transport>, CompilerKind expected_kind = CompilerKind::Less);

    WebView::ChildIdentity child_identity() const { return m_child_identity; }
    void set_child_identity(WebView::ChildIdentity identity) { m_child_identity = identity; }

    void compile(u64 request_id, String source, String modify_vars_json);
    u64 child_id() const { return m_child_identity.child_id; }
    pid_t pid() const { return m_child_identity.pid; }

    Function<void(Result)> on_result;

private:
    void die() override;
    void compiled(u64 request_id, bool success, String css, String error_code, u32 line, u32 column, String compiler_identity) override;

    WebView::ChildIdentity m_child_identity;
    CompilerKind m_expected_kind { CompilerKind::Less };
    Optional<u64> m_expected_request_id;
};

}
