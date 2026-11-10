/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <LibWeb/DOM/Document.h>
#include <LibWeb/HTML/CheckUnloadingCanceledState.h>
#include <LibWeb/HTML/EventLoop/EventLoop.h>
#include <LibWeb/HTML/LocalNavigable.h>
#include <LibWeb/HTML/LocalTraversableNavigable.h>
#include <LibWeb/HTML/Navigation.h>
#include <LibWeb/HTML/SessionHistoryEntry.h>
#include <LibWeb/HTML/Window.h>
#include <LibWeb/Page/Page.h>
#include <LibWeb/Platform/Timer.h>
#include <AK/Debug.h>

namespace Web::HTML {

GC_DEFINE_ALLOCATOR(CheckUnloadingCanceledState);

CheckUnloadingCanceledState::CheckUnloadingCanceledState(
    GC::Ptr<LocalTraversableNavigable> owner,
    GC::Ptr<LocalTraversableNavigable> traversable,
    Optional<UserNavigationInvolvement> user_involvement,
    UnloadPromptShown unload_prompt_shown,
    GC::Ref<GC::Function<void(Result, UnloadPromptShown)>> callback,
    Optional<CrossProcessId> handoff_operation_id)
    : m_unload_prompt_shown(unload_prompt_shown)
    , m_owner(owner)
    , m_traversable(traversable)
    , m_user_involvement(user_involvement)
    , m_callback(callback)
    , m_timeout(Platform::Timer::create_single_shot(heap(), AK::Duration::from_milliseconds(TIMEOUT_MS), GC::create_function(heap(), [this] {
        if (!m_completed) {
            if (m_handoff_operation_id.has_value()) {
                cancel_handoff_beforeunload_check(*m_handoff_operation_id, true);
                return;
            }
            if (has_pending_before_unload_dialog()) {
                m_timeout->restart();
                return;
            }
            dbgln("FIXME: check_if_unloading_is_canceled timed out");
            finish(Result::Continue);
        }
    })))
    , m_handoff_operation_id(handoff_operation_id)
{
    m_timeout->start();
}

void CheckUnloadingCanceledState::visit_edges(Visitor& visitor)
{
    Base::visit_edges(visitor);
    visitor.visit(m_phase2_documents);
    visitor.visit(m_documents_already_fired);
    visitor.visit(m_traversable);
    visitor.visit(m_owner);
    visitor.visit(m_participant_page);
    visitor.visit(m_callback);
    visitor.visit(m_close_preflight_callback);
    visitor.visit(m_current_beforeunload_document);
    visitor.visit(m_timeout);
}

void CheckUnloadingCanceledState::adopt_for_close(GC::Ref<GC::Function<void(bool)>> callback)
{
    VERIFY(!m_close_preflight_callback);
    m_close_preflight_callback = callback;
    m_adopted_for_close = true;
    ++m_phase2_generation;
}

void CheckUnloadingCanceledState::start(Vector<GC::Root<LocalNavigable>> const& navigables_that_need_before_unload, RefPtr<SessionHistoryEntry> target_entry)
{
    // A traversal check needs all navigation-specific inputs. In particular, a
    // stale or unresolved history descriptor must fail closed instead of reaching
    // the navigation path below with an empty target or involvement value.
    if (m_traversable && (!target_entry || !m_user_involvement.has_value())) {
        finish(Result::CanceledByBeforeUnload);
        return;
    }

    // Each queued group is dispatched to one WebContent page. Retain that exact
    // participant page so remote-root pages can own and cancel the same operation.
    for (auto& navigable : navigables_that_need_before_unload)
        m_phase2_documents.append(*navigable->active_document());
    if (!m_phase2_documents.is_empty()) {
        m_participant_page = &m_phase2_documents.first()->page();
        if (m_handoff_operation_id.has_value()
            && m_phase2_documents.find_if([&](auto const& document) { return &document->page() != m_participant_page.ptr(); }) != m_phase2_documents.end()) {
            finish(Result::CanceledByBeforeUnload);
            return;
        }
    }

    if (m_handoff_operation_id.has_value()) {
        // A handoff prompt must not overlap a normal navigation/close beforeunload check.
        // Ordinary close owns its established prompt lifecycle; a handoff check refuses
        // admission while that lifecycle is active.
        if (!m_participant_page || !m_participant_page->try_set_active_handoff_beforeunload_check(this)) {
            finish(Result::CanceledByBeforeUnload);
            return;
        }
        if (m_owner && m_owner->active_beforeunload_check(Badge<CheckUnloadingCanceledState> {})) {
            finish(Result::CanceledByBeforeUnload);
            return;
        }
        if (m_owner && !m_owner->try_set_active_handoff_beforeunload_check(Badge<CheckUnloadingCanceledState> {}, this)) {
            finish(Result::CanceledByBeforeUnload);
            return;
        }
    } else if ((m_participant_page && m_participant_page->active_handoff_beforeunload_check())
        || (m_owner && m_owner->has_active_handoff_beforeunload_check())) {
        // If an ordinary navigation arrives while the opt-in handoff prompt is open,
        // cancel the tagged operation and reject this overlapping check. Starting it
        // immediately could fire beforeunload twice while the first event is unwinding.
        // This check is running inside the renderer while the tagged prompt is
        // displayed by the UI process. Ask that exact UI dialog to dismiss; closing
        // only the renderer Page wait would leave the overlay and Tab reservation
        // alive after this nested prompt unwinds.
        if (m_participant_page) {
            auto active_check = m_participant_page->active_handoff_beforeunload_check();
            if (active_check && active_check->handoff_operation_id().has_value())
                m_participant_page->cancel_active_handoff_beforeunload_check(*active_check->handoff_operation_id(), true);
        } else if (m_owner) {
            m_owner->cancel_active_handoff_beforeunload_check();
        }
        finish(Result::CanceledByBeforeUnload);
        return;
    }

    // 2. Let unloadPromptShown be false.

    // 3. Let finalStatus be "continue".

    // 4. If traversable was given, then:
    if (m_traversable) {
        // 1. Assert: targetStep and userInvolvementForNavigateEvent were given.
        VERIFY(target_entry);
        VERIFY(m_user_involvement.has_value());

        // 2. Let targetEntry be the result of getting the target history entry given traversable and targetStep.
        m_target_entry = move(target_entry);

        // 3. If targetEntry is not traversable's current session history entry, and targetEntry's document state's origin is the same as
        //    traversable's current session history entry's document state's origin:
        if (m_target_entry != m_traversable->current_session_history_entry() && m_target_entry->document_state()->origin() == m_traversable->current_session_history_entry()->document_state()->origin()) {

            // 1. Let eventsFired be false.

            // 2. Let needsBeforeunload be true if navigablesThatNeedBeforeUnload contains traversable; otherwise false.
            m_needs_beforeunload = navigables_that_need_before_unload.find_if([this](auto const& navigable) {
                return navigable.ptr() == m_traversable.ptr();
            }) != navigables_that_need_before_unload.end();

            // 3. If needsBeforeunload is true, then remove traversable's active document from documentsToFireBeforeunload.
            if (m_needs_beforeunload) {
                m_phase2_documents.remove_first_matching([this](auto& document) {
                    return document.ptr() == m_traversable->active_document().ptr();
                });
            }

            start_phase1();
            return;
        }
    }

    start_phase2();
}

void CheckUnloadingCanceledState::cancel_handoff_beforeunload_check(CrossProcessId operation_id, bool request_ui_cancel)
{
    if (m_completed || m_handoff_operation_id != operation_id)
        return;

    m_handoff_cancel_requested = true;
    ++m_phase2_generation;
    if (m_current_beforeunload_document) {
        if (request_ui_cancel && m_is_firing_beforeunload)
            m_current_beforeunload_document->page().request_cancel_handoff_beforeunload(operation_id);
        else
            m_current_beforeunload_document->page().handoff_before_unload_closed(operation_id, false);
    }
    if (!m_is_firing_beforeunload)
        finish(Result::CanceledByBeforeUnload);
}

bool CheckUnloadingCanceledState::document_was_already_fired(DOM::Document const& document) const
{
    return m_documents_already_fired.find_if([&](auto const& fired_document) {
        return fired_document.ptr() == &document;
    }) != m_documents_already_fired.end();
}

void CheckUnloadingCanceledState::fire_beforeunload(DOM::Document& document, bool unload_prompt_shown, bool& prompt_shown, bool& prompt_canceled)
{
    if (!document_was_already_fired(document))
        m_documents_already_fired.append(document);

    if (m_owner)
        m_owner->set_active_beforeunload_check(Badge<CheckUnloadingCanceledState> {}, this);
    m_current_beforeunload_document = &document;
    m_is_firing_beforeunload = true;
    auto [did_show_prompt, did_cancel] = document.steps_to_fire_beforeunload(unload_prompt_shown, m_handoff_operation_id);
    m_is_firing_beforeunload = false;
    m_current_beforeunload_document = nullptr;
    prompt_shown = did_show_prompt;
    prompt_canceled = did_cancel || m_handoff_cancel_requested;
    if (m_owner && m_owner->active_beforeunload_check(Badge<CheckUnloadingCanceledState> {}).ptr() == this)
        m_owner->set_active_beforeunload_check(Badge<CheckUnloadingCanceledState> {}, nullptr);
}

void CheckUnloadingCanceledState::continue_as_close_after_adoption(bool prompt_shown, bool prompt_canceled)
{
    if (prompt_shown)
        m_unload_prompt_shown = UnloadPromptShown::Yes;
    if (prompt_canceled) {
        finish(Result::CanceledByBeforeUnload);
        return;
    }

    m_running_adopted_close = true;
    m_phase2_documents.clear();
    m_remaining_phase2_tasks = 0;
    if (m_owner) {
        if (auto active_document = m_owner->active_document()) {
            for (auto& navigable : active_document->inclusive_descendant_navigables()) {
                auto* local_navigable = as_if<LocalNavigable>(navigable.ptr());
                auto document = local_navigable ? local_navigable->active_document() : GC::Ptr<DOM::Document> {};
                if (document && !document_was_already_fired(*document))
                    m_phase2_documents.append(*document);
            }
        }
    }
    start_phase2();
}

bool CheckUnloadingCanceledState::has_pending_before_unload_dialog() const
{
    if (m_traversable) {
        if (auto active_document = m_traversable->active_document(); active_document && active_document->page().pending_dialog() == Page::PendingDialog::BeforeUnload)
            return true;
    }

    return m_phase2_documents.find_if([](auto const& document) {
        return document->page().pending_dialog() == Page::PendingDialog::BeforeUnload;
    }) != m_phase2_documents.end();
}

void CheckUnloadingCanceledState::start_phase1()
{
    // 4. Queue a global task on the navigation and traversal task source given traversable's active window to perform the following steps:
    VERIFY(m_traversable->active_window());
    queue_global_task(Task::Source::NavigationAndTraversal, relevant_global_object(*m_traversable->active_window()), GC::create_function(GC::Heap::the(), [this] {
        if (m_completed)
            return;
        // 1. if needsBeforeunload is true, then:
        if (m_needs_beforeunload) {
            // 1. Let (unloadPromptShownForThisDocument, unloadPromptCanceledByThisDocument) be the result of running the steps to fire beforeunload given traversable's active document and false.
            bool unload_prompt_shown_for_this_document;
            bool unload_prompt_canceled_by_this_document;
            fire_beforeunload(*m_traversable->active_document(), false, unload_prompt_shown_for_this_document, unload_prompt_canceled_by_this_document);
            if (m_adopted_for_close && !m_running_adopted_close) {
                continue_as_close_after_adoption(unload_prompt_shown_for_this_document, unload_prompt_canceled_by_this_document);
                return;
            }

            // 2. If unloadPromptShownForThisDocument is true, then set unloadPromptShown to true.
            if (unload_prompt_shown_for_this_document)
                m_unload_prompt_shown = UnloadPromptShown::Yes;

            // 3. If unloadPromptCanceledByThisDocument is true, then set finalStatus to "canceled-by-beforeunload".
            if (unload_prompt_canceled_by_this_document)
                m_final_status = Result::CanceledByBeforeUnload;
        }

        // 2. If finalStatus is "canceled-by-beforeunload", then abort these steps.
        if (m_final_status == Result::CanceledByBeforeUnload) {
            finish(m_final_status);
            return;
        }

        // 3. Let navigation be traversable's active window's navigation API.
        VERIFY(m_traversable->active_window());
        auto navigation = m_traversable->active_window()->navigation();

        // 4. Let navigateEventResult be the result of firing a traverse navigate event at navigation given targetEntry and userInvolvementForNavigateEvent.
        VERIFY(m_target_entry);
        auto navigate_event_result = navigation->fire_a_traverse_navigate_event(*m_target_entry, *m_user_involvement);

        // 5. If navigateEventResult is false, then set finalStatus to "canceled-by-navigate".
        if (!navigate_event_result)
            m_final_status = Result::CanceledByNavigate;

        // 6. Set eventsFired to true.

        phase1_completed();
    }));
}

void CheckUnloadingCanceledState::phase1_completed()
{
    // 5. Wait for eventsFired to be true.

    // 6. If finalStatus is not "continue", then return finalStatus.
    if (m_final_status != Result::Continue) {
        finish(m_final_status);
        return;
    }
    start_phase2();
}

void CheckUnloadingCanceledState::start_phase2()
{
    if (m_phase2_documents.is_empty()) {
        finish(m_final_status);
        return;
    }

    // 5. Let totalTasks be the size of documentsToFireBeforeunload.

    // 6. Let completedTasks be 0.
    m_remaining_phase2_tasks = m_phase2_documents.size();

    // 7. For each document of documentsToFireBeforeunload, queue a global task on the navigation and traversal task source given document's relevant global object to run the steps:
    auto generation = m_phase2_generation;
    for (auto& document : m_phase2_documents) {
        // AD-HOC: Queue with a null document instead of using queue_global_task. Tasks associated with a document
        //         are only runnable when fully active. In the async state machine, documents can become non
        //         fully-active between queue and execution time, causing the task to be permanently stuck.
        //         A null-document task is always runnable; we check validity inside.
        queue_a_task(Task::Source::NavigationAndTraversal, nullptr, nullptr, GC::create_function(heap(), [this, document, generation] {
            if (m_completed || generation != m_phase2_generation)
                return;
            if (document->has_been_destroyed() || !document->is_fully_active()) {
                did_complete_phase2_task();
                return;
            }

            // 1. Let (unloadPromptShownForThisDocument, unloadPromptCanceledByThisDocument) be the result of running the steps to fire beforeunload given document and unloadPromptShown.
            bool unload_prompt_shown_for_this_document;
            bool unload_prompt_canceled_by_this_document;
            fire_beforeunload(*document, m_unload_prompt_shown == UnloadPromptShown::Yes, unload_prompt_shown_for_this_document, unload_prompt_canceled_by_this_document);
            if (unload_prompt_shown_for_this_document)
                m_unload_prompt_shown = UnloadPromptShown::Yes;
            if (m_adopted_for_close && !m_running_adopted_close) {
                continue_as_close_after_adoption(unload_prompt_shown_for_this_document, unload_prompt_canceled_by_this_document);
                return;
            }
            if (generation != m_phase2_generation) {
                // An ordinary close/navigation may cancel a handoff check while this
                // synchronous beforeunload prompt is running. The cancellation closes
                // the prompt and invalidates this queued phase-2 generation; consume
                // that cancellation now so finish() releases the active-check slot.
                if (m_handoff_cancel_requested)
                    finish(Result::CanceledByBeforeUnload);
                return;
            }

            // 3. If unloadPromptCanceledByThisDocument is true, then set finalStatus to "canceled-by-beforeunload".
            if (unload_prompt_canceled_by_this_document)
                m_final_status = Result::CanceledByBeforeUnload;

            // 4. Increment completedTasks.
            did_complete_phase2_task();
        }));
    }
}

void CheckUnloadingCanceledState::did_complete_phase2_task()
{
    VERIFY(m_remaining_phase2_tasks > 0);
    if (--m_remaining_phase2_tasks > 0)
        return;

    // 8. Wait for completedTasks to be totalTasks.

    // 9. Return finalStatus.
    finish(m_final_status);
}

void CheckUnloadingCanceledState::finish(Result final_result)
{
    if (m_completed)
        return;
    m_completed = true;
    m_timeout->stop();
    if (m_handoff_operation_id.has_value() && m_owner)
        m_owner->clear_active_handoff_beforeunload_check(Badge<CheckUnloadingCanceledState> {}, *this);
    if (m_handoff_operation_id.has_value() && m_participant_page)
        m_participant_page->clear_active_handoff_beforeunload_check(*this);
    m_current_beforeunload_document = nullptr;
    if (m_adopted_for_close) {
        m_callback->function()(final_result == Result::CanceledByBeforeUnload ? Result::CanceledByBeforeUnload : Result::CanceledByNavigate, m_unload_prompt_shown);
        VERIFY(m_close_preflight_callback);
        m_close_preflight_callback->function()(final_result == Result::Continue);
        return;
    }
    m_callback->function()(final_result, m_unload_prompt_shown);
}

}
