/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Error.h>
#include <AK/Function.h>
#include <AK/NonnullOwnPtr.h>
#include <AK/Optional.h>
#include <AK/Weakable.h>
#include <LibCore/Process.h>
#include <LibDevTools/Forward.h>

namespace DevTools {

class DEVTOOLS_API FirefoxClient : public Weakable<FirefoxClient> {
public:
    AK_ALLOC_WITH_KMALLOC;

    static NonnullOwnPtr<FirefoxClient> create();
    ~FirefoxClient();

    ErrorOr<void> ensure_running(u16 port, u64 tab_id);
    bool is_running() const;
    void notify_process_exited(pid_t);

    Function<void(pid_t)> on_process_spawned;

private:
    FirefoxClient() = default;

    Optional<pid_t> m_process_id;
};

}
