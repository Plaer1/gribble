/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Optional.h>
#include <AK/Types.h>

namespace RequestServer {

// One-shot identity gate for the asynchronous CNAME candidate round trip. The
// IPC connection supplies the client identity; request ID and random nonce
// prevent stale/replayed responses from continuing a replacement request.
class CnameDecisionGate {
public:
    bool begin(int client_id, u64 request_id, u64 nonce)
    {
        if (m_pending)
            return false;
        m_client_id = client_id;
        m_request_id = request_id;
        m_nonce = nonce;
        m_pending = true;
        return true;
    }

    bool consume(int client_id, u64 request_id, u64 nonce)
    {
        if (!m_pending || m_client_id != client_id || m_request_id != request_id || m_nonce != nonce)
            return false;
        cancel();
        return true;
    }

    bool expire()
    {
        if (!m_pending)
            return false;
        cancel();
        return true;
    }

    void cancel()
    {
        m_pending = false;
        m_client_id = -1;
        m_request_id = 0;
        m_nonce = 0;
    }

    bool is_pending() const { return m_pending; }

private:
    int m_client_id { -1 };
    u64 m_request_id { 0 };
    u64 m_nonce { 0 };
    bool m_pending { false };
};

}
