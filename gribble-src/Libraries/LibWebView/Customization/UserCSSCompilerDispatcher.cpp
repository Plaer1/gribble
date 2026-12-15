/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/Checked.h>
#include <AK/NeverDestroyed.h>
#include <AK/NumericLimits.h>
#include <LibCore/Process.h>
#include <LibCore/EventLoop.h>
#include <LibUserCSSCompilerClient/Client.h>
#include <LibUserCSSCompilerClient/CompilerIdentity.h>
#include <LibWebView/Application.h>
#include <LibWebView/Customization/UserCSSCompilerDispatcher.h>
#include <LibWebView/HelperProcess.h>

#include <errno.h>

namespace WebView::Customization {

static constexpr int compiler_wall_timeout_ms = 15'000;
static constexpr size_t maximum_cached_compilation_bytes = 512 * 1024;
#if defined(AK_OS_LINUX)
static constexpr size_t maximum_pending_jobs = 8;
static constexpr size_t maximum_pending_payload_bytes = 8 * 1024 * 1024;
static constexpr size_t maximum_outstanding_completions = 32;
static constexpr size_t maximum_identity_component_bytes = 128;
static constexpr size_t maximum_source_bytes = 2 * 1024 * 1024;
static constexpr size_t maximum_modify_vars_bytes = 128 * 1024;
#endif

UserCSSCompilerDispatcher& UserCSSCompilerDispatcher::the()
{
    static NeverDestroyed<UserCSSCompilerDispatcher> dispatcher;
    return dispatcher.get();
}

UserCSSCompiler::Result UserCSSCompilerDispatcher::failure(StringView code)
{
    return { false, {}, MUST(String::from_utf8(code)), 0, 0 };
}

ErrorOr<void> UserCSSCompilerDispatcher::submit(u64 session_id, String installation_id, String installation_incarnation, String source, String modify_vars_json, Completion completion)
{
    return submit(session_id, UserCSSCompiler::CompilerKind::Less, move(installation_id), move(installation_incarnation), move(source), move(modify_vars_json), move(completion));
}

ErrorOr<void> UserCSSCompilerDispatcher::submit(u64 session_id, UserCSSCompiler::CompilerKind compiler_kind, String installation_id, String installation_incarnation, String source, String modify_vars_json, Completion completion)
{
    if (m_is_shutting_down)
        return Error::from_string_literal("The compiler dispatcher is shutting down");
#if !defined(AK_OS_LINUX)
    (void)session_id;
    (void)compiler_kind;
    (void)installation_id;
    (void)installation_incarnation;
    (void)source;
    (void)modify_vars_json;
    (void)completion;
    return Error::from_string_literal("Preprocessing is currently available only in the measured Linux helper");
#else
    if ((compiler_kind != UserCSSCompiler::CompilerKind::Less && compiler_kind != UserCSSCompiler::CompilerKind::Stylus)
        || session_id == 0 || installation_id.is_empty() || installation_id.bytes().size() > maximum_identity_component_bytes || installation_incarnation.is_empty() || installation_incarnation.bytes().size() > maximum_identity_component_bytes || source.is_empty() || source.bytes().size() > maximum_source_bytes || modify_vars_json.bytes().size() > maximum_modify_vars_bytes || !completion)
        return Error::from_errno(EINVAL);

    Key key { session_id, move(installation_id), move(installation_incarnation) };

    Checked<size_t> payload_size = source.bytes().size();
    payload_size += modify_vars_json.bytes().size();
    if (payload_size.has_overflow() || payload_size.value() > maximum_pending_payload_bytes)
        return Error::from_errno(EMSGSIZE);

    Optional<size_t> pending_index;
    for (size_t i = 0; i < m_pending.size(); ++i) {
        if (m_pending[i].key == key) {
            pending_index = i;
            break;
        }
    }
    size_t previous_payload_size = pending_index.has_value() ? m_pending[*pending_index].retained_payload_bytes : 0;
    Checked<size_t> retained_bytes = m_pending_payload_bytes;
    retained_bytes -= previous_payload_size;
    retained_bytes += payload_size.value();
    if (retained_bytes.has_overflow() || retained_bytes.value() > maximum_pending_payload_bytes || (!pending_index.has_value() && m_pending.size() >= maximum_pending_jobs))
        return Error::from_errno(EAGAIN);

    // Reserve bounded callback storage before changing existing jobs. A deferred notification still owns its
    // completion until it is delivered or canceled with its session.
    if (m_deliveries.size() >= maximum_outstanding_completions || m_next_delivery_id == 0)
        return Error::from_errno(EAGAIN);
    auto delivery_id = m_next_delivery_id;
    Delivery delivery { key, move(completion), {} };
    TRY(m_deliveries.try_set(delivery_id, move(delivery)));
    m_next_delivery_id = delivery_id == NumericLimits<u64>::max() ? 0 : delivery_id + 1;

    Optional<u64> superseded_child_id;
    if (m_active.has_value() && m_active->job.key == key && !m_active->callback_settled) {
        m_active->callback_settled = true;
        superseded_child_id = m_active->child_id;
        auto old_delivery_id = exchange(m_active->job.delivery_id, 0);
        queue_delivery(old_delivery_id, failure("superseded"sv));
    }

    Job new_job { move(key), compiler_kind, move(source), move(modify_vars_json), delivery_id, payload_size.value() };
    if (pending_index.has_value()) {
        auto old_delivery_id = m_pending[*pending_index].delivery_id;
        m_pending[*pending_index] = move(new_job);
        queue_delivery(old_delivery_id, failure("superseded"sv));
    } else {
        m_pending.append(move(new_job));
    }
    m_pending_payload_bytes = retained_bytes.value();

    if (superseded_child_id.has_value()) {
        if (m_active.has_value() && m_active->child_id == *superseded_child_id)
            m_active->client->shutdown();
        (void)Application::process_manager().terminate_child(*superseded_child_id, Core::Process::TerminationMode::Forceful);
    }

    schedule_next();
    return {};
#endif
}

void UserCSSCompilerDispatcher::schedule_next()
{
    if (m_is_shutting_down || m_active.has_value() || m_pending.is_empty() || m_next_scheduled)
        return;
    m_next_scheduled = true;
    Core::deferred_invoke([this] {
        m_next_scheduled = false;
        start_next();
    });
}

void UserCSSCompilerDispatcher::start_next()
{
    if (m_is_shutting_down || m_active.has_value() || m_pending.is_empty())
        return;

    auto job = m_pending.take_first();
    VERIFY(m_pending_payload_bytes >= job.retained_payload_bytes);
    m_pending_payload_bytes -= job.retained_payload_bytes;

    if (m_last_compilation.has_value()) {
        auto const& cached = *m_last_compilation;
        if (job.key == cached.input.key && job.compiler_kind == cached.input.compiler_kind
            && job.source == cached.input.source && job.modify_vars_json == cached.input.modify_vars_json
            && cached.result.compiler_identity == UserCSSCompiler::compiler_identity_for_kind(job.compiler_kind)) {
            queue_delivery(job.delivery_id, cached.result);
            schedule_next();
            return;
        }
    }

    if (m_next_request_id == 0) {
        queue_delivery(job.delivery_id, failure("request-id-exhausted"sv));
        schedule_next();
        return;
    }
    auto request_id = m_next_request_id;
    m_next_request_id = request_id == NumericLimits<u64>::max() ? 0 : request_id + 1;

    auto client_or_error = launch_user_css_compiler_process(job.compiler_kind);
    if (client_or_error.is_error()) {
        queue_delivery(job.delivery_id, failure("helper-launch-failed"sv));
        schedule_next();
        return;
    }

    auto client = client_or_error.release_value();
    auto child_id = client->child_id();
    VERIFY(child_id != 0);
    client->on_result = [this, child_id](auto result) mutable { did_receive_result(child_id, move(result)); };
    m_active = ActiveJob { move(job), client, child_id, request_id, false };
    Application::process_manager().force_exit_after_timeout(child_id, compiler_wall_timeout_ms);
    auto& active_job = m_active->job;
    // Stylus's math built-in can invoke Math.random, so a successful output
    // is not necessarily a pure function of its source and variables.
    if (active_job.compiler_kind == UserCSSCompiler::CompilerKind::Less && active_job.retained_payload_bytes <= maximum_cached_compilation_bytes)
        client->compile(request_id, active_job.source, active_job.modify_vars_json);
    else
        client->compile(request_id, move(active_job.source), move(active_job.modify_vars_json));
}

void UserCSSCompilerDispatcher::did_receive_result(u64 child_id, UserCSSCompiler::Result result)
{
    if (!m_active.has_value() || m_active->child_id != child_id || m_active->callback_settled)
        return;

    m_active->callback_settled = true;
    auto delivery_id = exchange(m_active->job.delivery_id, 0);
    auto const& job = m_active->job;
    if (result.success && job.compiler_kind == UserCSSCompiler::CompilerKind::Less
        && job.retained_payload_bytes <= maximum_cached_compilation_bytes
        && result.css.bytes().size() <= maximum_cached_compilation_bytes - job.retained_payload_bytes
        && result.compiler_identity == UserCSSCompiler::compiler_identity_for_kind(job.compiler_kind))
        m_last_compilation = CachedCompilation { job, result };
    // Closing the one-shot channel makes the helper terminate; keep the active slot until ProcessMonitor confirms exit.
    m_active->client->shutdown();
    if (delivery_id != 0)
        deliver_now(delivery_id, move(result));
}

void UserCSSCompilerDispatcher::queue_delivery(u64 delivery_id, UserCSSCompiler::Result result)
{
    if (delivery_id == 0)
        return;
    auto delivery = m_deliveries.get(delivery_id);
    if (!delivery.has_value() || delivery->queued_result.has_value())
        return;
    delivery->queued_result = move(result);
    Core::deferred_invoke([this, delivery_id] { deliver_queued(delivery_id); });
}

void UserCSSCompilerDispatcher::deliver_now(u64 delivery_id, UserCSSCompiler::Result result)
{
    auto delivery = m_deliveries.take(delivery_id);
    if (!delivery.has_value())
        return;
    auto completion = move(delivery->completion);
    if (completion)
        completion(move(result));
}

void UserCSSCompilerDispatcher::deliver_queued(u64 delivery_id)
{
    auto delivery = m_deliveries.take(delivery_id);
    if (!delivery.has_value() || !delivery->queued_result.has_value())
        return;
    auto completion = move(delivery->completion);
    auto result = delivery->queued_result.release_value();
    if (completion)
        completion(move(result));
}

void UserCSSCompilerDispatcher::cancel_installation(u64 session_id, StringView installation_id, StringView installation_incarnation)
{
    if (m_is_shutting_down)
        return;
    cancel_matching([&](auto const& key) {
        return key.session_id == session_id && key.installation_id == installation_id && key.installation_incarnation == installation_incarnation;
    }, "cancelled"sv, true);
}

void UserCSSCompilerDispatcher::cancel_session(u64 session_id)
{
    if (m_is_shutting_down)
        return;
    // A session destructor is tearing down callback owners; drop even notifications that were already queued.
    cancel_matching([&](auto const& key) { return key.session_id == session_id; }, "session-closed"sv, false);
    auto stale_notifications = m_deliveries.take_all_matching([&](auto, auto const& delivery) { return delivery.key.session_id == session_id; });
    (void)stale_notifications;
}

void UserCSSCompilerDispatcher::shutdown()
{
    if (m_is_shutting_down)
        return;
    m_is_shutting_down = true;

    // App teardown will destroy the owners of these completions. Do not queue callbacks that could run after teardown.
    m_pending.clear();
    m_last_compilation.clear();
    m_pending_payload_bytes = 0;
    m_next_scheduled = false;
    m_deliveries.clear();

    if (!m_active.has_value())
        return;
    auto child_id = m_active->child_id;
    m_active->callback_settled = true;
    m_active->job.delivery_id = 0;
    m_active->client->shutdown();
    (void)Application::process_manager().terminate_child(child_id, Core::Process::TerminationMode::Forceful);
    m_active.clear();
}

void UserCSSCompilerDispatcher::cancel_matching(Function<bool(Key const&)> const& matches, StringView reason, bool notify_callbacks)
{
    if (m_last_compilation.has_value() && matches(m_last_compilation->input.key))
        m_last_compilation.clear();

    Vector<Job> retained_jobs;
    retained_jobs.ensure_capacity(m_pending.size());

    Checked<size_t> retained_bytes { 0 };
    for (auto& job : m_pending) {
        if (matches(job.key)) {
            VERIFY(m_pending_payload_bytes >= job.retained_payload_bytes);
            m_pending_payload_bytes -= job.retained_payload_bytes;
            if (notify_callbacks)
                queue_delivery(job.delivery_id, failure(reason));
            else
                m_deliveries.remove(job.delivery_id);
        } else {
            retained_bytes += job.retained_payload_bytes;
            retained_jobs.append(move(job));
        }
    }
    m_pending = move(retained_jobs);
    VERIFY(!retained_bytes.has_overflow());
    VERIFY(retained_bytes.value() == m_pending_payload_bytes);

    Optional<u64> child_to_terminate;
    if (m_active.has_value() && !m_active->callback_settled && matches(m_active->job.key)) {
        m_active->callback_settled = true;
        child_to_terminate = m_active->child_id;
        auto delivery_id = exchange(m_active->job.delivery_id, 0);
        if (notify_callbacks)
            queue_delivery(delivery_id, failure(reason));
        else
            m_deliveries.remove(delivery_id);
    }

    if (child_to_terminate.has_value()) {
        if (m_active.has_value() && m_active->child_id == *child_to_terminate)
            m_active->client->shutdown();
        (void)Application::process_manager().terminate_child(*child_to_terminate, Core::Process::TerminationMode::Forceful);
    }
    schedule_next();
}

void UserCSSCompilerDispatcher::process_did_exit(u64 child_id)
{
    if (m_is_shutting_down)
        return;
    if (!m_active.has_value() || m_active->child_id != child_id)
        return;

    auto should_deliver_failure = !m_active->callback_settled;
    auto delivery_id = exchange(m_active->job.delivery_id, 0);
    m_active.clear();

    if (should_deliver_failure && delivery_id != 0)
        queue_delivery(delivery_id, failure("helper-exited"sv));
    schedule_next();
}

}
