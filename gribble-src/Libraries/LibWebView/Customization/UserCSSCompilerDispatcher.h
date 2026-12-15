/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Error.h>
#include <AK/Function.h>
#include <AK/HashMap.h>
#include <AK/NonnullRefPtr.h>
#include <AK/Optional.h>
#include <AK/String.h>
#include <AK/StringView.h>
#include <AK/Types.h>
#include <AK/Vector.h>
#include <LibWebView/Export.h>
#include <LibUserCSSCompilerClient/Client.h>

namespace WebView::Customization {

// Serializes one-shot compiler helpers. Callers provide browser-owned session and installation identity, never page
// data. Pending work for a style installation incarnation is coalesced to its newest request. Superseding active work
// closes and terminates that helper, discarding its result. A terminal ProcessMonitor event is required before another
// child is launched.
class WEBVIEW_API UserCSSCompilerDispatcher {
public:
    using Completion = Function<void(UserCSSCompiler::Result)>;

    static UserCSSCompilerDispatcher& the();

    ErrorOr<void> submit(u64 session_id, UserCSSCompiler::CompilerKind, String installation_id, String installation_incarnation, String source, String modify_vars_json, Completion);
    ErrorOr<void> submit(u64 session_id, String installation_id, String installation_incarnation, String source, String modify_vars_json, Completion);
    void cancel_installation(u64 session_id, StringView installation_id, StringView installation_incarnation);
    void cancel_session(u64 session_id);
    void shutdown();
    void process_did_exit(u64 child_id);

private:
    struct Key {
        u64 session_id { 0 };
        String installation_id;
        String installation_incarnation;

        bool operator==(Key const&) const = default;
    };

    struct Job {
        Key key;
        UserCSSCompiler::CompilerKind compiler_kind { UserCSSCompiler::CompilerKind::Less };
        String source;
        String modify_vars_json;
        u64 delivery_id { 0 };
        size_t retained_payload_bytes { 0 };
    };

    struct Delivery {
        Key key;
        Completion completion;
        Optional<UserCSSCompiler::Result> queued_result;
    };

    struct CachedCompilation {
        Job input;
        UserCSSCompiler::Result result;
    };

    struct ActiveJob {
        Job job;
        NonnullRefPtr<UserCSSCompiler::Client> client;
        u64 child_id { 0 };
        u64 request_id { 0 };
        bool callback_settled { false };
    };

    void cancel_matching(Function<bool(Key const&)> const&, StringView reason, bool notify_callbacks);
    void start_next();
    void schedule_next();
    void did_receive_result(u64 child_id, UserCSSCompiler::Result);
    void queue_delivery(u64 delivery_id, UserCSSCompiler::Result);
    void deliver_now(u64 delivery_id, UserCSSCompiler::Result);
    void deliver_queued(u64 delivery_id);
    static UserCSSCompiler::Result failure(StringView code);

    Vector<Job> m_pending;
    Optional<ActiveJob> m_active;
    Optional<CachedCompilation> m_last_compilation;
    HashMap<u64, Delivery> m_deliveries;
    size_t m_pending_payload_bytes { 0 };
    u64 m_next_request_id { 1 };
#if defined(AK_OS_LINUX)
    u64 m_next_delivery_id { 1 };
#endif
    bool m_next_scheduled { false };
    bool m_is_shutting_down { false };
};

}
