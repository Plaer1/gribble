/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <LibIPC/ConnectionFromClient.h>
#include <LibUserCSSCompilerClient/Client.h>
#include <UserCSSCompiler/Forward.h>

namespace UserCSSCompiler {

class Compiler;

class ConnectionFromClient final
    : public IPC::ConnectionFromClient<UserCSSCompilerClientEndpoint, UserCSSCompilerServerEndpoint> {
    C_OBJECT(ConnectionFromClient);

public:
    virtual void die() override;

private:
    explicit ConnectionFromClient(NonnullOwnPtr<IPC::Transport>, Compiler&);
    virtual void compile(u64 request_id, String source, String modify_vars_json) override;

    Compiler& m_compiler;
    bool m_received_request { false };
};

}
