/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/Hex.h>
#include <AK/MemoryStream.h>
#include <AK/Queue.h>
#include <Hub/Application.h>
#include <Hub/ConnectionFromUI.h>
#include <Hub/HibernationJournal.h>
#include <Hub/HubCalls.h>
#include <Hub/HubRustFFI.h>
#include <Hub/Proxies.h>
#include <LibCore/EventLoop.h>
#include <LibFileSystem/FileSystem.h>
#include <AK/JsonArray.h>
#include <AK/JsonObject.h>
#include <Hub/DownloadCenter.h>
#include <LibCore/StandardPaths.h>
#include <LibIPC/Decoder.h>
#include <LibURL/URL.h>
#include <LibWebView/Extension.h>
#include <LibWebView/ExtensionRegistry.h>
#include <LibWebCommon/Loader/DownloadFilename.h>
#include <LibWebView/Identity/Service.h>
#include <LibWebView/Customization/Manager.h>
#include <LibWebView/Customization/Runtime.h>
#include <LibWebView/ExtensionSidebar.h>
#include <LibWebView/ExtensionTabs.h>
#include <LibWebView/UpdateCheck.h>
#include <LibWebView/ViewImplementation.h>
#include <LibWebView/WebContentClient.h>
#include <LibWebView/WebContentPage.h>

namespace Hub {

Application::Application()
    : m_browser(FFI::hub_create_browser())
{
}

Application::~Application()
{
    close_all_extension_sidebars();
    close_all_extension_popups();
    if (m_hibernation_coordinator)
        m_hibernation_coordinator->shutdown();
    // Keep the Hub override and exact expected-exit registry alive while ProcessManager tears down its children.
    if (m_hibernation_coordinator)
        WebView::Application::process_manager().remove_all_processes();
    // Session destruction callbacks target this registry. Clear them before the derived registry is destroyed; the
    // base WebView::Application releases its browsing sessions after this destructor body.
    for (auto& [_, state] : m_hibernation_journals) {
        if (auto session = state.session.strong_ref())
            session->on_destroy = {};
    }
    FFI::hub_destroy_browser(m_browser);
}

ErrorOr<void> Application::initialize(Main::Arguments const& arguments)
{
    TRY(WebView::Application::initialize(arguments));
    if (should_exit_after_profile_coordination())
        return {};

    m_hibernation_coordinator = HibernationCoordinator::create(*this);

    auto& process_manager = WebView::Application::process_manager();
    auto prior_state_observer = move(process_manager.on_process_state_observed);
    process_manager.on_process_state_observed = [this, prior = move(prior_state_observer)](WebView::ProcessManager::ProcessStateObservation const& observation) mutable {
        if (prior)
            prior(observation);
        if (m_hibernation_coordinator)
            m_hibernation_coordinator->process_state_observed(observation);
    };
    auto prior_lost_observer = move(process_manager.on_process_observation_lost);
    process_manager.on_process_observation_lost = [this, prior = move(prior_lost_observer)](WebView::ChildIdentity child, int error_code) mutable {
        if (prior)
            prior(child, error_code);
        if (m_hibernation_coordinator)
            m_hibernation_coordinator->process_observation_lost(child, error_code);
    };
    return {};
}

void Application::process_did_exit(WebView::Process&& process, Optional<int> exit_status)
{
    WebView::ChildIdentity child { process.child_id(), process.pid() };
    if (m_hibernation_coordinator)
        m_hibernation_coordinator->process_exited(child, exit_status);
    WebView::Application::process_did_exit(move(process), exit_status);
}

bool Application::is_expected_hibernation_process_release(WebView::ChildIdentity child) const
{
    auto expected = m_expected_hibernation_source_exits.get(child.child_id);
    return expected.has_value() && expected->birth.child_id == child.child_id && expected->birth.pid == child.pid;
}

bool Application::is_expected_hibernation_process_exit(WebView::ChildIdentity child)
{
    if (!is_expected_hibernation_process_release(child))
        return false;
    m_expected_hibernation_source_exits.remove(child.child_id);
    return true;
}

View* Application::find_view(u64 view_id)
{
    return FFI::hub_owned_view(m_browser, view_id);
}

View const* Application::find_view(u64 view_id) const
{
    return FFI::hub_owned_view(m_browser, view_id);
}

HibernationCoordinator& Application::hibernation_coordinator()
{
    VERIFY(m_hibernation_coordinator);
    return *m_hibernation_coordinator;
}

ErrorOr<u64> Application::begin_hibernation(u64 view_id, Function<void(HibernationCoordinator::Result)> on_complete)
{
    if (!m_hibernation_coordinator)
        return Error::from_string_literal("Hub hibernation is not initialized");
    return m_hibernation_coordinator->begin(view_id, move(on_complete));
}

void Application::fast_forward_view(u64 view_id)
{
    auto* view = find_view(view_id);
    if (!view || !view->has_traversable())
        return;
    auto page = view->traversable().display_page();
    if (!page || !page->is_open() || !page->client().is_open())
        return;

    auto const state = view->current_state();
    if (state.tab_restore_disposition == WebView::TabRestoreDisposition::FailedClosed
        || state.candidate_wake_retry_ready
        || state.hibernation_status != HibernationStatus::Idle
        || (m_hibernation_coordinator && m_hibernation_coordinator->has_active_operation_for_view(view_id)))
        return;

    // Follow the page's own rel=next link, or go forward when there is none.
    // The fixed script runs only in this exact view's page and accepts only its own HTTP(S) link.
    view->run_javascript(R"~~~(
(() => {
    const next = document.querySelector("link[rel~=next][href], a[rel~=next][href]");
    if (next && /^https?:/.test(next.href)) {
        location.href = next.href;
        return;
    }
    history.forward();
})();
)~~~"_string);
}

void Application::start_element_picker(u64 view_id, u8 picker_mode)
{
    auto* view = find_view(view_id);
    if (!view || !view->has_traversable())
        return;
    auto page = view->traversable().display_page();
    if (!page || !page->is_open() || !page->client().is_open())
        return;

    auto const state = view->current_state();
    if (state.tab_restore_disposition == WebView::TabRestoreDisposition::FailedClosed
        || state.candidate_wake_retry_ready
        || state.hibernation_status != HibernationStatus::Idle
        || (m_hibernation_coordinator && m_hibernation_coordinator->has_active_operation_for_view(view_id)))
        return;

    view->start_content_blocker_element_picker(picker_mode);
}

MenuCommandList Application::menu_commands(u64 view_id)
{
    MenuCommandList result;
    auto* view = find_view(view_id);
    if (!view)
        return result;
    auto* manager = view->session().customization_manager_if_initialized();
    if (!manager)
        return result;

    size_t omitted_count = 0;
    auto commands = manager->runtime(view->session()).menu_commands_for_page(view->page(), &omitted_count);
    result.rows.ensure_capacity(commands.size());
    for (auto& command : commands) {
        result.rows.append({
            .token = move(command.token),
            .command_id = move(command.command_id),
            .script_name = move(command.script_name),
            .name = move(command.name),
        });
    }
    result.omitted_count = static_cast<u64>(omitted_count);
    return result;
}

MenuCommandInvokeResult Application::invoke_menu_command(u64 view_id, String token, String command_id)
{
    auto failure = [](StringView message) {
        return MenuCommandInvokeResult { false, MUST(String::from_utf8(message)) };
    };
    if (token.is_empty() || token.bytes().size() > 256 || command_id.is_empty() || command_id.bytes().size() > 4096)
        return failure("The menu command identifier is invalid"sv);

    auto* view = find_view(view_id);
    if (!view)
        return failure("The command's originating page is no longer available"sv);
    auto* manager = view->session().customization_manager_if_initialized();
    if (!manager)
        return failure("No userscript menu commands are available for this page"sv);

    auto& runtime = manager->runtime(view->session());
    auto commands = runtime.menu_commands_for_page(view->page());
    auto still_present = commands.find_if([&](auto const& command) {
        return command.token == token && command.command_id == command_id;
    });
    if (still_present == commands.end())
        return failure("The menu command is no longer registered for this page"sv);
    auto invoked = runtime.invoke_menu_command(token, command_id);
    if (invoked.is_error())
        return failure(invoked.error().string_literal());
    return { true, {} };
}

bool Application::identity_menu_is_available(View const& view) const
{
    auto const& state = view.current_state();
    if (!view.logical_tab_identity().has_value() || !view.logical_tab_identity()->is_valid())
        return false;
    if (state.tab_restore_disposition == WebView::TabRestoreDisposition::FailedClosed
        || state.candidate_wake_retry_ready
        || state.hibernation_status != HibernationStatus::Idle
        || (m_hibernation_coordinator && m_hibernation_coordinator->has_active_operation_for_view(view.view_id())))
        return false;
    auto* identity_service = view.session().identity_service_if_initialized();
    return identity_service && identity_service->view_belongs_to_session(view.view_id(), view.session());
}

IdentityMenuState Application::identity_menu_state(u64 view_id) const
{
    IdentityMenuState result;
    auto fail = [&](StringView message) {
        result.error_message = MUST(String::from_utf8(message));
        return result;
    };

    auto* view = find_view(view_id);
    if (!view)
        return fail("The tab is no longer available"sv);
    if (!identity_menu_is_available(*view))
        return fail("Identity settings are unavailable while this tab is restoring or changing state"sv);

    auto* service = view->session().identity_service_if_initialized();
    VERIFY(service);
    result.revision = service->revision();
    auto const& configuration = service->configuration();
    result.profiles.ensure_capacity(configuration.profiles.size());
    for (auto const& profile : configuration.profiles) {
        result.profiles.append({
            .id = profile.id,
            .label = profile.label,
            .group = profile.group,
        });
    }

    auto override = service->tab_override(view_id);
    if (!override.has_value()) {
        result.follows_settings = true;
        return result;
    }

    result.follows_settings = false;
    if (override->action == WebView::IdentityPolicyAction::Native) {
        result.native_override = true;
        return result;
    }
    if (override->action != WebView::IdentityPolicyAction::Profile || !override->profile_id.has_value())
        return fail("The tab's identity selection is invalid"sv);
    auto profile_exists = configuration.profiles.first_matching([&](auto const& profile) { return profile.id == *override->profile_id; }).has_value();
    if (!profile_exists)
        return fail("The selected identity profile is no longer available"sv);
    result.selected_profile_id = override->profile_id;
    return result;
}

IdentityMenuApplyResult Application::apply_tab_identity(u64 view_id, u64 expected_revision, bool follow_settings, Optional<String> profile_id)
{
    auto failure = [](StringView message) {
        return IdentityMenuApplyResult { false, MUST(String::from_utf8(message)) };
    };
    auto* view = find_view(view_id);
    if (!view)
        return failure("The tab is no longer available"sv);
    if (!identity_menu_is_available(*view))
        return failure("Identity settings are unavailable while this tab is restoring or changing state"sv);

    auto* service = view->session().identity_service_if_initialized();
    VERIFY(service);
    auto* original_service = service;
    auto original_identity = *view->logical_tab_identity();
    if (service->revision() != expected_revision)
        return failure("Identity settings changed; reopen the menu and try again"sv);

    Optional<WebView::IdentityOverride> override;
    if (!follow_settings) {
        WebView::IdentityOverride selected;
        if (!profile_id.has_value()) {
            selected.action = WebView::IdentityPolicyAction::Native;
        } else {
            auto const& profiles = service->configuration().profiles;
            if (!profiles.first_matching([&](auto const& profile) { return profile.id == *profile_id; }).has_value())
                return failure("The selected identity profile is no longer available"sv);
            selected.action = WebView::IdentityPolicyAction::Profile;
            selected.profile_id = move(profile_id);
        }
        override = move(selected);
    } else if (profile_id.has_value()) {
        return failure("Follow settings cannot include a profile selection"sv);
    }

    auto applied = service->set_tab_override(view_id, move(override));
    if (applied.is_error())
        return failure(applied.error().string_literal());

    // The identity service can notify listeners while applying the override. Reacquire the exact view and its
    // session association before reloading so a stale menu action cannot affect a replacement view.
    auto* current_view = find_view(view_id);
    if (!current_view || !current_view->logical_tab_identity().has_value()
        || *current_view->logical_tab_identity() != original_identity
        || current_view->session().identity_service_if_initialized() != original_service
        || !identity_menu_is_available(*current_view))
        return { true, MUST(String::from_utf8("The selection was saved, but the tab changed before it could reload"sv)) };
    current_view->reload(WebView::BypassCache::No);
    return { true, {} };
}

void Application::create_platform_arguments(Core::ArgsParser& args_parser)
{
    m_ui_arguments.add_options(args_parser);
}

Hub::UIInfo const* Application::ui_info() const
{
    if (!m_ui_info.has_value() && !m_ui_arguments.encoded_info.is_empty()) {
        auto bytes = decode_hex(m_ui_arguments.encoded_info);
        if (bytes.is_error())
            return nullptr;
        FixedMemoryStream stream { bytes.value().bytes() };
        Queue<IPC::Attachment> attachments;
        IPC::Decoder decoder { stream, attachments };
        auto info = decoder.decode<Hub::UIInfo>();
        if (info.is_error())
            return nullptr;
        m_ui_info = info.release_value();
    }
    return m_ui_info.has_value() ? &*m_ui_info : nullptr;
}

bool Application::ui_has_location_source() const
{
    auto const* info = ui_info();
    return info && info->has_location_source;
}

bool Application::ui_has_translator() const
{
    auto const* info = ui_info();
    return info && info->has_translator;
}

void Application::set_ui_info(Hub::UIInfo info)
{
    auto scrollbar_track_press_jumps_changed = !m_ui_info.has_value() || m_ui_info->scrollbar_track_press_jumps != info.scrollbar_track_press_jumps;
    auto scrollbars_always_shown_changed = !m_ui_info.has_value() || m_ui_info->scrollbars_always_shown != info.scrollbars_always_shown;
    auto prefers_reduced_motion_changed = !m_ui_info.has_value() || m_ui_info->prefers_reduced_motion != info.prefers_reduced_motion;
    auto prefers_more_contrast_changed = !m_ui_info.has_value() || m_ui_info->prefers_more_contrast != info.prefers_more_contrast;
    auto system_font_family_changed = !m_ui_info.has_value() || m_ui_info->system_font_family != info.system_font_family;
    m_ui_info = move(info);
    if (scrollbar_track_press_jumps_changed)
        platform_scrollbar_track_press_behavior_changed();
    if (scrollbars_always_shown_changed)
        platform_scrollbar_visibility_changed();
    if (prefers_reduced_motion_changed)
        platform_motion_preference_changed();
    if (prefers_more_contrast_changed)
        platform_contrast_preference_changed();
    // NB: A WebContent process is told the family when it starts, so only the running ones are told of a change here.
    //     The UI can learn the family after startup, from the desktop's settings portal.
    if (auto family = system_font_family(); system_font_family_changed && family.has_value()) {
        WebView::WebContentClient::for_each_client([&](WebView::WebContentClient& client) {
            client.async_set_system_font_family(*family);
            return IterationDecision::Continue;
        });
    }
}

View& Application::create_view(View::InitialState initial_state, WebView::CanonicalTraversable& traversable)
{
    // Only opening a page can fail, and a view of an existing traversable opens none.
    auto* view = create_view(move(initial_state), &traversable);
    VERIFY(view);
    return *view;
}

View* Application::create_view_for_new_tab(View::InitialState initial_state)
{
    return create_view(move(initial_state), nullptr);
}

View* Application::create_view(View::InitialState initial_state, WebView::CanonicalTraversable* traversable)
{
    if (initial_state.logical_tab_identity.has_value() != initial_state.logical_window_id.has_value()
        || (initial_state.requires_logical_tab_identity_binding && initial_state.logical_tab_identity.has_value())
        || (initial_state.logical_window_id.has_value() && *initial_state.logical_window_id <= 0)
        || (initial_state.logical_tab_identity.has_value() && !initial_state.logical_tab_identity->is_valid())) {
        initial_state.logical_tab_identity.clear();
        initial_state.logical_window_id.clear();
        initial_state.tab_restore_disposition = WebView::TabRestoreDisposition::FailedClosed;
        initial_state.restore_failure_message = "This tab could not be attached to its native session identity."_string;
    } else if (initial_state.logical_tab_identity.has_value()) {
        auto session = WebView::Application::session_for_new_view(initial_state.is_private);
        if (logical_tab_identity_is_bound(*initial_state.logical_tab_identity, *session)) {
            initial_state.logical_tab_identity.clear();
            initial_state.logical_window_id.clear();
            initial_state.tab_restore_disposition = WebView::TabRestoreDisposition::FailedClosed;
            initial_state.restore_failure_message = "This native tab identity is already attached to another live view."_string;
        } else {
            auto journal = hibernation_journal_for_session(*session);
            if (journal.is_error()) {
                initial_state.tab_restore_disposition = WebView::TabRestoreDisposition::FailedClosed;
                initial_state.restore_failure_message = "This tab's saved recovery state could not be checked safely."_string;
            } else {
                auto candidate = journal.value()->load(*initial_state.logical_tab_identity);
                if (candidate.is_error()) {
                    initial_state.tab_restore_disposition = WebView::TabRestoreDisposition::FailedClosed;
                    initial_state.restore_failure_message = "This tab's saved recovery state is damaged or does not match its native identity."_string;
                } else if (candidate.value().has_value()) {
                    initial_state.tab_restore_disposition = WebView::TabRestoreDisposition::HubCandidateWake;
                }
            }
        }
    }

    auto* view = new View(move(initial_state));
    FFI::NativeView native {
        .object = view,
        .destroy = [](View* view) { delete view; },
        .is_tab = view->is_tab(),
        .is_private = view->is_private() == WebView::IsPrivate::Yes,
    };
    if (!FFI::hub_register_view(m_browser, view->view_id(), native, traversable))
        return nullptr;
    return view;
}

bool FFI::hub_initialize_view(View* view, WebView::CanonicalTraversable* traversable)
{
    if (traversable)
        return Application::the().initialize_registered_view(*view, *traversable);
    return Application::the().initialize_registered_view(*view, {});
}

bool Application::initialize_registered_view(View& view_reference, Optional<WebView::CanonicalTraversable&> traversable)
{
    bool candidate_wake = view_reference.tab_restore_disposition() == WebView::TabRestoreDisposition::HubCandidateWake;
    Optional<u64> wake_nonce;
    bool candidate_wake_failed_before_operation = false;
    auto candidate_wake_identity = candidate_wake ? view_reference.logical_tab_identity() : Optional<WebView::LogicalTabIdentity> {};
    auto candidate_wake_window_id = candidate_wake ? view_reference.logical_window_id() : Optional<WebView::SessionWindowId> {};
    if (candidate_wake) {
        if (!candidate_wake_identity.has_value() || !candidate_wake_identity->is_valid() || !candidate_wake_window_id.has_value()) {
            view_reference.set_tab_restore_disposition(WebView::TabRestoreDisposition::FailedClosed,
                "This tab could not be attached to its native session identity."_string);
        } else {
            auto prepared = hibernation_coordinator().prepare_wake(view_reference.session(), *candidate_wake_identity, *candidate_wake_window_id, view_reference.view_id());
            if (prepared.is_error() || !prepared.value().has_value()) {
                view_reference.set_tab_restore_disposition(WebView::TabRestoreDisposition::FailedClosed,
                    "This tab's saved recovery state could not be restored safely; it was not loaded as an ordinary tab."_string);
                candidate_wake_failed_before_operation = true;
            } else {
                auto wake = prepared.release_value().release_value();
                wake_nonce = wake.operation_nonce;
                view_reference.set_initial_session_storage(move(wake.session_storage));
                view_reference.set_tab_restore_disposition(WebView::TabRestoreDisposition::HubCandidateWake, {});
                view_reference.set_hibernation_status(wake_nonce, HibernationStatus::Waking, {});
            }
        }
    }
    if (auto result = view_reference.initialize(traversable); result.is_error()) {
        warnln("Failed to open a page for a new tab: {}", result.error());
        if (wake_nonce.has_value()) {
            if (auto cleanup = hibernation_coordinator().abort_wake_bootstrap(view_reference.view_id(), *wake_nonce); cleanup.is_error())
                warnln("Unable to release the saved tab wake request: {}", cleanup.error());
        }
        return false;
    }
    if (candidate_wake_failed_before_operation
        && view_reference.logical_tab_identity() == candidate_wake_identity
        && view_reference.logical_window_id() == candidate_wake_window_id) {
        auto const state = view_reference.current_state();
        if (state.tab_restore_disposition == WebView::TabRestoreDisposition::FailedClosed
            && state.hibernation_status == HibernationStatus::Idle
            && !state.hibernation_operation_nonce.has_value()
            && !hibernation_coordinator().has_active_operation_for_view(view_reference.view_id()))
            view_reference.set_candidate_wake_retry_ready(true);
    }
    if (wake_nonce.has_value()) {
        if (auto result = hibernation_coordinator().finish_wake_bootstrap(view_reference.view_id(), *wake_nonce); result.is_error()) {
            auto cleanup = hibernation_coordinator().abort_wake_bootstrap(view_reference.view_id(), *wake_nonce);
            view_reference.set_tab_restore_disposition(WebView::TabRestoreDisposition::FailedClosed,
                "This tab's saved recovery state could not be restored safely; no ordinary navigation was started."_string);
            if (cleanup.is_error()) {
                view_reference.set_hibernation_status(wake_nonce, HibernationStatus::RecoveryRequired,
                    MUST(String::formatted("{}; exact wake cleanup remains pending: {}", result.error(), cleanup.error())));
            } else {
                view_reference.set_hibernation_status({}, HibernationStatus::Idle, {});
            }
        }
    }
    return true;
}

ErrorOr<NonnullRefPtr<HibernationJournal>> Application::hibernation_journal_for_session(WebView::BrowsingSession& session)
{
    auto key = &session;
    if (auto it = m_hibernation_journals.find(key); it != m_hibernation_journals.end()) {
        auto live_session = it->value.session.strong_ref();
        if (live_session && live_session.ptr() == key)
            return it->value.journal;
        m_hibernation_journals.remove(key);
    }

    auto journal = TRY(HibernationJournal::create(WebView::Application::profile().paths().data, session.is_private() == WebView::IsPrivate::Yes));
    m_hibernation_journals.set(key, { session.make_weak_ptr(), journal });
    session.on_destroy = [this](WebView::BrowsingSession& destroyed_session) {
        m_hibernation_journals.remove(&destroyed_session);
    };
    return journal;
}

ErrorOr<void> Application::clear_hibernated_session_storage_accessed_since(WebView::BrowsingSession& session, UnixDateTime since)
{
    auto journal = TRY(hibernation_journal_for_session(session));
    return journal->clear_session_storage_accessed_since(Badge<Hub::Application> {}, since);
}

ErrorOr<void> Application::ensure_devtools_session_storage_mutation_allowed(WebView::ViewImplementation const& view) const
{
    auto* hub_view = find_view(view.view_id());
    if (!hub_view || !hub_view->allows_session_storage_mutation())
        return Error::from_string_literal("Session storage cannot be edited while this tab's recovery state is pending");
    if (m_hibernation_coordinator && m_hibernation_coordinator->has_active_operation_for_view(view.view_id()))
        return Error::from_string_literal("Session storage cannot be edited while this tab's recovery state is pending");
    return {};
}

bool Application::logical_tab_identity_is_bound(WebView::LogicalTabIdentity const& identity, WebView::BrowsingSession const& session, Optional<u64> except_view_id) const
{
    if (!identity.is_valid())
        return false;

    bool bound = false;
    WebView::ViewImplementation::for_each_view([&](auto& view) {
        if (except_view_id != view.view_id() && &view.session() == &session && view.logical_tab_identity() == identity) {
            bound = true;
            return IterationDecision::Break;
        }
        return IterationDecision::Continue;
    });
    return bound;
}

bool Application::bind_view_logical_tab_identity(u64 view_id, WebView::LogicalTabIdentity const& identity, WebView::SessionWindowId window_id)
{
    if (!identity.is_valid() || window_id <= 0)
        return false;
    auto* found = find_view(view_id);
    if (!found)
        return false;
    auto& view = *found;
    if (logical_tab_identity_is_bound(identity, view.session(), view_id))
        return false;

    auto disposition = WebView::TabRestoreDisposition::NativeSessionRestore;
    String failure_message;
    auto journal = hibernation_journal_for_session(view.session());
    if (journal.is_error()) {
        disposition = WebView::TabRestoreDisposition::FailedClosed;
        failure_message = "This tab's saved recovery state could not be checked safely."_string;
    } else {
        auto candidate = journal.value()->load(identity);
        if (candidate.is_error()) {
            disposition = WebView::TabRestoreDisposition::FailedClosed;
            failure_message = "This tab's saved recovery state is damaged or does not match its native identity."_string;
        } else if (candidate.value().has_value()) {
            disposition = WebView::TabRestoreDisposition::FailedClosed;
            failure_message = "This tab has a saved recovery candidate that requires Hub recovery before it can be loaded."_string;
        }
    }
    return view.bind_logical_tab_identity(identity, window_id, disposition, move(failure_message));
}

bool Application::update_view_logical_tab_window(u64 view_id, WebView::LogicalTabIdentity const& identity, WebView::SessionWindowId expected_window_id, WebView::SessionWindowId new_window_id)
{
    if (!identity.is_valid() || expected_window_id <= 0 || new_window_id <= 0)
        return false;
    auto* found = find_view(view_id);
    if (!found)
        return false;
    return found->update_logical_tab_window(identity, expected_window_id, new_window_id);
}

bool Application::forget_logical_tab_identity(WebView::IsPrivate is_private, WebView::LogicalTabIdentity const& identity)
{
    if (!identity.is_valid())
        return false;

    auto session = WebView::Application::existing_session(is_private);
    if (session) {
        auto journal = hibernation_journal_for_session(*session);
        if (journal.is_error() || journal.value()->forget(Badge<Application> {}, identity).is_error())
            return false;
        if (auto* identity_service = session->identity_service_if_initialized()) {
            Vector<WebView::LogicalTabIdentity> identities;
            identities.append(identity);
            identity_service->forget_logical_tabs(identities);
        }
        if (auto* manager = session->customization_manager_if_initialized())
            manager->runtime(*session).forget_logical_tab_identity(identity);
    }
    return true;
}

void Application::notify_webdriver_window_created(String const& handle)
{
    if (auto* ui = ConnectionFromUI::the(); ui && FFI::hub_defer_webdriver_window(&ui->service(), handle.bytes()))
        return;
    WebView::Application::notify_webdriver_window_created(handle);
}

void Application::notify_webdriver_window_closed(String const& handle)
{
    if (auto* ui = ConnectionFromUI::the(); ui && FFI::hub_cancel_deferred_webdriver_window(&ui->service(), handle.bytes()))
        return;
    WebView::Application::notify_webdriver_window_closed(handle);
}

void FFI::hub_notify_webdriver_window_created(ReadonlyBytes handle)
{
    Application::the().WebView::Application::notify_webdriver_window_created(String::from_utf8_without_validation(handle));
}

void FFI::hub_ui_did_start()
{
    WebView::ExtensionTabs::ui_did_start();
    Application::the().extensions_did_change();
}

Vector<String> Application::browser_shortcuts() const
{
    if (auto* info = ui_info())
        return info->browser_shortcuts;
    return {};
}

void Application::send_extension_shortcuts_to_ui()
{
    auto* ui = ConnectionFromUI::the();
    if (!ui || !FFI::hub_ui_ready(&ui->service()))
        return;
    auto shortcuts = extension_registry().shortcuts();
    ui->send<Messages::HubClient::ExtensionShortcutsChanged>(move(shortcuts.normal), move(shortcuts.private_windows));
}

void Application::extensions_did_change()
{
    send_extension_actions_to_ui();
    send_extension_shortcuts_to_ui();
}

void Application::show_extension_install_prompt(WebView::ExtensionInstallPrompt const& prompt)
{
    auto* ui = ConnectionFromUI::the();
    if (!ui) {
        WebView::Application::show_extension_install_prompt(prompt);
        return;
    }
    auto groups_of = [](Vector<WebView::ExtensionPermissionGroup> const& groups) {
        Vector<Hub::ExtensionPermissionGroup> result;
        for (auto const& group : groups)
            result.append({ .heading = group.heading, .lines = group.lines });
        return result;
    };
    FFI::async_extension_install_prompt(ui->service(), Hub::ExtensionInstallPrompt {
                                                           .is_update = prompt.is_update,
                                                           .title = prompt.title,
                                                           .version_line = prompt.version_line,
                                                           .intro = prompt.intro,
                                                           .groups = groups_of(prompt.groups),
                                                           .kept_intro = prompt.kept_intro,
                                                           .kept_groups = groups_of(prompt.kept_groups),
                                                           .notice = prompt.notice,
                                                           .is_signed = prompt.is_signed,
                                                           .is_reapproval = prompt.is_reapproval,
                                                           .replaces_folder_copy = prompt.replaces_folder_copy,
                                                       },
        [this, request_id = prompt.request_id](auto reply) {
            answer_extension_install(request_id, reply.value_or(false));
        });
}

void Application::show_extension_permission_prompt(WebView::ExtensionPermissionPrompt const& prompt)
{
    auto* ui = ConnectionFromUI::the();
    if (!ui) {
        WebView::Application::show_extension_permission_prompt(prompt);
        return;
    }
    Vector<Hub::ExtensionPermissionGroup> groups;
    for (auto const& group : prompt.groups)
        groups.append({ .heading = group.heading, .lines = group.lines });
    FFI::async_extension_permission_prompt(ui->service(), Hub::ExtensionPermissionPrompt {
                                                              .title = prompt.title,
                                                              .intro = prompt.intro,
                                                              .groups = move(groups),
                                                          },
        m_extension_permission_prompt.track([this, request_id = prompt.request_id](IPC::ReplyOr<bool> reply) {
            answer_extension_permission_prompt(request_id, reply.value_or(false));
        }));
}

// NB: One prompt shows at a time.
void Application::close_extension_permission_prompt(u64)
{
    m_extension_permission_prompt.cancel_all();
}

void Application::show_extension_notice(String const& title, String const& text)
{
    if (auto* ui = ConnectionFromUI::the())
        ui->send<Messages::HubClient::ExtensionNotice>(title, text);
    else
        WebView::Application::show_extension_notice(title, text);
}

void Application::choose_extension_to_install()
{
    if (auto* ui = ConnectionFromUI::the())
        ui->send<Messages::HubClient::ChooseExtensionToInstall>();
}

// The icon that the toolbar button shows: the one that the extension set, as pixels that the Hub only copies, or that
// of the manifest, once it is decoded. The icons that the extension set are kept by their serials while they show.
Optional<Gfx::ShareableBitmap> Application::extension_action_icon(WebView::Extension const& extension, WebView::ExtensionActionState const& state, HashMap<u64, Gfx::ShareableBitmap>& icons_in_use)
{
    if (state.icon_serial == 0)
        return m_extension_toolbar_icons.icon_of(extension);
    if (auto icon = icons_in_use.get(state.icon_serial); icon.has_value())
        return *icon;
    Optional<Gfx::ShareableBitmap> icon;
    if (auto kept_icon = m_extension_action_icons.get(state.icon_serial); kept_icon.has_value())
        icon = *kept_icon;
    if (!icon.has_value()) {
        // NB: The size is at most 256 pixels wide and high, as the Hub checked.
        auto size = Gfx::IntSize { static_cast<int>(state.icon_width), static_cast<int>(state.icon_height) };
        auto bitmap = Gfx::Bitmap::create_shareable(Gfx::BitmapFormat::RGBA8888, Gfx::AlphaType::Unpremultiplied, size);
        if (bitmap.is_error() || state.icon_rgba.size() != static_cast<size_t>(size.width()) * size.height() * 4)
            return m_extension_toolbar_icons.icon_of(extension);
        for (int y = 0; y < size.height(); ++y)
            memcpy(bitmap.value()->scanline_u8(y), state.icon_rgba.offset_pointer(y * size.width() * 4), size.width() * 4);
        icon = bitmap.value()->to_shareable_bitmap();
    }
    icons_in_use.set(state.icon_serial, *icon);
    return icon;
}

void Application::send_extension_actions_to_ui()
{
    auto* ui = ConnectionFromUI::the();
    if (!ui || !FFI::hub_ui_ready(&ui->service()))
        return;
    Vector<ExtensionAction> actions;
    Vector<u64> load_serials;
    HashMap<u64, Gfx::ShareableBitmap> action_icons;
    bool has_loaded_extensions = false;
    for (auto const& extension : extension_registry().extensions()) {
        if (!extension->is_loaded())
            continue;
        has_loaded_extensions = true;
        load_serials.append(extension->load_serial());
        for (bool sidebar : { false, true }) {
            if (sidebar ? !extension->has_sidebar() : !extension->has_browser_action())
                continue;
            auto state_of = [&](Optional<u64> tab_id) -> Optional<ExtensionActionState> {
                auto state = extension->toolbar_state(tab_id, sidebar);
                if (!state.has_value())
                    return {};
                auto color_of = [](Optional<Array<u8, 4>> const& rgba) -> Optional<Gfx::Color> {
                    if (!rgba.has_value())
                        return {};
                    return Gfx::Color((*rgba)[0], (*rgba)[1], (*rgba)[2], (*rgba)[3]);
                };
                return ExtensionActionState {
                    .title = move(state->title),
                    .icon = sidebar && !state->icon_serial ? m_extension_sidebar_icons.icon_of(*extension, true) : extension_action_icon(*extension, *state, action_icons),
                    .badge_text = move(state->badge_text),
                    .badge_background_color = color_of(state->badge_background_color),
                    .badge_text_color = color_of(state->badge_text_color),
                    .enabled = state->enabled,
                };
            };
            auto state = state_of({});
            if (!state.has_value())
                continue;
            Vector<ExtensionActionTab> tabs;
            // NB: The UI gets the values of only the tabs that windows show, and those of another tab once one shows it.
            for (auto tab_id : sidebar || extension->opens_sidebar_on_click() ? WebView::ExtensionTabs::tab_ids_of(*extension) : extension->action_tabs()) {
                auto view = WebView::ViewImplementation::find_view_by_id(tab_id);
                if (!view.has_value() || !view->is_current_tab_of_window())
                    continue;
                if (auto tab_state = state_of(tab_id); tab_state.has_value())
                    tabs.append({ .tab_id = tab_id, .state = tab_state.release_value() });
            }
            actions.append({
                .extension_id = extension->id(),
                .display_name = extension->name(),
                .state = state.release_value(),
                .tabs = move(tabs),
                .pinned = (!sidebar || !extension->has_browser_action()) && extension_registry().is_pinned_to_toolbar(extension->id()),
                .is_page_action = !sidebar && extension->action_namespace() == "pageAction"sv,
                .has_options_page = extension->options_url().has_value(),
                .is_sidebar = sidebar && extension->has_browser_action(),
                .runs_in_private_windows = extension->may_run_in(WebView::IsPrivate::Yes),
            });
        }
    }
    m_extension_sidebar_icons.keep_only(load_serials);
    m_extension_toolbar_icons.keep_only(load_serials);
    m_extension_action_icons = move(action_icons);
    ui->send<Messages::HubClient::ExtensionActionsChanged>(move(actions), has_loaded_extensions);
}

void Application::set_extension_pinned(StringView extension_id, bool pinned)
{
    if (auto result = extension_registry().set_pinned_to_toolbar(extension_id, pinned); result.is_error())
        warnln("Could not change where the toolbar button of the extension {} shows: {}", extension_id, result.error());
    send_extension_actions_to_ui();
}

bool Application::ui_places_tabs_in_windows() const
{
    return ConnectionFromUI::the() != nullptr;
}

Optional<WebView::ViewImplementation&> Application::active_web_view() const
{
    if (auto* view = FFI::hub_active_view(m_browser))
        return *view;
    return {};
}

Optional<WebView::ViewImplementation&> Application::open_blank_new_tab(Web::HTML::ActivateTab activate_tab, WebView::ViewImplementation const* related_view, MayBePrivate may_be_private) const
{
    auto* ui = ConnectionFromUI::the();
    if (!ui)
        return WebView::Application::open_blank_new_tab(activate_tab, related_view, may_be_private);

    auto* view = FFI::hub_open_blank_new_tab(&ui->service(), related_view ? related_view->view_id() : 0, activate_tab == Web::HTML::ActivateTab::Yes, may_be_private == MayBePrivate::Yes);
    if (!view)
        return {};
    return *view;
}

// The Rust endpoint encodes these values in AppOpenViewInNewTab.
static_assert(to_underlying(WebView::IsPrivate::No) == 0 && to_underlying(WebView::IsPrivate::Yes) == 1);
static_assert(sizeof(Web::HTML::ActivateTab) == sizeof(i32) && to_underlying(Web::HTML::ActivateTab::Yes) == 0 && to_underlying(Web::HTML::ActivateTab::No) == 1);

u64 FFI::hub_create_blank_view(View const* source, bool is_private)
{
    auto initial_state = source ? source->initial_state_for_related_view() : View::InitialState {};
    initial_state.is_private = is_private ? WebView::IsPrivate::Yes : WebView::IsPrivate::No;
    auto* view = Application::the().create_view_for_new_tab(move(initial_state));
    return view ? view->view_id() : 0;
}

// NB: Which window a tab goes to must not depend on what is active once the UI reads the message. A tab must stay in
//     the browsing session of the page that opened it. With no such page, the active view here is the one that was
//     active when the UI sent what led to this, since the UI's messages arrive in order.
Application::NewTabSource Application::new_tab_source(WebView::ViewImplementation const* source_view) const
{
    auto active_view = active_web_view();
    if (!source_view && active_view.has_value())
        source_view = &*active_view;
    if (!source_view)
        return {};
    return { source_view->view_id(), source_view->is_private() };
}

void Application::open_url_in_new_tab(URL::URL const& url, Web::HTML::ActivateTab activate_tab, WebView::ViewImplementation const* source_view) const
{
    if (auto* ui = ConnectionFromUI::the()) {
        auto source = new_tab_source(source_view);
        ui->send<Messages::HubClient::AppOpenUrlInNewTab>(url, activate_tab, source.view_id, source.is_private);
    } else {
        WebView::Application::open_url_in_new_tab(url, activate_tab, source_view);
    }
}

void Application::open_urls_in_new_tabs(ReadonlySpan<URL::URL> urls) const
{
    auto* ui = ConnectionFromUI::the();
    if (!ui) {
        WebView::Application::open_urls_in_new_tabs(urls);
        return;
    }
    Vector<URL::URL> urls_to_open;
    urls_to_open.append(urls.data(), urls.size());
    ui->send<Messages::HubClient::AppOpenUrlsInNewTabs>(move(urls_to_open));
}

void Application::open_url_in_new_window(URL::URL const& url, WebView::IsPrivate is_private)
{
    if (auto* ui = ConnectionFromUI::the())
        ui->send<Messages::HubClient::AppOpenUrlInNewWindow>(url, is_private);
}

void Application::open_navigation_in_new_tab(WebView::WebContentPage::NavigationFromPage navigation, Web::HTML::ActivateTab activate_tab, WebView::ViewImplementation const* source_view) const
{
    if (auto* ui = ConnectionFromUI::the()) {
        auto source = new_tab_source(source_view);
        ui->send<Messages::HubClient::AppOpenNavigationInNewTab>(navigation.descriptor, activate_tab, source.view_id, source.is_private);
        WebView::WebContentPage::hold_navigation(move(navigation));
    } else {
        WebView::Application::open_navigation_in_new_tab(move(navigation), activate_tab, source_view);
    }
}

void Application::open_navigation_in_new_window(WebView::WebContentPage::NavigationFromPage navigation, WebView::IsPrivate is_private)
{
    if (auto* ui = ConnectionFromUI::the()) {
        ui->send<Messages::HubClient::AppOpenNavigationInNewWindow>(navigation.descriptor, is_private);
        WebView::WebContentPage::hold_navigation(move(navigation));
    }
}

NonnullRefPtr<Core::Promise<ByteString>> Application::ask_user_for_download_path(ByteString const& file) const
{
    auto* ui = ConnectionFromUI::the();
    if (!ui)
        return WebView::Application::ask_user_for_download_path(file);

    auto promise = Core::Promise<ByteString>::construct();
    FFI::async_app_ask_user_for_download_path(ui->service(), file, [promise](auto reply) {
        if (!reply.is_error() && reply.value().has_value())
            promise->resolve(reply.value().release_value());
        else
            promise->reject(Error::from_errno(ECANCELED));

        // Any dialog requested by the promise's handlers must reach the UI before it can quit.
        if (auto* ui = ConnectionFromUI::the())
            ui->send<Messages::HubClient::AppDidHandleDownloadPath>();
    });
    return promise;
}

ByteString Application::configured_download_directory(WebView::IsPrivate privacy) const
{
    return DownloadCenter::the().preferences_for(privacy).save_directory.to_byte_string();
}

bool Application::ask_where_to_save(WebView::IsPrivate privacy) const
{
    return DownloadCenter::the().preferences_for(privacy).ask_where_to_save;
}

void Application::remember_download_directory(WebView::IsPrivate privacy, String path) const
{
    DownloadCenter::the().remember_save_directory(privacy, move(path));
}

bool Application::is_download_destination_reserved(StringView path) const
{
    return DownloadCenter::the().reserves_destination(path);
}

ErrorOr<bool> Application::enqueue_managed_download(u64 source_view_id, URL::URL const& url, ByteString const& suggested_filename, Optional<LexicalPath> const& user_chosen_destination)
{
    // The Download Center queue accepts credential-free HTTP(S) items only.
    if (url.scheme() != "http"sv && url.scheme() != "https"sv)
        return false;
    if (!url.host().has_value() || !url.username().is_empty() || !url.password().is_empty())
        return false;

    auto* view = find_view(source_view_id);
    if (!view)
        return Error::from_string_literal("The source tab is no longer available");

    ByteString directory;
    ByteString relative_path;
    if (user_chosen_destination.has_value()) {
        directory = user_chosen_destination->dirname();
        relative_path = user_chosen_destination->basename();
    } else {
        // The streaming caller can wait for an asynchronous destination.
        if (should_prompt_for_download(view->is_private()))
            return false;
        directory = TRY(download_directory(view->is_private()));
        relative_path = Web::sanitize_suggested_download_filename(suggested_filename).to_byte_string();
    }
    if (directory.is_empty() || relative_path.is_empty())
        return Error::from_string_literal("The download destination is unavailable");

    JsonObject item;
    item.set("url"sv, url.serialize());
    item.set("relativePath"sv, TRY(String::from_utf8(relative_path.view())));
    JsonArray items;
    items.must_append(move(item));

    JsonObject request;
    request.set("operation"sv, "enqueue"_string);
    request.set("directory"sv, TRY(String::from_utf8(directory.view())));
    request.set("items"sv, move(items));
    // The easy path keeps vanilla naming behavior (unique names on collision); the save dialog's own
    // replacement choice wins for a user-picked path it already confirmed.
    if (user_chosen_destination.has_value() && FileSystem::exists(user_chosen_destination->string())) {
        request.set("conflict"sv, "overwrite"_string);
        request.set("confirmOverwrite"sv, true);
    } else {
        request.set("conflict"sv, "uniquify"_string);
    }

    auto result = DownloadCenter::the().request(request, *view);
    if (!result.is_object())
        return Error::from_string_literal("The download manager returned an invalid response");
    auto const& response = result.as_object();
    if (!response.get_bool("ok"sv).value_or(false) || response.get_integer<u64>("acceptedCount"sv).value_or(0) != 1)
        return Error::from_string_literal("The download manager could not queue this download");
    return true;
}

void Application::display_download_confirmation_dialog(StringView download_name, LexicalPath const& path) const
{
    if (auto* ui = ConnectionFromUI::the())
        ui->send<Messages::HubClient::AppDisplayDownloadConfirmationDialog>(MUST(String::from_utf8(download_name)), path.string());
    else
        WebView::Application::display_download_confirmation_dialog(download_name, path);
}

void Application::display_error_dialog(StringView error_message) const
{
    if (auto* ui = ConnectionFromUI::the())
        ui->send<Messages::HubClient::AppDisplayErrorDialog>(MUST(String::from_utf8(error_message)));
    else
        WebView::Application::display_error_dialog(error_message);
}

void Application::display_openssl_mismatch(PlatformFeatures::OpenSSLFacts const& facts)
{
    if (auto* ui = ConnectionFromUI::the())
        FFI::hub_display_openssl_mismatch(&ui->service(), facts.curl_version.has_value() ? facts.curl_version->bytes() : ReadonlyBytes {}, facts.linked_version.bytes());
}

#if defined(LADYBIRD_HAS_UPDATE_CHECK)
void Application::display_update_check_result(WebView::UpdateCheckResult const& result, WebView::UpdateCheckTrigger trigger)
{
    auto* ui = ConnectionFromUI::the();
    if (!ui)
        return;

    Optional<String> version;
    Optional<URL::URL> release_notes;
    auto install_method = WebView::InstallMethod::Source;
    if (result.update.has_value()) {
        version = result.update->version;
        release_notes = result.update->release_notes;
        install_method = result.update->install_method;
    }
    ui->send<Messages::HubClient::AppDisplayUpdateCheckResult>(result.kind, move(version), move(release_notes), install_method, trigger);
}
#endif

void Application::set_clipboard_text(String text, ClipboardType type)
{
    if (auto* ui = ConnectionFromUI::the())
        ui->send<Messages::HubClient::AppSetClipboardText>(move(text), type);
    else
        WebView::Application::set_clipboard_text(move(text), type);
}

void Application::insert_clipboard_item(Web::Clipboard::SystemClipboardItem item)
{
    if (auto* ui = ConnectionFromUI::the())
        ui->send<Messages::HubClient::AppInsertClipboardItem>(move(item));
    else
        WebView::Application::insert_clipboard_item(move(item));
}

void Application::read_clipboard_text(ClipboardType type, Function<void(Utf16String)> on_read) const
{
    auto* ui = ConnectionFromUI::the();
    if (!ui) {
        WebView::Application::read_clipboard_text(type, move(on_read));
        return;
    }
    FFI::async_app_read_clipboard_text(ui->service(), type, [on_read = move(on_read)](auto reply) {
        on_read(reply.is_error() ? Utf16String {} : reply.release_value());
    });
}

void Application::read_clipboard_item(Function<void(Web::Clipboard::SystemClipboardItem)> on_read) const
{
    auto* ui = ConnectionFromUI::the();
    if (!ui) {
        WebView::Application::read_clipboard_item(move(on_read));
        return;
    }
    FFI::async_app_read_clipboard_item(ui->service(), [on_read = move(on_read)](auto reply) {
        on_read(reply.is_error() ? Web::Clipboard::SystemClipboardItem {} : reply.release_value());
    });
}

void Application::update_tabs_display() const
{
    if (auto* ui = ConnectionFromUI::the())
        ui->send<Messages::HubClient::AppUpdateTabsDisplay>();
}

void Application::did_clear_history_since(UnixDateTime since) const
{
    if (auto* ui = ConnectionFromUI::the())
        ui->send<Messages::HubClient::AppDidClearHistorySince>(since);
}

void Application::quit_for_signal()
{
    // NB: The UI keeps the session, so it is the UI that quits. We end along with it.
    if (auto* ui = ConnectionFromUI::the()) {
        ui->send<Messages::HubClient::AppQuitForSignal>();
        return;
    }
    WebView::Application::quit_for_signal();
}

void Application::destroy_view(u64 view_id)
{
    // NB: An extension popup or sidebar destroys its own view as it closes.
    if (auto* popup = extension_popup_with_view(view_id)) {
        close_extension_popup(popup->owner_view_id());
        return;
    }
    if (close_extension_sidebar_view(view_id))
        return;
    if (m_hibernation_coordinator)
        m_hibernation_coordinator->view_will_be_destroyed(view_id);
    FFI::hub_remove_view(m_browser, view_id);
}

NonnullOwnPtr<WebView::DefaultBrowser> Application::create_default_browser()
{
    if (ui_info())
        return make<DefaultBrowserInUI>();
    return WebView::Application::create_default_browser();
}

NonnullOwnPtr<WebView::CaptureAuthorizer> Application::create_capture_authorizer()
{
    // NB: The UI tells of no authorization where the system has no say over capture devices.
    if (auto const* info = ui_info(); info && info->microphone_authorization.has_value() && info->camera_authorization.has_value()
        && *info->microphone_authorization <= WebView::CaptureAuthorization::Denied && *info->camera_authorization <= WebView::CaptureAuthorization::Denied) {
        FFI::hub_initialize_capture_authorizer(m_browser, *info->microphone_authorization, *info->camera_authorization);
        return make<CaptureAuthorizerInUI>();
    }
    return WebView::Application::create_capture_authorizer();
}

NonnullOwnPtr<WebView::NotificationBackend> Application::create_notification_backend()
{
    if (ConnectionFromUI::the())
        return make<NotificationBackendInUI>();
    return WebView::Application::create_notification_backend();
}

OwnPtr<WebView::MediaSessionPlatformBackend> Application::create_media_session_platform_backend()
{
    if (ConnectionFromUI::the())
        return make<MediaSessionPlatformBackendInUI>();
    return {};
}

void Application::on_devtools_enabled() const
{
    WebView::Application::on_devtools_enabled();
    if (auto* ui = ConnectionFromUI::the())
        ui->send<Messages::HubClient::AppDidEnableDevtools>(*bound_devtools_port());
}

void Application::on_devtools_disabled() const
{
    WebView::Application::on_devtools_disabled();
    if (auto* ui = ConnectionFromUI::the())
        ui->send<Messages::HubClient::AppDidDisableDevtools>();
}

void Application::on_compositor_gpu_painting_changed() const
{
    if (auto* ui = ConnectionFromUI::the())
        ui->send<Messages::HubClient::AppGpuPaintingChanged>(compositor_gpu_painting_enabled());
}

Optional<String> Application::ui_font_family() const
{
    if (auto const* info = ui_info())
        return info->ui_font_family;
    return WebView::Application::ui_font_family();
}

Vector<String> Application::available_ui_font_families() const
{
    if (auto const* info = ui_info())
        return info->available_ui_font_families;
    return WebView::Application::available_ui_font_families();
}

Web::CSS::PreferredColorScheme Application::interface_color_scheme() const
{
    if (auto const* info = ui_info())
        return info->interface_color_scheme;
    return WebView::Application::interface_color_scheme();
}

Optional<String> Application::system_font_family() const
{
    if (auto const* info = ui_info())
        return info->system_font_family;
    return WebView::Application::system_font_family();
}

bool Application::supports_picture_in_picture() const
{
    if (auto const* info = ui_info())
        return info->supports_picture_in_picture;
    return WebView::Application::supports_picture_in_picture();
}

OwnPtr<WebView::PictureInPictureWindow> Application::create_picture_in_picture_window(WebView::WebContentPage& requesting_page, WebView::CanonicalTraversable& traversable, Gfx::IntSize video_size)
{
    if (!ConnectionFromUI::the())
        return WebView::Application::create_picture_in_picture_window(requesting_page, traversable, video_size);

    auto& owner_view = static_cast<View&>(requesting_page.view());
    auto initial_state = owner_view.initial_state_for_related_view();
    initial_state.owner_view_id = owner_view.view_id();
    // The UI shows the view in a window of its own, which has a page host of its own.
    initial_state.page_host_id = {};
    initial_state.is_tab = false;
    initial_state.scales_frames_to_fit = true;
    auto screen_size = owner_view.screen_size();
    auto& view = create_view(move(initial_state), traversable);
    return make<PictureInPictureWindowInUI>(view, owner_view.view_id(), video_size, WebView::PictureInPictureWindow::initial_size(video_size, screen_size));
}

class SidebarInUI final : public WebView::ExtensionSidebar {
public:
    AK_ALLOC_WITH_KMALLOC;

    SidebarInUI(View& view, String id)
        : ExtensionSidebar(move(id))
        , m_view(view)
    {
    }

    virtual ~SidebarInUI() override
    {
        if (auto* ui = ConnectionFromUI::the())
            ui->send<Messages::HubClient::ExtensionSidebarClose>(m_view.view_id());
        Application::the().destroy_view(m_view.view_id());
    }

    virtual WebView::ViewImplementation& view() override { return m_view; }

    virtual void set_view_visible(bool visible) override
    {
        if (auto* ui = ConnectionFromUI::the())
            ui->send<Messages::HubClient::ExtensionSidebarVisibility>(m_view.view_id(), visible);
    }

private:
    View& m_view;
};

OwnPtr<WebView::ExtensionSidebar> Application::create_extension_sidebar(WebView::ViewImplementation& tab, u64 window_id, String extension_id)
{
    auto* ui = ConnectionFromUI::the();
    if (!ui)
        return WebView::Application::create_extension_sidebar(tab, window_id, move(extension_id));

    auto key = WebView::ExtensionTabs::window_key_of(window_id);
    if (!key.has_value())
        return {};
    auto initial_state = static_cast<View&>(tab).initial_state_for_related_view();
    initial_state.page_host_id = {};
    initial_state.is_tab = false;
    initial_state.extension_sidebar_window = window_id;
    auto* view = create_view_for_new_tab(move(initial_state));
    if (!view)
        return {};
    ui->send<Messages::HubClient::ExtensionSidebarOpen>(view->view_id(), *key, extension_id);
    return make<SidebarInUI>(*view, move(extension_id));
}

OwnPtr<WebView::ExtensionPopup> Application::create_extension_popup(WebView::ViewImplementation& owner_view, String extension_id)
{
    if (!ConnectionFromUI::the())
        return WebView::Application::create_extension_popup(owner_view, move(extension_id));

    auto& owner = static_cast<View&>(owner_view);
    auto initial_state = owner.initial_state_for_related_view();
    initial_state.owner_view_id = owner.view_id();
    initial_state.page_host_id = {};
    initial_state.is_tab = false;
    initial_state.is_extension_popup = true;
    auto device_pixel_ratio = initial_state.device_pixel_ratio;
    auto* view = create_view(move(initial_state), create_traversable_for_extension_popup(owner_view, extension_id).ptr());
    if (!view)
        return {};
    // NB: The page is laid out at the popup's size until the UI shows it.
    auto size = WebView::ExtensionPopup::minimum_size.to_type<double>() * device_pixel_ratio;
    view->set_viewport(size.to_rounded<int>().to_type<Web::DevicePixels>(), device_pixel_ratio);
    return make<ExtensionPopupInUI>(*view, owner.view_id(), move(extension_id));
}

void Application::focus_page_from_notification(WebView::WebContentPage& page)
{
    if (auto* ui = ConnectionFromUI::the())
        ui->send<Messages::HubClient::AppFocusViewFromNotification>(page.view().view_id());
}

void Application::open_url_in_new_tab_from_notification(URL::URL const& url, Web::PageId, WebView::CanonicalTraversable* canonical_traversable, WebView::IsPrivate is_private)
{
    Optional<u64> view_id;
    if (canonical_traversable) {
        if (auto view = canonical_traversable->view(); view.has_value())
            view_id = view->view_id();
    }
    if (auto* ui = ConnectionFromUI::the())
        ui->send<Messages::HubClient::AppOpenUrlInNewTabFromNotification>(url, view_id, is_private);
}

void Application::resolve_external_url_handler(URL::URL const& url, WebView::ExternalURLHandlerCallback callback) const
{
    auto* ui = ConnectionFromUI::the();
    if (!ui) {
        WebView::Application::resolve_external_url_handler(url, move(callback));
        return;
    }
    FFI::async_external_url_resolve_handler(ui->service(), url, [callback = move(callback)](auto reply) {
        if (reply.is_error() || !reply.value().handler_id().has_value())
            return callback(nullptr);
        auto& handler = reply.value();
        callback(adopt_ref(*new ExternalURLHandlerInUI(*handler.handler_id(), handler.take_application_name(), handler.is_ladybird())));
    });
}

void Application::launch_external_url(u64 handler_id, URL::URL const& url, Function<void(bool)> callback) const
{
    auto* ui = ConnectionFromUI::the();
    if (!ui) {
        callback(false);
        return;
    }
    FFI::async_external_url_launch(ui->service(), handler_id, url, [callback = move(callback)](auto reply) {
        callback(reply.value_or(false));
    });
}

bool Application::supports_clipboard_type(WebView::Application::ClipboardType type) const
{
    if (auto const* info = ui_info())
        return type == ClipboardType::Text || info->supports_selection_clipboard;
    return WebView::Application::supports_clipboard_type(type);
}

bool Application::supports_system_menu_bar() const
{
    if (auto const* info = ui_info())
        return info->supports_system_menu_bar;
    return WebView::Application::supports_system_menu_bar();
}

bool Application::supports_vertical_tabs() const
{
    if (auto const* info = ui_info())
        return info->supports_vertical_tabs;
    return WebView::Application::supports_vertical_tabs();
}

bool Application::supports_private_browsing_windows() const
{
    if (auto const* info = ui_info())
        return info->supports_private_browsing_windows;
    return WebView::Application::supports_private_browsing_windows();
}

bool Application::supports_client_side_window_decorations() const
{
    if (auto const* info = ui_info())
        return info->supports_client_side_window_decorations;
    return WebView::Application::supports_client_side_window_decorations();
}

bool Application::platform_reports_scroll_momentum() const
{
    if (auto const* info = ui_info())
        return info->reports_scroll_momentum;
    return WebView::Application::platform_reports_scroll_momentum();
}

bool Application::platform_scrolls_elastically() const
{
    if (auto const* info = ui_info())
        return info->scrolls_elastically;
    return WebView::Application::platform_scrolls_elastically();
}

bool Application::platform_scrollbar_track_press_jumps() const
{
    if (auto const* info = ui_info())
        return info->scrollbar_track_press_jumps;
    return WebView::Application::platform_scrollbar_track_press_jumps();
}

bool Application::platform_scrollbars_always_shown() const
{
    if (auto const* info = ui_info())
        return info->scrollbars_always_shown;
    return WebView::Application::platform_scrollbars_always_shown();
}

bool Application::platform_prefers_reduced_motion() const
{
    if (auto const* info = ui_info())
        return info->prefers_reduced_motion;
    return WebView::Application::platform_prefers_reduced_motion();
}

bool Application::platform_prefers_more_contrast() const
{
    if (auto const* info = ui_info())
        return info->prefers_more_contrast;
    return WebView::Application::platform_prefers_more_contrast();
}

Vector<String> Application::platform_preferred_languages() const
{
    if (auto const* info = ui_info())
        return info->preferred_languages;
    return WebView::Application::platform_preferred_languages();
}

Optional<Gfx::GpuDeviceIdentity> Application::platform_presentation_gpu_device() const
{
    if (auto const* info = ui_info())
        return info->presentation_gpu_device;
    return WebView::Application::platform_presentation_gpu_device();
}

Optional<Gfx::DrmRenderNode> Application::platform_presentation_render_node() const
{
    if (auto const* info = ui_info())
        return info->presentation_render_node;
    return WebView::Application::platform_presentation_render_node();
}

Vector<u64> Application::platform_presentation_drm_format_modifiers() const
{
    if (auto const* info = ui_info())
        return info->presentation_drm_format_modifiers;
    return WebView::Application::platform_presentation_drm_format_modifiers();
}

}
