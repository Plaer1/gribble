/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/Function.h>
#include <AK/NumericLimits.h>
#include <AK/Vector.h>
#include <LibDatabase/Database.h>
#include <LibMain/Main.h>
#include <LibURL/Parser.h>
#include <LibWebView/BrowsingSession.h>
#include <LibWebView/BrowserOwnedNavigation.h>
#include <LibWebView/CanonicalBrowsingContext.h>
#include <LibWebView/CanonicalBrowsingContextGroup.h>
#include <LibWebView/HibernationCoordinator.h>
#include <LibWebView/Identity/Profile.h>
#include <LibWebView/Identity/Service.h>
#include <LibWebView/Settings.h>
#include <LibWebView/StorageJar.h>
#include <LibWebView/StorageWriteBarrier.h>
#include <LibWebView/TabFormRestoreSnapshot.h>
#include <LibWebView/TabHostRegistry.h>
#include <LibWebView/WebContentClient.h>
#include <UI/Qt/Application.h>
#include <UI/Qt/BrowserWindow.h>
#include <UI/Qt/ChromeStyle.h>
#include <UI/Qt/JavaScriptDialog.h>
#include <UI/Qt/StringUtils.h>
#include <UI/Qt/SystemAppearance.h>
#include <UI/Qt/Tab.h>
#include <UI/Qt/TabHibernationFacts.h>
#include <UI/Qt/WebContentView.h>

#include <QApplication>
#include <QKeyEvent>
#include <QMenu>
#include <QMouseEvent>
#include <QStatusBar>
#include <QTimer>

#include <cstdio>

namespace WebView {

class SettingsTestAccess {
public:
    static ErrorOr<void> set_hibernation_site_excluded_with_injected_pre_replace_failure(Settings& settings, URL::URL const& url, bool excluded)
    {
        return settings.set_hibernation_site_excluded_impl(url, excluded, []() -> ErrorOr<void> {
            return Error::from_string_literal("Injected failure immediately before settings replacement");
        });
    }
};

}

namespace Ladybird {

using Reason = WebView::TabHibernationPolicy::Reason;

class CountingTabSettingsObserver final : public WebView::SettingsObserver {
public:
    virtual void tab_settings_changed() override { ++tab_settings_change_count; }
    size_t tab_settings_change_count { 0 };
};

class UnownedViewForCaptureTest final : public WebView::ViewImplementation {
public:
    explicit UnownedViewForCaptureTest(WebView::IsPrivate is_private)
        : ViewImplementation(is_private)
    {
    }

    virtual Web::DevicePixelSize viewport_size() const override { return {}; }
    virtual Gfx::IntPoint to_content_position(Gfx::IntPoint position) const override { return position; }
    virtual Gfx::IntPoint to_widget_position(Gfx::IntPoint position) const override { return position; }
};

static void log_stage(StringView stage)
{
    std::fprintf(stderr, "[hibernation-fixture] %.*s\n", static_cast<int>(stage.length()), stage.characters_without_null_termination());
    std::fflush(stderr);
}

static URL::URL fixture_url(StringView base, StringView path)
{
    auto text = MUST(String::formatted("{}{}", base, path));
    auto url = URL::Parser::basic_parse(text);
    VERIFY(url.has_value());
    return url.release_value();
}

static QMenu* active_menu()
{
    return qobject_cast<QMenu*>(QApplication::activePopupWidget());
}

static QAction* find_action(QMenu& menu, QString const& object_name)
{
    for (auto* action : menu.findChildren<QAction*>()) {
        if (action->objectName() == object_name)
            return action;
    }
    return nullptr;
}

// Friend of BrowserWindow, so the fixture can drive the scheduler with an aged clock instead of waiting minutes.
class BrowserWindowTabTestHarness {
public:
    struct Step {
        char const* name;
        Function<bool()> ready;
        Function<void()> act;
    };

    BrowserWindowTabTestHarness(BrowserWindow& window, String base)
        : m_window(window)
        , m_base(move(base))
    {
    }

    WebView::TabModel& model() { return m_window.session().tab_model(); }
    WebView::TabHostRegistry& registry() { return m_window.session().tab_host_registry(); }

    bool transient_session_accepts_snapshot_write()
    {
        auto tab_id = m_window.create_logical_tab_record(URL::about_blank(), "Transient fallback tab"_string, false, false);
        if (!tab_id.has_value() || !model().tab(tab_id.value()))
            return false;
        m_window.flush_tab_model_snapshot();
        return !m_window.m_tab_model_snapshot_flush_pending;
    }

    bool observation_reads_leave_browser_state_unchanged(WebView::SessionTabId id)
    {
        auto revision_before = model().revision();
        auto lifecycle_before = model().lifecycle_counts();
        auto hosts_before = registry().host_count();
        auto observation = traversable(id).begin_handoff_mutation_observation();
        (void)traversable(id).is_handoff_mutation_observation_current(observation);
        return model().revision() == revision_before
            && model().lifecycle_counts().live_tab_count == lifecycle_before.live_tab_count
            && registry().host_count() == hosts_before;
    }

    WebView::CanonicalTraversable& traversable(WebView::SessionTabId id) { return tab(id)->view().traversable(); }

    void begin_handoff_beforeunload_check(WebView::SessionTabId id)
    {
        m_handoff_operation_id.clear();
        m_handoff_done = false;
        m_handoff_result.clear();
        m_handoff_prompt_shown.clear();
        m_handoff_completion_count = 0;
        m_handoff_tab_id = id;
        m_handoff_revision_before = model().revision();
        m_handoff_lifecycle_before = model().lifecycle_counts();
        m_handoff_host_count_before = registry().host_count();
        auto operation_id = tab(id)->view().request_handoff_beforeunload_check([this](auto result, auto prompt_shown) {
            ++m_handoff_completion_count;
            m_handoff_result = result;
            m_handoff_prompt_shown = prompt_shown;
            m_handoff_done = true;
        });
        m_handoff_operation_id = operation_id;
        QTimer::singleShot(3000, &m_window, [this] {
            if (!handoff_beforeunload_prompt_is_open())
                log_handoff_prompt_diagnostic();
        });
    }

    bool handoff_operation_started() const { return m_handoff_operation_id.has_value(); }
    Optional<Web::HTML::CrossProcessId> handoff_operation_id() const { return m_handoff_operation_id; }
    Optional<Web::HTML::UnloadPromptShown> handoff_prompt_shown() const { return m_handoff_prompt_shown; }

    bool handoff_beforeunload_prompt_is_open() const
    {
        if (!m_handoff_operation_id.has_value())
            return false;
        auto* live = m_window.tab_host_for_id(m_handoff_tab_id);
        if (!live)
            return false;
        auto* widget = live->findChild<QWidget*>(QStringLiteral("LadybirdJavaScriptDialogOverlay"));
        if (!widget)
            return false;
        auto* dialog = static_cast<JavaScriptDialog*>(widget);
        return dialog->is_open() && dialog->handoff_before_unload_operation_id() == m_handoff_operation_id;
    }

    void log_handoff_prompt_diagnostic()
    {
        auto* live = m_window.tab_host_for_id(m_handoff_tab_id);
        if (!live) {
            warnln("[handoff diagnostic] operation started={}, done={}, callback_count={}, live host missing",
                m_handoff_operation_id.has_value(), m_handoff_done, m_handoff_completion_count);
            return;
        }
        auto* widget = live->findChild<QWidget*>("LadybirdJavaScriptDialogOverlay");
        auto* dialog = widget ? static_cast<JavaScriptDialog*>(widget) : nullptr;
        auto dialog_open = dialog && dialog->is_open();
        auto dialog_operation_matches = dialog && dialog->handoff_before_unload_operation_id() == m_handoff_operation_id;
        auto result = m_handoff_result.has_value() ? static_cast<int>(*m_handoff_result) : -1;
        auto prompt_shown = m_handoff_prompt_shown.has_value() ? static_cast<int>(*m_handoff_prompt_shown) : -1;
        auto lifecycle = model().lifecycle_counts();
        auto revision_matches = model().revision() == m_handoff_revision_before;
        auto hosts_match = registry().host_count() == m_handoff_host_count_before;
        auto logical_tabs_match = lifecycle.logical_tab_count == m_handoff_lifecycle_before.logical_tab_count;
        auto live_tabs_match = lifecycle.live_tab_count == m_handoff_lifecycle_before.live_tab_count;
        auto dormant_tabs_match = lifecycle.dormant_tab_count == m_handoff_lifecycle_before.dormant_tab_count;
        auto tab_is_live = model().tab(m_handoff_tab_id) && model().tab(m_handoff_tab_id)->lifecycle == WebView::TabLifecycle::Live;
        warnln("[handoff diagnostic] operation started={} done={} callbacks={} result={} prompt_shown={} overlay_open={} overlay_operation_matches={} revision_matches={} hosts_match={} logical_tabs_match={} live_tabs_match={} dormant_tabs_match={} tab_is_live={}",
            m_handoff_operation_id.has_value(), m_handoff_done, m_handoff_completion_count, result, prompt_shown, dialog_open, dialog_operation_matches, revision_matches, hosts_match, logical_tabs_match, live_tabs_match, dormant_tabs_match, tab_is_live);
    }

    void cancel_handoff_beforeunload_check()
    {
        VERIFY(m_handoff_operation_id.has_value());
        traversable(m_handoff_tab_id).cancel_handoff_beforeunload_check(*m_handoff_operation_id);
    }

    void request_ordinary_close_preflight_on_remote_participant()
    {
        WebView::WebContentPage* remote_page = nullptr;
        auto& owner = traversable(m_handoff_tab_id);
        auto displayed_page = owner.display_page();
        owner.for_each_hosting_page([&](WebView::WebContentPage& page) {
            if (&page != displayed_page.ptr())
                remote_page = &page;
        });
        VERIFY(remote_page);
        remote_page->async_request_close_preflight(0x48414e444f464601ull);
    }

    bool take_handoff_owed_reply_for_test()
    {
        VERIFY(m_handoff_operation_id.has_value());
        bool found_owed_reply = false;
        traversable(m_handoff_tab_id).for_each_hosting_page([&](WebView::WebContentPage& page) {
            found_owed_reply |= page.take_owed_reply({ WebView::OwedReply::Kind::BeforeunloadCheck, *m_handoff_operation_id, {} });
        });
        return found_owed_reply;
    }

    void deliver_late_handoff_reply_for_test()
    {
        VERIFY(m_handoff_operation_id.has_value());
        auto* live = tab(m_handoff_tab_id);
        VERIFY(live);
        traversable(m_handoff_tab_id).did_receive_handoff_beforeunload_check_result(
            live->view().page(), *m_handoff_operation_id,
            Web::HTML::CheckIfUnloadingIsCanceledResult::Continue,
            Web::HTML::UnloadPromptShown::Yes);
    }

    void deliver_wrong_page_handoff_reply_for_test()
    {
        VERIFY(m_handoff_operation_id.has_value());
        auto* live = tab(m_handoff_tab_id);
        VERIFY(live);
        // The pending reply is expected from the remote child page. Deliberately
        // submit an otherwise valid Continue from the displayed top-level page to
        // exercise the coordinator's source-page binding and fail-closed path.
        traversable(m_handoff_tab_id).did_receive_handoff_beforeunload_check_result(
            live->view().page(), *m_handoff_operation_id,
            Web::HTML::CheckIfUnloadingIsCanceledResult::Continue,
            Web::HTML::UnloadPromptShown::Yes);
    }

    void change_active_history_during_handoff_prompt()
    {
        VERIFY(m_handoff_operation_id.has_value());
        auto* live = tab(m_handoff_tab_id);
        VERIFY(live);
        live->view().run_javascript("history.pushState({}, '', '#handoff-mutated-while-prompt-open'); document.title = 'Handoff history mutated';"_string);
    }

    void refresh_handoff_state_baseline_after_expected_test_mutation()
    {
        m_handoff_revision_before = model().revision();
        m_handoff_lifecycle_before = model().lifecycle_counts();
        m_handoff_host_count_before = registry().host_count();
    }

    size_t handoff_completion_count() const { return m_handoff_completion_count; }

    void accept_handoff_beforeunload_prompt()
    {
        VERIFY(handoff_beforeunload_prompt_is_open());
        auto* live = m_window.tab_host_for_id(m_handoff_tab_id);
        auto* widget = live->findChild<QWidget*>(QStringLiteral("LadybirdJavaScriptDialogOverlay"));
        static_cast<JavaScriptDialog*>(widget)->accept();
    }

    bool handoff_result_is(Web::HTML::CheckIfUnloadingIsCanceledResult result) const
    {
        return m_handoff_done && m_handoff_result == result && m_handoff_prompt_shown == Web::HTML::UnloadPromptShown::Yes;
    }

    bool handoff_state_preserved()
    {
        auto lifecycle = model().lifecycle_counts();
        return m_handoff_done
            && !handoff_beforeunload_prompt_is_open()
            && model().revision() == m_handoff_revision_before
            && registry().host_count() == m_handoff_host_count_before
            && lifecycle.logical_tab_count == m_handoff_lifecycle_before.logical_tab_count
            && lifecycle.live_tab_count == m_handoff_lifecycle_before.live_tab_count
            && lifecycle.dormant_tab_count == m_handoff_lifecycle_before.dormant_tab_count
            && model().tab(m_handoff_tab_id) && model().tab(m_handoff_tab_id)->lifecycle == WebView::TabLifecycle::Live;
    }

    bool handoff_beforeunload_result_preserved_state()
    {
        return handoff_result_is(Web::HTML::CheckIfUnloadingIsCanceledResult::CanceledByBeforeUnload) && handoff_state_preserved();
    }

    size_t navigable_count(WebView::SessionTabId id)
    {
        size_t count = 0;
        traversable(id).for_each_in_inclusive_subtree([&](auto const&) {
            ++count;
            return IterationDecision::Continue;
        });
        return count;
    }

    size_t hosting_page_count(WebView::SessionTabId id)
    {
        size_t count = 0;
        traversable(id).for_each_hosting_page([&](auto&) { ++count; });
        return count;
    }

    bool has_remote_cross_origin_child(WebView::SessionTabId id)
    {
        auto root_host = traversable(id).display_page();
        if (!root_host)
            return false;
        bool found = false;
        traversable(id).for_each_in_inclusive_subtree([&](auto const& navigable) {
            if (!navigable.parent() || navigable.active_document().origin().is_same_origin(traversable(id).active_document().origin()))
                return IterationDecision::Continue;
            auto host = navigable.active_document().host();
            if (host && host != root_host && &host->client() != &root_host->client())
                found = true;
            return IterationDecision::Continue;
        });
        return found;
    }

    WebView::WebContentPage* isolated_remote_cross_origin_child_page(WebView::SessionTabId id)
    {
        auto& owner = traversable(id);
        auto root_host = owner.display_page();
        if (!root_host)
            return nullptr;

        WebView::WebContentPage* candidate = nullptr;
        bool ambiguous = false;
        owner.for_each_in_inclusive_subtree([&](auto const& navigable) {
            if (!navigable.parent() || !navigable.has_remote_host())
                return IterationDecision::Continue;
            auto& host = navigable.remote_host();
            if (&host == root_host.ptr() || &host.client() == &root_host->client()
                || navigable.active_document().origin().is_same_origin(owner.active_document().origin()))
                return IterationDecision::Continue;
            if (candidate && candidate != &host) {
                ambiguous = true;
                return IterationDecision::Break;
            }
            candidate = &host;
            return IterationDecision::Continue;
        });

        if (ambiguous || !candidate || !candidate->is_open())
            return nullptr;

        size_t client_page_count = 0;
        Web::PageId only_page_id {};
        candidate->client().for_each_page([&](WebView::WebContentPage& page) {
            ++client_page_count;
            only_page_id = page.id();
            return IterationDecision::Continue;
        });

        // The crash command terminates the entire renderer process. Never issue it
        // unless this disposable fixture process hosts exactly the expected child page.
        if (client_page_count != 1 || only_page_id != candidate->id() || candidate->client().page(candidate->id()) != candidate)
            return nullptr;
        return candidate;
    }

    bool crash_isolated_remote_cross_origin_child(WebView::SessionTabId id)
    {
        auto* page = isolated_remote_cross_origin_child_page(id);
        if (!page)
            return false;
        page->async_debug_request("crash-current-page"sv, ""sv);
        return true;
    }

    Tab* tab(WebView::SessionTabId id) { return m_window.tab_host_for_id(id); }
    int index_of(WebView::SessionTabId id)
    {
        auto index = m_window.m_tabs_container->index_of(id);
        VERIFY(index.has_value());
        return static_cast<int>(index.value());
    }

    Optional<WebView::SessionTabId> tab_with_path(StringView path) const
    {
        for (int index = 0; index < m_window.tab_count(); ++index) {
            auto id = m_window.tab_id_at_index(index);
            if (!id.has_value())
                continue;
            auto const* record = m_window.session().tab_model().tab(*id);
            if (!record)
                continue;
            auto serialized = record->url.serialize();
            if (serialized.contains(path))
                return *id;
        }
        return {};
    }

    Optional<WebView::SessionTabId> tab_id_at(int index) const { return m_window.tab_id_at_index(index); }
    BrowserWindow& window() { return m_window; }

    bool tab_shows(WebView::SessionTabId id, StringView path, StringView title)
    {
        return tab_shows(id, m_base, path, title);
    }

    bool tab_shows(WebView::SessionTabId id, StringView page_base, StringView path, StringView title)
    {
        auto* live = tab(id);
        if (!live || !live->is_loaded() || live->is_loading())
            return false;
        auto expected = fixture_url(page_base, path).serialize();
        return live->url().serialize() == expected && ak_string_from_qstring(live->title()) == title;
    }

    bool title_is(WebView::SessionTabId id, StringView title)
    {
        auto* live = tab(id);
        return live && live->is_loaded() && !live->is_loading() && ak_string_from_qstring(live->title()) == title;
    }

    bool title_starts_with(WebView::SessionTabId id, StringView prefix)
    {
        auto* live = tab(id);
        if (!live || !live->is_loaded() || live->is_loading())
            return false;
        auto title = ak_string_from_qstring(live->title());
        return title.bytes_as_string_view().starts_with(prefix);
    }

    bool tab_shows(BrowserWindow& window, WebView::SessionTabId id, StringView path, StringView title)
    {
        auto* live = window.tab_host_for_id(id);
        if (!live || !live->is_loaded() || live->is_loading())
            return false;
        auto expected = fixture_url(m_base, path).serialize();
        return live->url().serialize() == expected && ak_string_from_qstring(live->title()) == title;
    }

    bool secondary_origin_page_ready(WebView::SessionTabId id, StringView secondary_base)
    {
        if (tab_shows(id, secondary_base, "/client-b"sv, "Page B"sv))
            return true;
        if (!m_secondary_origin_wait_started.has_value())
            m_secondary_origin_wait_started = MonotonicTime::now();
        if (MonotonicTime::now() - *m_secondary_origin_wait_started < AK::Duration::from_seconds(15))
            return false;

        auto* live = tab(id);
        auto actual_url = live ? live->url().serialize() : "<no-tab-host>"_string;
        auto actual_title = live ? ak_string_from_qstring(live->title()) : "<no-tab-host>"_string;
        auto is_loaded = live && live->is_loaded();
        auto is_loading = live && live->is_loading();
        warnln("[hibernation-fixture] secondary-origin timeout: id={} host={} loaded={} loading={} url={} title={}", id, live != nullptr, is_loaded, is_loading, actual_url, actual_title);
        m_secondary_origin_timed_out = true;
        return true;
    }

    bool secondary_origin_timed_out() const { return m_secondary_origin_timed_out; }

    void begin_storage_write_drain(Vector<WebView::WebContentClient*> const& clients, u64 nonce)
    {
        VERIFY(!clients.is_empty());
        Vector<u64> incarnations;
        for (auto* client : clients) {
            VERIFY(client);
            incarnations.append(client->connection_incarnation());
        }
        m_storage_drain_nonce = nonce;
        m_storage_drain_time = 10;
        m_storage_drain_ack_count = 0;
        m_storage_drain_invalid_ack = false;
        m_storage_drain_host_count_before = registry().host_count();
        m_storage_drain_revision_before = model().revision();
        m_storage_drain_lifecycle_before = model().lifecycle_counts();
        m_storage_drain_clients = clients;
        m_storage_drain_barrier = MUST(WebView::StorageWriteBarrier::create(nonce, move(incarnations), m_storage_drain_time, 30'000));

        for (auto* client : m_storage_drain_clients) {
            client->on_storage_write_drain_acknowledged = [this](WebView::WebContentClient& replying_client, u64 received_nonce) {
                ++m_storage_drain_ack_count;
                bool is_expected_client = false;
                for (auto* expected_client : m_storage_drain_clients) {
                    if (expected_client == &replying_client) {
                        is_expected_client = true;
                        break;
                    }
                }
                if (received_nonce != m_storage_drain_nonce || !is_expected_client) {
                    m_storage_drain_invalid_ack = true;
                    return;
                }
                auto result = m_storage_drain_barrier->acknowledge(received_nonce, replying_client.connection_incarnation(), ++m_storage_drain_time);
                if (result.is_error())
                    m_storage_drain_invalid_ack = true;
            };
        }
        for (auto* client : m_storage_drain_clients)
            expect(!client->request_storage_write_drain(nonce).is_error(), "storage-write marker is sent on the selected live WebContent connection"sv);
    }

    bool storage_write_drain_completed() const
    {
        return m_storage_drain_barrier.has_value() && m_storage_drain_barrier->result().state == WebView::StorageWriteBarrier::State::Complete;
    }

    bool storage_write_drain_terminal() const
    {
        return m_storage_drain_invalid_ack || !m_storage_drain_barrier.has_value()
            || m_storage_drain_barrier->result().state != WebView::StorageWriteBarrier::State::Waiting;
    }

    bool storage_write_drain_is_exact_for(size_t expected_clients) const
    {
        if (!m_storage_drain_barrier.has_value() || m_storage_drain_invalid_ack || m_storage_drain_ack_count != expected_clients)
            return false;
        auto result = m_storage_drain_barrier->result();
        return result.state == WebView::StorageWriteBarrier::State::Complete
            && result.expected_client_count == expected_clients
            && result.acknowledged_client_count == expected_clients;
    }

    bool storage_write_drain_left_browser_state_unchanged()
    {
        auto after = model().lifecycle_counts();
        return registry().host_count() == m_storage_drain_host_count_before
            && model().revision() == m_storage_drain_revision_before
            && after.logical_tab_count == m_storage_drain_lifecycle_before.logical_tab_count
            && after.dormant_tab_count == m_storage_drain_lifecycle_before.dormant_tab_count
            && after.loading_tab_count == m_storage_drain_lifecycle_before.loading_tab_count
            && after.live_tab_count == m_storage_drain_lifecycle_before.live_tab_count
            && after.hibernating_tab_count == m_storage_drain_lifecycle_before.hibernating_tab_count
            && after.hibernated_tab_count == m_storage_drain_lifecycle_before.hibernated_tab_count
            && after.failed_tab_count == m_storage_drain_lifecycle_before.failed_tab_count
            && after.stack_count == m_storage_drain_lifecycle_before.stack_count;
    }

    void clear_storage_write_drain_callbacks()
    {
        for (auto* client : m_storage_drain_clients) {
            if (client)
                client->on_storage_write_drain_acknowledged = {};
        }
        m_storage_drain_clients.clear();
        m_storage_drain_barrier.clear();
    }

    bool local_storage_matches(String const& storage_key, StringView key, StringView expected_value, bool should_exist)
    {
        auto value = m_window.session().storage_jar->get_item(Web::StorageAPI::StorageEndpointType::LocalStorage, storage_key, Utf16String::from_utf8(key));
        if (!should_exist)
            return !value.has_value();
        return value == Optional<Utf16String> { Utf16String::from_utf8(expected_value) };
    }

    void snapshot_storage_host_identity(WebView::SessionTabId id)
    {
        auto* live_tab = tab(id);
        auto* host = registry().host(id);
        expect(live_tab && host && host->view_implementation() == &live_tab->view(), "storage fixture has the expected registered host before drain"sv);
        if (!live_tab || !host)
            return;
        m_storage_host_snapshots.append({
            .tab_id = id,
            .host = host,
            .view = &live_tab->view(),
            .connection_incarnation = live_tab->view().page().client().connection_incarnation(),
        });
    }

    void clear_storage_host_snapshots() { m_storage_host_snapshots.clear(); }

    bool storage_host_identities_unchanged()
    {
        if (m_storage_host_snapshots.is_empty())
            return false;
        for (auto const& snapshot : m_storage_host_snapshots) {
            auto* live_tab = tab(snapshot.tab_id);
            auto* host = registry().host(snapshot.tab_id);
            if (!live_tab || host != snapshot.host || &live_tab->view() != snapshot.view
                || host->view_implementation() != snapshot.view
                || live_tab->view().page().client().connection_incarnation() != snapshot.connection_incarnation)
                return false;
        }
        return true;
    }

    void expect(bool condition, StringView what)
    {
        if (condition)
            return;
        warnln("BrowserWindow hibernation fixture failed: {}", what);
        QCoreApplication::exit(1);
        m_failed = true;
    }

    void expect_reason(WebView::SessionTabId id, Reason expected, StringView what)
    {
        auto actual = m_window.hibernation_eligibility(id, BrowserWindow::HibernationRequest::Manual);
        if (actual != expected)
            warnln("  {}: expected '{}', got '{}'", what, WebView::TabHibernationPolicy::reason_description(expected), WebView::TabHibernationPolicy::reason_description(actual));
        expect(actual == expected, what);
    }

    void age_background_tab(WebView::SessionTabId id)
    {
        m_window.m_background_since.set(id, MonotonicTime::now() - AK::Duration::from_seconds(3 * 60));
    }

    void run_scheduler() { m_window.run_automatic_hibernation(); }

    void begin_viewport_scroll_capture(WebView::SessionTabId id, u64 capture_epoch)
    {
        auto* live = tab(id);
        auto const* record = model().tab(id);
        expect(live && record && record->lifecycle == WebView::TabLifecycle::Live, "scroll capture starts from a live record"sv);
        if (!live || !record)
            return;
        if (!m_form_ticket_issuance_checked) {
            verify_form_capture_ticket_issuance(*live, *record);
            m_form_ticket_issuance_checked = true;
        }
        m_viewport_capture_tab_id = id;
        auto generation = record->generation;
        if (m_viewport_capture_completion_count == 0) {
            bool callback_called = false;
            auto stale_generation = generation == NumericLimits<u64>::max() ? generation - 1 : generation + 1;
            live->view().capture_viewport_scroll_state(stale_generation, capture_epoch, [&](auto result) {
                callback_called = true;
                m_stale_generation_rejected = result.is_error();
            });
            expect(callback_called && m_stale_generation_rejected, "stale host generation is rejected before dispatch"sv);
            m_history_before_capture = live->view().session_history_snapshot();
        }
        m_viewport_capture_finished = false;
        m_viewport_capture_error = {};
        live->view().capture_viewport_scroll_state(generation, capture_epoch, [this](auto result) {
            if (result.is_error()) {
                m_viewport_capture_error = MUST(String::from_utf8(result.error().string_literal()));
                m_viewport_capture_finished = true;
                return;
            }
            m_viewport_capture_states = result.release_value();
            m_viewport_capture_finished = true;
            ++m_viewport_capture_completion_count;
        });
    }

    void begin_form_activity_observation(WebView::SessionTabId id)
    {
        auto* live = tab(id);
        auto const* record = model().tab(id);
        expect(live && record && record->lifecycle == WebView::TabLifecycle::Live, "form activity observation starts from a live record"sv);
        if (!live || !record)
            return;
        m_form_activity_finished = false;
        m_form_activity_error = false;
        m_form_activity_tab_id = id;
        m_form_activity_host_count_before = registry().host_count();
        m_form_activity_lifecycle_before = model().lifecycle_counts();
        m_form_activity_revision_before = model().revision();
        live->view().observe_form_activity(record->generation, [this, id](auto result) {
            m_form_activity_finished = true;
            if (!result.has_value()) {
                m_form_activity_error = true;
                std::fprintf(stderr, "[hibernation-fixture] form activity tab=%lld returned no aggregate; model revision delta=%lld, host delta=%lld\n",
                    static_cast<long long>(id), static_cast<long long>(model().revision() - m_form_activity_revision_before),
                    static_cast<long long>(registry().host_count()) - static_cast<long long>(m_form_activity_host_count_before));
                std::fflush(stderr);
                return;
            }
            m_form_activity_result = result->status;
            size_t dirty_frames = 0;
            size_t protected_frames = 0;
            for (auto const& frame : result->frames) {
                dirty_frames += frame.has_dirty_fields ? 1 : 0;
                protected_frames += frame.status != Web::HTML::FormStructureObservation::Status::Complete ? 1 : 0;
            }
            auto observation = Ladybird::TabHibernationFacts::observe(m_window.session(), id);
            Ladybird::TabHibernationFacts::update_form_activity(observation, result);
            m_form_activity_state = observation.dirty_edits;
            std::fprintf(stderr, "[hibernation-fixture] form activity tab=%lld aggregate=%u dirty_frames=%zu protected_frames=%zu facts=%u model_revision_delta=%lld host_delta=%lld\n",
                static_cast<long long>(id), to_underlying(result->status), dirty_frames, protected_frames, to_underlying(m_form_activity_state),
                static_cast<long long>(model().revision() - m_form_activity_revision_before),
                static_cast<long long>(registry().host_count()) - static_cast<long long>(m_form_activity_host_count_before));
            std::fflush(stderr);
        });
    }

    bool form_activity_finished() const { return m_form_activity_finished; }
    bool form_activity_is(Web::HTML::FormStructureObservation::ActivityAggregate::Status expected, Ladybird::TabHibernationFacts::State expected_state) const
    {
        return !m_form_activity_error && m_form_activity_tab_id > 0 && m_form_activity_result == expected && m_form_activity_state == expected_state;
    }
    bool form_activity_left_browser_state_unchanged()
    {
        return registry().host_count() == m_form_activity_host_count_before
            && model().lifecycle_counts().live_tab_count == m_form_activity_lifecycle_before.live_tab_count
            && model().lifecycle_counts().dormant_tab_count == m_form_activity_lifecycle_before.dormant_tab_count
            && model().revision() == m_form_activity_revision_before;
    }

    void begin_form_structure_capture(WebView::SessionTabId id)
    {
        auto* live = tab(id);
        auto const* record = model().tab(id);
        expect(live && record && record->lifecycle == WebView::TabLifecycle::Live, "structural roster capture starts from a live record"sv);
        if (!live || !record)
            return;
        m_form_structure_finished = false;
        m_form_structure_error = false;
        m_form_structure_tab_id = id;
        m_form_structure_host_count_before = registry().host_count();
        m_form_structure_revision_before = model().revision();
        bool stale_generation_called = false;
        bool stale_generation_rejected = false;
        auto stale_generation = record->generation == NumericLimits<u64>::max() ? record->generation - 1 : record->generation + 1;
        live->view().capture_form_structure_for_current_page(stale_generation, [&](auto result) {
            stale_generation_called = true;
            stale_generation_rejected = !result.has_value();
        });
        expect(stale_generation_called && stale_generation_rejected, "structural roster capture rejects a stale host generation before dispatch"sv);
        live->view().capture_form_structure_for_current_page(record->generation, [this, id](auto result) {
            m_form_structure_finished = true;
            if (!result.has_value()) {
                m_form_structure_error = true;
                return;
            }
            m_form_structure_reply = result.release_value();
            std::fprintf(stderr, "[hibernation-fixture] structural roster tab=%lld frames=%zu controls=%zu host_delta=%lld revision_delta=%lld\n",
                static_cast<long long>(id), m_form_structure_reply->frames.size(),
                m_form_structure_reply->frames.is_empty() ? 0 : m_form_structure_reply->frames[0].controls.size(),
                static_cast<long long>(registry().host_count()) - static_cast<long long>(m_form_structure_host_count_before),
                static_cast<long long>(model().revision() - m_form_structure_revision_before));
            std::fflush(stderr);
        });
    }

    bool form_structure_finished() const { return m_form_structure_finished; }
    bool form_structure_is_exact_value_free_input(WebView::SessionTabId id) const
    {
        if (m_form_structure_error || !m_form_structure_reply.has_value() || m_form_structure_tab_id != id
            || m_form_structure_reply->frames.size() != 1)
            return false;
        auto const& frame = m_form_structure_reply->frames[0];
        if (frame.status != Web::HTML::FormStructureObservation::Status::Complete || frame.controls.size() != 1)
            return false;
        auto const& control = frame.controls[0];
        auto const& element = control.element;
        return control.kind == Web::HTML::FormControlKind::TextInput
            && element.local_name == "input"_utf16
            && element.id_attribute == Optional<Utf16String> { "field"_utf16 }
        && element.input_type == Optional<Utf16String> { "text"_utf16 }
        && !element.name_attribute.has_value()
            && !element.autocomplete_attribute.has_value()
            && control.options.is_empty();
    }

    bool form_structure_left_browser_state_unchanged()
    {
        return registry().host_count() == m_form_structure_host_count_before
            && model().revision() == m_form_structure_revision_before;
    }

    void begin_form_candidate_capture(WebView::SessionTabId id)
    {
        auto* live = tab(id);
        auto const* record = model().tab(id);
        expect(live && record && record->lifecycle == WebView::TabLifecycle::Live, "form candidate capture starts from a live record"sv);
        if (!live || !record)
            return;
        m_form_candidate_finished = false;
        m_form_candidate_error = false;
        m_form_candidate_tab_id = id;
        m_form_candidate_host_count_before = registry().host_count();
        m_form_candidate_revision_before = model().revision();
        bool stale_generation_called = false;
        bool stale_generation_rejected = false;
        auto stale_generation = record->generation == NumericLimits<u64>::max() ? record->generation - 1 : record->generation + 1;
        live->view().capture_form_candidate_for_current_page(stale_generation, [&](auto result) {
            stale_generation_called = true;
            stale_generation_rejected = !result.has_value();
        });
        expect(stale_generation_called && stale_generation_rejected, "form candidate capture rejects stale host generation before dispatch"sv);
        size_t cancelled_callback_count = 0;
        bool cancelled_without_candidate = false;
        live->view().capture_form_candidate_for_current_page(record->generation, [&](auto result) {
            ++cancelled_callback_count;
            cancelled_without_candidate = !result.has_value();
        });
        live->view().cancel_form_candidate_capture();
        expect(cancelled_callback_count == 1 && cancelled_without_candidate, "explicit candidate cancellation completes once without exposing a partial candidate"sv);
        live->view().capture_form_candidate_for_current_page(record->generation, [this, id](auto result) {
            m_form_candidate_finished = true;
            if (!result.has_value()) {
                m_form_candidate_error = true;
                return;
            }
            m_form_candidate_reply = result.release_value();
        });
    }

    bool form_candidate_finished() const { return m_form_candidate_finished; }
    bool form_candidate_has_dirty_value(WebView::SessionTabId id) const
    {
        if (m_form_candidate_error || !m_form_candidate_reply.has_value() || m_form_candidate_tab_id != id
            || m_form_candidate_reply->frames.size() != 1 || m_form_candidate_reply->frames[0].controls.size() != 1) {
            std::fprintf(stderr, "[hibernation-fixture] form candidate shape: error=%u present=%u tab_match=%u frames=%zu controls=%zu\n",
                m_form_candidate_error, m_form_candidate_reply.has_value(), m_form_candidate_tab_id == id,
                m_form_candidate_reply.has_value() ? m_form_candidate_reply->frames.size() : 0,
                m_form_candidate_reply.has_value() && !m_form_candidate_reply->frames.is_empty() ? m_form_candidate_reply->frames[0].controls.size() : 0);
            std::fflush(stderr);
            return false;
        }
        auto const& control = m_form_candidate_reply->frames[0].controls[0];
        bool matches_id = control.witness.element.id_attribute == Optional<Utf16String> { "field"_utf16 };
        bool is_saved = control.disposition == Web::HTML::FormStructureObservation::StateDisposition::SavedField;
        bool has_state = control.state.has_value();
        bool has_value = has_state && control.state->value.has_value();
        size_t value_length = has_value ? control.state->value->length_in_code_units() : 0;
        bool value_is_reverted_empty = has_value && control.state->value->is_empty();
        bool matches = matches_id && is_saved && value_is_reverted_empty;
        if (!matches) {
            std::fprintf(stderr, "[hibernation-fixture] form candidate state: id_match=%u disposition=%u saved=%u has_state=%u has_value=%u value_length=%zu value_empty=%u\n",
                matches_id, to_underlying(control.disposition), is_saved, has_state, has_value, value_length, value_is_reverted_empty);
            std::fflush(stderr);
        }
        return matches;
    }

    bool form_candidate_contains_root_and_child(WebView::SessionTabId id) const
    {
        return !m_form_candidate_error && m_form_candidate_reply.has_value() && m_form_candidate_tab_id == id
            && m_form_candidate_reply->frames.size() == 2
            && m_form_candidate_reply->frames[0].identity.traversal_ordinal == 0
            && m_form_candidate_reply->frames[1].identity.traversal_ordinal == 1;
    }

    bool form_candidate_left_browser_state_unchanged()
    {
        return registry().host_count() == m_form_candidate_host_count_before
            && model().revision() == m_form_candidate_revision_before;
    }

    void begin_root_form_snapshot_candidate(WebView::SessionTabId id)
    {
        auto* live = tab(id);
        auto const* record = model().tab(id);
        expect(live && record && record->lifecycle == WebView::TabLifecycle::Live, "root snapshot adapter starts from a live record"sv);
        if (!live || !record)
            return;
        m_root_snapshot_finished = false;
        m_root_snapshot_candidate.clear();
        m_root_snapshot_tab_id = id;
        m_root_snapshot_host_count_before = registry().host_count();
        m_root_snapshot_revision_before = model().revision();
        m_root_snapshot_lifecycle_before = model().lifecycle_counts();
        live->view().capture_root_form_snapshot_candidate(record->generation, [this](auto result) {
            m_root_snapshot_finished = true;
            if (result.has_value())
                m_root_snapshot_candidate = result.release_value();
        });
    }

    bool root_form_snapshot_finished() const { return m_root_snapshot_finished; }

    bool root_form_snapshot_is_valid(WebView::SessionTabId id) const
    {
        if (!m_root_snapshot_candidate.has_value() || m_root_snapshot_tab_id != id
            || m_root_snapshot_candidate->frames.size() != 1)
            return false;
        auto const& frame = m_root_snapshot_candidate->frames[0];
        return frame.identity.frame_path.is_empty() && frame.control_roster_complete
            && frame.control_roster.size() == 1 && frame.fields.size() == 1
            && frame.control_roster[0].state_disposition == WebView::TabFormRestoreSnapshot::StateDisposition::SavedField
            && frame.fields[0].element.id_attribute == Optional<Utf16String> { "field"_utf16 }
            && frame.fields[0].value.is_empty();
    }

    bool root_form_snapshot_left_browser_state_unchanged()
    {
        auto after = model().lifecycle_counts();
        return registry().host_count() == m_root_snapshot_host_count_before
            && model().revision() == m_root_snapshot_revision_before
            && after.logical_tab_count == m_root_snapshot_lifecycle_before.logical_tab_count
            && after.dormant_tab_count == m_root_snapshot_lifecycle_before.dormant_tab_count
            && after.loading_tab_count == m_root_snapshot_lifecycle_before.loading_tab_count
            && after.live_tab_count == m_root_snapshot_lifecycle_before.live_tab_count
            && after.hibernating_tab_count == m_root_snapshot_lifecycle_before.hibernating_tab_count
            && after.hibernated_tab_count == m_root_snapshot_lifecycle_before.hibernated_tab_count
            && after.failed_tab_count == m_root_snapshot_lifecycle_before.failed_tab_count;
    }

    bool root_form_snapshot_rejected_multi_frame()
    {
        return m_root_snapshot_finished && !m_root_snapshot_candidate.has_value()
            && root_form_snapshot_left_browser_state_unchanged();
    }

    bool viewport_capture_finished() const { return m_viewport_capture_finished; }
    size_t viewport_capture_completion_count() const { return m_viewport_capture_completion_count; }
    bool viewport_capture_history_unchanged(WebView::SessionTabId id)
    {
        auto* live = tab(id);
        if (!live || !m_history_before_capture.has_value())
            return false;
        auto after = live->view().session_history_snapshot();
        auto const& before = m_history_before_capture->entries;
        if (before.size() != after.entries.size())
            return false;
        for (size_t index = 0; index < before.size(); ++index) {
            if (before[index].scroll_position_data.viewport_scroll_position != after.entries[index].scroll_position_data.viewport_scroll_position)
                return false;
        }
        return true;
    }
    bool viewport_capture_succeeded_for(WebView::SessionTabId id) const
    {
        return m_viewport_capture_tab_id == id && !m_viewport_capture_error.has_value()
            && !m_viewport_capture_states.is_empty()
            && all_of(m_viewport_capture_states, [](auto const& state) {
                   return state.navigable_id.namespace_id > 0 && state.navigable_id.local_id > 0
                       && state.document_id.namespace_id > 0 && state.document_id.local_id > 0
                       && state.entry_identity.document_state_id.namespace_id > 0 && state.entry_identity.document_state_id.local_id > 0
                       && state.page_id.value() > 0
                       && state.scroll_position_data.viewport_scroll_position.has_value();
               });
    }
    bool viewport_capture_failed() const { return m_viewport_capture_error.has_value(); }

    void expect_tab_menu_action_disabled(WebView::SessionTabId id, QString const& action_name, QString const& expected_label)
    {
        bool found = false;
        bool enabled = true;
        QString label;
        QTimer::singleShot(0, &m_window, [&] {
            auto* menu = active_menu();
            VERIFY(menu);
            auto* submenu = menu->findChild<QMenu*>("TabHibernateSubmenu");
            VERIFY(submenu);
            auto* close_menu = menu->findChild<QMenu*>("TabCloseSubmenu");
            VERIFY(close_menu);
            auto* action = find_action(*submenu, action_name);
            found = action != nullptr;
            if (action) {
                enabled = action->isEnabled();
                label = action->text();
            }
            menu->close();
        });
        m_window.show_model_item_context_menu(WebView::ModelItemId::tab(id), m_window.mapToGlobal(QPoint { 80, 80 }));
        expect(found, "disabled hibernation action exists"sv);
        expect(!enabled, "hibernation action is disabled without current capture evidence"sv);
        expect(label.contains(expected_label), "disabled hibernation action explains the unavailable evidence"sv);
    }

    bool set_site_keep_awake_from_menu(WebView::SessionTabId id, bool checked)
    {
        bool succeeded = false;
        QTimer::singleShot(0, &m_window, [&] {
            auto* menu = active_menu();
            VERIFY(menu);
            auto* submenu = menu->findChild<QMenu*>("TabHibernateSubmenu");
            VERIFY(submenu);
            auto* action = find_action(*submenu, QStringLiteral("KeepHibernationSiteAwakeAction"));
            if (action && action->isEnabled()) {
                if (action->isChecked() != checked)
                    action->trigger();
                succeeded = action->isChecked() == checked;
            }
            menu->close();
        });
        m_window.show_model_item_context_menu(WebView::ModelItemId::tab(id), m_window.mapToGlobal(QPoint { 80, 80 }));
        return succeeded;
    }

    bool private_site_preference_is_read_only(BrowserWindow& window, WebView::SessionTabId id, bool expected_checked)
    {
        bool found = false;
        bool enabled = true;
        bool checked_after_attempt = false;
        QTimer::singleShot(0, &window, [&] {
            auto* menu = active_menu();
            VERIFY(menu);
            auto* submenu = menu->findChild<QMenu*>("TabHibernateSubmenu");
            VERIFY(submenu);
            auto* action = find_action(*submenu, QStringLiteral("KeepHibernationSiteAwakeAction"));
            found = action != nullptr;
            if (action) {
                enabled = action->isEnabled();
                action->setChecked(!expected_checked);
                checked_after_attempt = action->isChecked();
            }
            menu->close();
        });
        Application::the().set_active_window(window);
        window.show_model_item_context_menu(WebView::ModelItemId::tab(id), window.mapToGlobal(QPoint { 80, 80 }));
        return found && !enabled && checked_after_attempt == expected_checked;
    }

    void run(Vector<Step> steps)
    {
        m_steps = move(steps);
        auto* timer = new QTimer(&m_window);
        timer->setInterval(20);
        QObject::connect(timer, &QTimer::timeout, &m_window, [this, timer] {
            if (m_failed) {
                timer->stop();
                return;
            }
            if (m_step_index == m_steps.size()) {
                timer->stop();
                QCoreApplication::exit(0);
                return;
            }
            auto& step = m_steps[m_step_index];
            if (step.ready && !step.ready())
                return;
            log_stage(StringView { step.name, strlen(step.name) });
            if (step.act)
                step.act();
            ++m_step_index;
        });
        auto* timeout = new QTimer(&m_window);
        timeout->setSingleShot(true);
        QObject::connect(timeout, &QTimer::timeout, &m_window, [this] {
            auto name = m_step_index < m_steps.size() ? m_steps[m_step_index].name : "done";
            warnln("BrowserWindow hibernation fixture timed out waiting for step '{}'", name);
            QCoreApplication::exit(1);
        });
        timeout->start(90000);
        timer->start();
    }

private:
    struct StorageHostSnapshot {
        WebView::SessionTabId tab_id { 0 };
        WebView::TabHost const* host { nullptr };
        WebView::ViewImplementation const* view { nullptr };
        u64 connection_incarnation { 0 };
    };

    void verify_form_capture_ticket_issuance(Tab& tab, WebView::TabModelRecord const& record)
    {
        auto initial_host_count = registry().host_count();
        UnownedViewForCaptureTest second_view(m_window.session().is_private());
        expect(&second_view.session() == &m_window.session(), "ownership regression uses a second view in the same browsing session"sv);
        second_view.set_session_tab_id(record.id);
        auto second_view_tickets = second_view.issue_form_capture_tickets_for_current_live_tab();
        bool exact_owner_rejection = second_view_tickets.is_error()
            && second_view_tickets.error().string_literal() == "Form capture ticket source is not registry-owned by this view"sv;
        expect(exact_owner_rejection, "a second view with the same session/tab IDs cannot issue tickets for another view's registry host"sv);
        bool wrong_owner_capture_called = false;
        bool wrong_owner_capture_rejected = false;
        second_view.capture_viewport_scroll_state(record.generation, 991, [&](auto result) {
            wrong_owner_capture_called = true;
            wrong_owner_capture_rejected = result.is_error();
        });
        expect(wrong_owner_capture_called && wrong_owner_capture_rejected, "a second view with the same session/tab IDs cannot start viewport capture through another view's host"sv);
        bool wrong_owner_form_capture_called = false;
        bool wrong_owner_form_capture_rejected = false;
        second_view.capture_form_structure_for_current_page(record.generation, [&](auto result) {
            wrong_owner_form_capture_called = true;
            wrong_owner_form_capture_rejected = !result.has_value();
        });
        expect(wrong_owner_form_capture_called && wrong_owner_form_capture_rejected, "a second view with the same session/tab IDs cannot issue a structural roster request through another view's host"sv);
        auto* registered_host = registry().host(record.id);
        expect(registered_host && registered_host->view_implementation() == &tab.view()
                && registered_host->view_implementation() != &second_view,
            "registered host identifies its exact owning view"sv);

        auto issued = tab.view().issue_form_capture_tickets_for_current_live_tab();
        expect(!issued.is_error(), "browser-owned form capture tickets are issued only for a live registered tab"sv);
        if (issued.is_error())
            return;

        struct ExpectedPage {
            Web::PageId page_id;
            Vector<WebView::TabFormCaptureTicket::FrameBinding> frames;
        };
        Vector<ExpectedPage> expected_pages;
        u32 traversal_ordinal = 0;
        tab.view().traversable().for_each_in_inclusive_subtree([&](auto const& navigable) {
            auto host = navigable.active_document().host();
            auto entry = navigable.active_session_history_entry();
            if (!host || !entry)
                return IterationDecision::Break;
            auto page = expected_pages.find_if([&](auto const& expected) { return expected.page_id == host->id(); });
            if (page == expected_pages.end()) {
                expected_pages.append({ .page_id = host->id(), .frames = {} });
                page = expected_pages.end() - 1;
            }
            page->frames.append({
                .navigable_id = navigable.id(),
                .document_id = navigable.active_document().id(),
                .history_entry_identity = entry->identity(),
                .document_url = navigable.active_document_url(),
                .document_origin = navigable.active_document().origin(),
                .traversal_ordinal = traversal_ordinal++,
            });
            return IterationDecision::Continue;
        });

        auto const& tickets = issued.value();
        expect(!expected_pages.is_empty() && tickets.size() == expected_pages.size(), "tickets partition canonical frame participants by actual source page"sv);
        u64 scope_nonce = 0;
        u64 operation_nonce = 0;
        size_t frame_count = 0;
        for (size_t page_index = 0; page_index < tickets.size() && page_index < expected_pages.size(); ++page_index) {
            auto const& context = tickets[page_index].claimed_context();
            expect(context.session_scope_id > 0 && context.operation_nonce > 0, "ticket scope and operation nonces are nonzero browser-issued values"sv);
            expect(context.window_id == record.window_id && context.tab_id == record.id, "ticket derives window and tab from the live model record"sv);
            expect(context.host_generation == record.generation, "ticket derives the current host generation"sv);
            expect(context.source_page_id == expected_pages[page_index].page_id, "ticket page identity comes from its canonical source page"sv);
            expect(context.frames == expected_pages[page_index].frames, "ticket carries exact canonical navigable/document/history-entry/URL/Origin identities"sv);
            if (page_index == 0) {
                scope_nonce = context.session_scope_id;
                operation_nonce = context.operation_nonce;
            } else {
                expect(context.session_scope_id == scope_nonce && context.operation_nonce == operation_nonce, "all source-page tickets share one unique capture operation"sv);
            }
            frame_count += context.frames.size();
        }
        size_t expected_frame_count = 0;
        for (auto const& page : expected_pages)
            expected_frame_count += page.frames.size();
        expect(frame_count == expected_frame_count, "issuer accounts for every canonical frame once"sv);
        auto reissued = tab.view().issue_form_capture_tickets_for_current_live_tab();
        expect(!reissued.is_error() && !reissued.value().is_empty(), "a second ticket set can be issued for the same live inventory"sv);
        if (!reissued.is_error() && !reissued.value().is_empty()) {
            auto const& next_context = reissued.value()[0].claimed_context();
            expect(next_context.session_scope_id != scope_nonce && next_context.operation_nonce != operation_nonce, "reissued ticket sets receive fresh nonreused scope and operation nonces"sv);
        }
        expect(registry().host_count() == initial_host_count && record.lifecycle == WebView::TabLifecycle::Live, "ticket issuance does not mutate lifecycle or materialize/dispose hosts"sv);
        outln("PASS: form capture tickets derive live session/window/tab, generation, source pages and ordered canonical frame identities without capturing values or changing hosts.");
    }

    BrowserWindow& m_window;
    String m_base;
    Vector<Step> m_steps;
    size_t m_step_index { 0 };
    bool m_failed { false };
    bool m_viewport_capture_finished { false };
    bool m_stale_generation_rejected { false };
    size_t m_viewport_capture_completion_count { 0 };
    bool m_form_ticket_issuance_checked { false };
    bool m_form_activity_finished { false };
    bool m_form_activity_error { false };
    WebView::SessionTabId m_form_activity_tab_id { 0 };
    size_t m_form_activity_host_count_before { 0 };
    WebView::TabLifecycleCounts m_form_activity_lifecycle_before {};
    u64 m_form_activity_revision_before { 0 };
    Optional<Web::HTML::FormStructureObservation::ActivityAggregate::Status> m_form_activity_result;
    Ladybird::TabHibernationFacts::State m_form_activity_state { Ladybird::TabHibernationFacts::State::Unknown };
    bool m_form_structure_finished { false };
    bool m_form_structure_error { false };
    WebView::SessionTabId m_form_structure_tab_id { 0 };
    size_t m_form_structure_host_count_before { 0 };
    u64 m_form_structure_revision_before { 0 };
    Optional<Web::HTML::FormStructureObservation::StructuralPageReply> m_form_structure_reply;
    bool m_form_candidate_finished { false };
    bool m_form_candidate_error { false };
    WebView::SessionTabId m_form_candidate_tab_id { 0 };
    size_t m_form_candidate_host_count_before { 0 };
    u64 m_form_candidate_revision_before { 0 };
    Optional<Web::HTML::FormStructureObservation::FormStatePageReply> m_form_candidate_reply;
    bool m_root_snapshot_finished { false };
    Optional<WebView::TabFormRestoreSnapshot> m_root_snapshot_candidate;
    WebView::SessionTabId m_root_snapshot_tab_id { 0 };
    size_t m_root_snapshot_host_count_before { 0 };
    u64 m_root_snapshot_revision_before { 0 };
    WebView::TabLifecycleCounts m_root_snapshot_lifecycle_before {};
    WebView::SessionTabId m_viewport_capture_tab_id { 0 };
    Optional<String> m_viewport_capture_error;
    Vector<WebView::ViewImplementation::CapturedViewportScrollState> m_viewport_capture_states;
    Optional<WebView::SessionHistorySnapshot> m_history_before_capture;
    Optional<WebView::StorageWriteBarrier> m_storage_drain_barrier;
    Vector<WebView::WebContentClient*> m_storage_drain_clients;
    Vector<StorageHostSnapshot> m_storage_host_snapshots;
    u64 m_storage_drain_nonce { 0 };
    u64 m_storage_drain_time { 0 };
    size_t m_storage_drain_ack_count { 0 };
    bool m_storage_drain_invalid_ack { false };
    size_t m_storage_drain_host_count_before { 0 };
    u64 m_storage_drain_revision_before { 0 };
    WebView::TabLifecycleCounts m_storage_drain_lifecycle_before {};
    Optional<MonotonicTime> m_secondary_origin_wait_started;
    bool m_secondary_origin_timed_out { false };
    WebView::SessionTabId m_handoff_tab_id { 0 };
    Optional<Web::HTML::CrossProcessId> m_handoff_operation_id;
    Optional<Web::HTML::CheckIfUnloadingIsCanceledResult> m_handoff_result;
    Optional<Web::HTML::UnloadPromptShown> m_handoff_prompt_shown;
    bool m_handoff_done { false };
    u64 m_handoff_revision_before { 0 };
    size_t m_handoff_host_count_before { 0 };
    size_t m_handoff_completion_count { 0 };
    WebView::TabLifecycleCounts m_handoff_lifecycle_before {};
};

static ErrorOr<int> run_live_consumer_fixture(Application& application, String const& base, StringView mode)
{
    WebView::Application::settings().set_restore_previous_session(true);
    if (mode == "restart"sv) {
        auto* window = application.restore_previous_session(application.configuration_for_new_window());
        VERIFY(window);
        auto native_user_agent = WebView::Application::the().user_agent_string();
        auto native_user_agent_report_title = MUST(String::formatted("hibernation-first-script-user-agent:{}", native_user_agent));
        outln("HIBERNATION_NATIVE_USER_AGENT: {}", native_user_agent);
        std::fflush(stdout);
        BrowserWindowTabTestHarness harness(*window, base);
        auto target_id = harness.tab_with_path("/hibernation-live"sv);
        VERIFY(target_id.has_value());
        auto loaded = TRY(window->session().session_store->load_hibernation_candidate(*target_id));
        VERIFY(loaded.has_value() && loaded->candidate.phase == WebView::HibernationCandidatePhase::Hibernated);
        auto expected_generation = loaded->candidate.ticket.target_generation + 1;
        VERIFY(window->session().tab_model().tab(*target_id)->lifecycle == WebView::TabLifecycle::Hibernated);
        VERIFY(!window->session().tab_host_registry().host(*target_id));
        outln("HIBERNATION_LIVE_RESTART_BEFORE_ACTIVATION: candidate remains hostless and Hibernated");
        std::fflush(stdout);

        Vector<BrowserWindowTabTestHarness::Step> steps;
        steps.append({ "restored dormant page remains unloaded until actual activation", [&] {
                          auto const* record = window->session().tab_model().tab(*target_id);
                          return record && record->lifecycle == WebView::TabLifecycle::Hibernated && !window->session().tab_host_registry().host(*target_id); }, [&] { window->activate_tab(harness.index_of(*target_id)); } });
        steps.append({ "first restored script observes the persisted v2 session value", [&] { return harness.title_is(*target_id, "hibernation-seen:v2"sv); }, [&] {
                          auto const* record = window->session().tab_model().tab(*target_id);
                          auto* host = window->session().tab_host_registry().host(*target_id);
                          harness.expect(record && record->lifecycle == WebView::TabLifecycle::Live && record->generation == expected_generation,
                              "restart wake publishes exactly the candidate target generation plus one"sv);
                          harness.expect(host != nullptr, "restart wake registers one live host only after the UI activation"sv);
                          VERIFY(host);
                          harness.tab(*target_id)->view().run_javascript("document.title = 'hibernation-first-script-user-agent:' + window.__hibernationFirstScriptUserAgent;"_string); } });
        steps.append({ "restarted first script reports native identity without a temporary override", [&] { return harness.title_starts_with(*target_id, "hibernation-first-script-user-agent:"sv); }, [&] {
                          auto* host = harness.tab(*target_id);
                          VERIFY(host);
                          auto actual_report_title = ak_string_from_qstring(host->title());
                          outln("HIBERNATION_RESTART_FIRST_SCRIPT_REPORT: {}", actual_report_title);
                          if (actual_report_title != native_user_agent_report_title) {
                              harness.expect(false, "the restarted first script reports the app's native navigator.userAgent"sv);
                              return;
                          }
                          auto& identity_service = host->view().page().client().session().identity_service();
                          harness.expect(!identity_service.tab_override(host->view().view_id()).has_value(),
                              "the temporary per-tab persona is absent after a real application restart"sv);
                          host->view().run_javascript("document.title = 'hibernation-seen:v2';"_string);
                          outln("PASS: same-profile restart restored the checkpoint lazily, discarded the temporary tab persona, and the first script reported the native User-Agent.");
                          std::fflush(stdout); } });
        harness.run(move(steps));
        return application.execute();
    }

    auto is_failure_case = mode == "commit-failure"sv;
    auto is_wake_failure_case = mode == "wake-finalize-failure"sv;
    VERIFY(mode == "cycle"sv || is_failure_case || is_wake_failure_case);
    auto& window = application.new_window({ URL::about_blank() }, application.configuration_for_new_window(), BrowserWindow::IsPopupWindow::No, WebView::IsPrivate::No);
    VERIFY(window.session_window_id().has_value());
    auto window_id = *window.session_window_id();
    auto* idle_tab = window.current_tab();
    VERIFY(idle_tab);
    auto idle_id = idle_tab->logical_tab_id();
    auto use_temporary_identity = mode == "cycle"sv;
    auto target_url = fixture_url(base, is_failure_case ? "/hibernation-failure"sv : "/hibernation-live"sv);
    auto& target_tab = window.new_tab_from_url(use_temporary_identity ? URL::about_blank() : target_url, Web::HTML::ActivateTab::No, BrowserWindow::TabLocation::end());
    auto target_id = target_tab.logical_tab_id();
    BrowserWindowTabTestHarness harness(window, base);

    constexpr auto hibernation_test_profile_id = "hibernation-tab-persona"sv;
    constexpr auto hibernation_test_user_agent = "Mozilla/5.0 (Gribble Hibernation Persona)"sv;
    if (use_temporary_identity) {
        auto& identity_service = target_tab.view().page().client().session().identity_service();
        auto configuration = identity_service.configuration();
        configuration.profiles.append({
            .id = MUST(String::from_utf8(hibernation_test_profile_id)),
            .label = "Hibernation Tab Persona Test"_string,
            .group = "Hibernation Fixture"_string,
            .badge = {},
            .mode = WebView::IdentityProfileMode::Replace,
            .user_agent = MUST(String::from_utf8(hibernation_test_user_agent)),
            .navigator = {},
            .client_hints = {},
            .compatibility_mode = {},
        });
        MUST(identity_service.replace_configuration(move(configuration), identity_service.revision()));
        MUST(identity_service.set_tab_override(target_tab.view().view_id(), WebView::IdentityOverride {
                                                                                .context_id = 0,
                                                                                .action = WebView::IdentityPolicyAction::Profile,
                                                                                .profile_id = MUST(String::from_utf8(hibernation_test_profile_id)),
                                                                            }));
        target_tab.navigate(target_url);
    }

    if (is_failure_case) {
        auto database = TRY(Database::Database::create(Application::profile().paths().data, "Sessions"sv, { .foreign_keys = Database::Database::ForeignKeys::Yes }));
        auto trigger_sql = MUST(String::formatted("CREATE TRIGGER FixtureRejectHibernationCandidate BEFORE INSERT ON TabHibernationCandidates BEGIN SELECT RAISE(ABORT, 'fixture rejects hibernation commit'); END;"));
        TRY(database->execute_raw(trigger_sql.bytes_as_string_view()));
    }

    Vector<BrowserWindowTabTestHarness::Step> steps;
    auto initial_title = is_failure_case ? "hibernation-failure-seen:MISSING"sv : "hibernation-seen:MISSING"sv;
    steps.append({ "two-tab safe loopback pages are ready", [&] { return harness.title_is(target_id, initial_title); }, [&] {
                      if (use_temporary_identity) {
                          target_tab.view().run_javascript("document.title = 'hibernation-first-script-user-agent:' + window.__hibernationFirstScriptUserAgent;"_string);
                          return;
                      }
                      target_tab.view().run_javascript(is_failure_case
                              ? "window.__fixtureTicks = 0; setInterval(() => ++window.__fixtureTicks, 20); sessionStorage.setItem('hibernation-failure-state', 'failure-v1'); document.title = 'hibernation-failure-seeded:v1';"_string
                              : "sessionStorage.setItem('hibernation-live-state', 'v1'); document.title = 'hibernation-seeded:v1';"_string); } });
    if (use_temporary_identity) {
        auto first_script_report_title = MUST(String::formatted("hibernation-first-script-user-agent:{}", hibernation_test_user_agent));
        steps.append({ "initial first script reports the temporary tab persona", [&] { return harness.title_starts_with(target_id, "hibernation-first-script-user-agent:"sv); }, [&] {
                          auto actual_report_title = ak_string_from_qstring(target_tab.title());
                          outln("HIBERNATION_INITIAL_FIRST_SCRIPT_REPORT: {}", actual_report_title);
                          if (actual_report_title != first_script_report_title) {
                              harness.expect(false, "the initial first script reports the controlled temporary tab persona"sv);
                              return;
                          }
                          target_tab.view().run_javascript("sessionStorage.setItem('hibernation-live-state', 'v1'); document.title = 'hibernation-seeded:v1';"_string);
                          outln("PASS: the initial document's first script reported the temporary tab persona before sessionStorage was seeded.");
                          std::fflush(stdout); } });
    }
    if (is_failure_case) {
        auto* original_host = window.session().tab_host_registry().host(target_id);
        auto original_generation = window.session().tab_model().tab(target_id)->generation;
        auto original_child_id = target_tab.view().page().client().child_id();
        Optional<String> original_snapshot;
        steps.append({ "failure case seeded on the original live page", [&] {
                          return harness.title_is(target_id, "hibernation-failure-seeded:v1"sv);
                      }, [&] {
                          original_snapshot = MUST(window.session().session_store->load_tab_model_snapshot(window_id));
                          auto result = window.hibernate_tab(target_id, BrowserWindow::HibernationRequest::Manual);
                          harness.expect(result == WebView::TabHibernationPolicy::Reason::TransitionPending,
                              "real BrowserWindow hibernation admitted before the database rejects its candidate insert"sv);
                      } });
        steps.append({ "database failure abort returns exact original live page", [&] {
                          auto const* record = window.session().tab_model().tab(target_id);
                          auto candidate = window.session().session_store->load_hibernation_candidate(target_id);
                          auto persisted_snapshot = window.session().session_store->load_tab_model_snapshot(window_id);
                          return record && record->lifecycle == WebView::TabLifecycle::Live && record->generation == original_generation
                              && window.session().tab_host_registry().host(target_id) == original_host
                              && WebView::Application::process_manager().find_child(original_child_id).has_value()
                              && !candidate.is_error() && !candidate.value().has_value()
                              && original_snapshot.has_value() && !persisted_snapshot.is_error() && persisted_snapshot.value() == original_snapshot
                              && window.statusBar()->currentMessage().startsWith(QStringLiteral("Tab kept awake:"));
                      }, [&] {
                          auto database = MUST(Database::Database::create(Application::profile().paths().data, "Sessions"sv, { .foreign_keys = Database::Database::ForeignKeys::Yes }));
                          MUST(database->execute_raw("DROP TRIGGER FixtureRejectHibernationCandidate;"sv));
                          target_tab.view().run_javascript("document.title = window.__fixtureTicks > 0 ? 'hibernation-failure-resumed' : 'hibernation-failure-stalled';"_string);
                      } });
        steps.append({ "failed commit resumes exact page without a candidate", [&] {
                          return harness.title_is(target_id, "hibernation-failure-resumed"sv) || harness.title_is(target_id, "hibernation-failure-stalled"sv);
                      }, [&] {
                          harness.expect(harness.title_is(target_id, "hibernation-failure-resumed"sv), "the original document's task continued after the failed durable commit"sv);
                          auto const* record = window.session().tab_model().tab(target_id);
                          harness.expect(record && record->lifecycle == WebView::TabLifecycle::Live && record->generation == original_generation,
                              "failed durable candidate commit preserves the original live generation"sv);
                          harness.expect(window.session().tab_host_registry().host(target_id) == original_host,
                              "failed durable candidate commit retains the same registered host"sv);
                          auto candidate = MUST(window.session().session_store->load_hibernation_candidate(target_id));
                          harness.expect(!candidate.has_value(), "failed candidate insertion leaves no durable hibernation row"sv);
                          outln("PASS: a real SQLite candidate-insert rejection resumed the original page and preserved its host, process, generation and candidate-store preimage.");
                          std::fflush(stdout);
                      } });
        steps.append({ "same resumed renderer admits a later serialized hibernation", [&] {
                          return harness.title_is(target_id, "hibernation-failure-resumed"sv);
                      }, [&] {
                          auto result = window.hibernate_tab(target_id, BrowserWindow::HibernationRequest::Manual);
                          harness.expect(result == WebView::TabHibernationPolicy::Reason::TransitionPending,
                              "a later hibernation is admitted on the same source host after exact abort/resume proof"sv);
                      } });
        Optional<WebView::HibernationCandidateLoad> retry_candidate;
        steps.append({ "retry candidate commits and removes the same source host", [&] {
                          auto loaded = window.session().session_store->load_hibernation_candidate(target_id);
                          if (loaded.is_error() || !loaded.value().has_value())
                              return false;
                          auto const& candidate = loaded.value()->candidate;
                          auto const* record = window.session().tab_model().tab(target_id);
                          if (candidate.phase != WebView::HibernationCandidatePhase::Hibernated || !record
                              || record->lifecycle != WebView::TabLifecycle::Hibernated || record->generation != candidate.ticket.target_generation
                              || window.session().tab_host_registry().host(target_id)
                              || WebView::Application::process_manager().find_child(original_child_id).has_value())
                              return false;
                          retry_candidate = loaded.release_value().release_value();
                          return true;
                      }, [&] {
                          window.activate_tab(harness.index_of(target_id));
                      } });
        steps.append({ "retry wake restores storage on the same renderer connection", [&] {
                          return harness.title_is(target_id, "hibernation-failure-seen:failure-v1"sv);
                      }, [&] {
                          auto const* record = window.session().tab_model().tab(target_id);
                          harness.expect(retry_candidate.has_value() && record && record->lifecycle == WebView::TabLifecycle::Live
                                  && record->generation == retry_candidate->candidate.ticket.target_generation + 1,
                              "same-connection retry publishes only the next durable live generation"sv);
                          harness.expect(target_tab.view().page().client().child_id() != original_child_id,
                              "successful wake adopts the replacement renderer after the retry"sv);
                          outln("PASS: an exact failed-commit abort rearmed the same renderer for a later hibernation, and actual wake restored failure-v1.");
                          std::fflush(stdout);
                      } });
        harness.run(move(steps));
        return application.execute();
    }

    if (is_wake_failure_case) {
        Optional<WebView::HibernationCandidateLoad> candidate_before_wake;
        bool observed_wake_operation = false;
        auto status_before_wake = QString {};
        Vector<BrowserWindowTabTestHarness::Step> wake_failure_steps;
        wake_failure_steps.append({ "safe page first script ran before v1 was seeded", [&] { return harness.title_is(target_id, "hibernation-seen:MISSING"sv); }, [&] {
                                        harness.tab(target_id)->view().run_javascript("sessionStorage.setItem('hibernation-live-state', 'v1'); document.title = 'hibernation-seeded:v1';"_string);
                                    } });
        wake_failure_steps.append({ "v1 durable hibernation finalized before injected wake failure", [&] { return harness.title_is(target_id, "hibernation-seeded:v1"sv); }, [&] {
                                        window.activate_tab(harness.index_of(idle_id));
                                        auto result = window.hibernate_tab(target_id, BrowserWindow::HibernationRequest::Manual);
                                        harness.expect(result == WebView::TabHibernationPolicy::Reason::TransitionPending, "actual BrowserWindow admitted source hibernation before the wake-failure test"sv);
                                    } });
        wake_failure_steps.append({ "hibernated v1 candidate ready for exact wake failure", [&] {
                                        auto loaded = window.session().session_store->load_hibernation_candidate(target_id);
                                        if (loaded.is_error() || !loaded.value().has_value())
                                            return false;
                                        auto const& row = loaded.value()->candidate;
                                        auto const* record = window.session().tab_model().tab(target_id);
                                        if (row.phase != WebView::HibernationCandidatePhase::Hibernated || !record
                                            || record->lifecycle != WebView::TabLifecycle::Hibernated || record->generation != row.ticket.target_generation
                                            || window.session().tab_host_registry().host(target_id)
                                            || WebView::Application::process_manager().find_child(row.ticket.source_process.birth.child_id).has_value())
                                            return false;
                                        candidate_before_wake = loaded.release_value().release_value();
                                        return true;
                                    }, [&] {
                                        auto database = MUST(Database::Database::create(Application::profile().paths().data, "Sessions"sv, { .foreign_keys = Database::Database::ForeignKeys::Yes }));
                                        auto trigger_sql = MUST(String::formatted("CREATE TRIGGER FixtureRejectWakeFinalize BEFORE UPDATE OF phase ON TabHibernationCandidates WHEN NEW.phase = 3 BEGIN SELECT RAISE(ABORT, 'fixture rejects wake finalization'); END;"));
                                        MUST(database->execute_raw(trigger_sql.bytes_as_string_view()));
                                        status_before_wake = window.statusBar()->currentMessage();
                                        window.activate_tab(harness.index_of(target_id));
                                    } });
        wake_failure_steps.append({ "failed wake rolls back to same Hibernated candidate without author load", [&] {
                                        auto& coordinator = WebView::Application::the().hibernation_coordinator();
                                        if (coordinator.has_active_wake()) {
                                            observed_wake_operation = true;
                                            return false;
                                        }
                                        if (!observed_wake_operation || window.statusBar()->currentMessage().isEmpty()
                                            || window.statusBar()->currentMessage() == status_before_wake)
                                            return false;
                                        auto loaded = window.session().session_store->load_hibernation_candidate(target_id);
                                        auto const* record = window.session().tab_model().tab(target_id);
                                        return !loaded.is_error() && loaded.value().has_value() && candidate_before_wake.has_value()
                                            && loaded.value()->candidate.ticket == candidate_before_wake->candidate.ticket
                                            && loaded.value()->candidate.phase == WebView::HibernationCandidatePhase::Hibernated
                                            && record && record->lifecycle == WebView::TabLifecycle::Hibernated
                                            && record->generation == candidate_before_wake->candidate.ticket.target_generation
                                            && !window.session().tab_host_registry().host(target_id)
                                            && window.session().tab_model().active_tab(window_id) == Optional<WebView::SessionTabId> { idle_id };
                                    }, [&] {
                                        harness.expect(!harness.title_is(target_id, "hibernation-seen:v1"sv), "rejected wake did not run target author script before durable finalization"sv);
                                        auto database = MUST(Database::Database::create(Application::profile().paths().data, "Sessions"sv, { .foreign_keys = Database::Database::ForeignKeys::Yes }));
                                        MUST(database->execute_raw("DROP TRIGGER FixtureRejectWakeFinalize;"sv));
                                        window.activate_tab(harness.index_of(target_id));
                                    } });
        wake_failure_steps.append({ "retry after trigger removal runs first script with retained v1", [&] { return harness.title_is(target_id, "hibernation-seen:v1"sv); }, [&] {
                                        auto const* record = window.session().tab_model().tab(target_id);
                                        harness.expect(record && record->lifecycle == WebView::TabLifecycle::Live
                                                && record->generation == candidate_before_wake->candidate.ticket.target_generation + 1,
                                            "successful wake retry publishes only the next durable generation"sv);
                                        outln("PASS: a real wake-finalization SQLite rejection kept the tab Hibernated and hostless without author execution; after removing the trigger, actual activation retried and its first script read v1.");
                                        std::fflush(stdout);
                                    } });
        harness.run(move(wake_failure_steps));
        return application.execute();
    }

    Optional<WebView::HibernationCandidateLoad> first_candidate;
    steps.append({ "v1 seeded by page script", [&] { return harness.title_is(target_id, "hibernation-seeded:v1"sv); }, [&] {
                      window.activate_tab(harness.index_of(idle_id));
                      auto reason = window.hibernate_tab(target_id, BrowserWindow::HibernationRequest::Manual);
                      harness.expect(reason == WebView::TabHibernationPolicy::Reason::TransitionPending, "first real BrowserWindow hibernation request was admitted"sv);
                  } });
    steps.append({ "first hibernation finalized with source gone", [&] {
                      auto candidate = window.session().session_store->load_hibernation_candidate(target_id);
                      if (candidate.is_error() || !candidate.value().has_value())
                          return false;
                      auto const& row = candidate.value()->candidate;
                      auto const* record = window.session().tab_model().tab(target_id);
                      if (row.phase != WebView::HibernationCandidatePhase::Hibernated || !record
                          || record->lifecycle != WebView::TabLifecycle::Hibernated || record->generation != row.ticket.target_generation
                          || window.session().tab_host_registry().host(target_id) || !window.session().tab_host_registry().host(idle_id)
                          || WebView::Application::process_manager().find_child(row.ticket.source_process.birth.child_id).has_value())
                          return false;
                      first_candidate = candidate.release_value().release_value();
                      return true;
                  }, [&] {
                      auto expected_generation = first_candidate->candidate.ticket.target_generation + 1;
                      window.activate_tab(harness.index_of(target_id));
                      (void)expected_generation;
                  } });
    steps.append({ "first wake script observes v1", [&] { return harness.title_is(target_id, "hibernation-seen:v1"sv); }, [&] {
                      auto const* record = window.session().tab_model().tab(target_id);
                      harness.expect(record && record->lifecycle == WebView::TabLifecycle::Live
                              && record->generation == first_candidate->candidate.ticket.target_generation + 1,
                          "first real UI wake restores the exact next host generation"sv);
                      if (use_temporary_identity) {
                          harness.tab(target_id)->view().run_javascript("document.title = 'hibernation-first-script-user-agent:' + window.__hibernationFirstScriptUserAgent;"_string);
                          return;
                      }
                      harness.tab(target_id)->view().run_javascript("sessionStorage.setItem('hibernation-live-state', 'v2'); document.title = 'hibernation-seeded:v2';"_string); } });
    if (use_temporary_identity) {
        auto wake_first_script_report_title = MUST(String::formatted("hibernation-first-script-user-agent:{}", hibernation_test_user_agent));
        steps.append({ "wake first script keeps the temporary tab persona", [&] { return harness.title_starts_with(target_id, "hibernation-first-script-user-agent:"sv); }, [&] {
                          auto* live_tab = harness.tab(target_id);
                          VERIFY(live_tab);
                          auto actual_report_title = ak_string_from_qstring(live_tab->title());
                          outln("HIBERNATION_WAKE_FIRST_SCRIPT_REPORT: {}", actual_report_title);
                          if (actual_report_title != wake_first_script_report_title) {
                              harness.expect(false, "the first wake script reports the controlled temporary tab persona"sv);
                              return;
                          }
                          harness.tab(target_id)->view().run_javascript("sessionStorage.setItem('hibernation-live-state', 'v2'); document.title = 'hibernation-seeded:v2';"_string);
                          outln("PASS: the first wake script reported the temporary tab persona before the v2 sessionStorage update.");
                          std::fflush(stdout); } });
    }
    steps.append({ "v2 saved before second discard", [&] { return harness.title_is(target_id, "hibernation-seeded:v2"sv); }, [&] {
                      window.activate_tab(harness.index_of(idle_id));
                      auto result = window.hibernate_tab(target_id, BrowserWindow::HibernationRequest::Manual);
                      if (result != WebView::TabHibernationPolicy::Reason::TransitionPending) {
                          auto* tab = harness.tab(target_id);
                          bool owner_present = false;
                          bool owner_has_response = false;
                          bool owner_request_matches = false;
                          u64 owner_request_id = 0;
                          size_t group_size = 0;
                          bool document_complete = false;
                          bool unsafe_activity = false;
                          u64 actual_client_id = 0;
                          u64 actual_page_id = 0;
                          if (tab && tab->view().has_traversable()) {
                              auto& view = tab->view();
                              auto& traversable = view.traversable();
                              unsafe_activity = traversable.has_hibernation_unsafe_activity();
                              actual_client_id = view.page().client().child_id();
                              actual_page_id = view.page().id().value();
                              auto root = traversable.find(traversable.id());
                              if (root.has_value()) {
                                  document_complete = root->active_document().is_completely_loaded();
                                  if (auto group = root->active_browsing_context().group())
                                      group_size = group->browsing_context_set().size();
                                  auto owner = root->active_document().browser_owned_navigation();
                                  owner_present = owner;
                                  if (owner) {
                                      owner_has_response = owner->has_owned_response();
                                      owner_request_id = owner->original_request_id().value_or(0);
                                      owner_request_matches = owner->request_data().url == root->active_document_url();
                                  }
                              }
                          }
                          auto stored = window.session().session_store->load_hibernation_candidate(target_id);
                          if (stored.is_error()) {
                              outln("HIBERNATION-SECOND-DIAGNOSTIC candidate_load=error");
                          } else if (!stored.value().has_value()) {
                              outln("HIBERNATION-SECOND-DIAGNOSTIC candidate=absent");
                          } else {
                              auto const& candidate = stored.value()->candidate;
                              outln("HIBERNATION-SECOND-DIAGNOSTIC candidate_phase={} source_generation={} target_generation={} wake_target_generation={} wake_owner_child={} wake_page={} actual_client_child={} actual_page={} ",
                                  to_underlying(candidate.phase), candidate.ticket.source_generation, candidate.ticket.target_generation,
                                  candidate.wake_target_generation.value_or(0), candidate.wake_process.has_value() ? candidate.wake_process->birth.child_id : 0,
                                  candidate.wake_page_id.value_or(0), actual_client_id, actual_page_id);
                          }
                          auto eligibility = window.hibernation_eligibility(target_id, BrowserWindow::HibernationRequest::Manual);
                          auto* target_tab = harness.tab(target_id);
                          outln("HIBERNATION-SECOND-DIAGNOSTIC request_reason={} request_description='{}' eligibility_reason={} eligibility_description='{}' loading={} complete={} coordinator_supported={} sticky_unsafe={} group_size={} owner_present={} owner_response={} owner_request={} owner_url_matches={} client_child={} page={}",
                              to_underlying(result), WebView::TabHibernationPolicy::reason_description(result),
                              to_underlying(eligibility), WebView::TabHibernationPolicy::reason_description(eligibility),
                              target_tab && target_tab->is_loading(), document_complete,
                              tab && WebView::Application::the().hibernation_coordinator().source_is_supported_for_hibernation(tab->view()),
                              unsafe_activity, group_size, owner_present, owner_has_response, owner_request_id,
                              owner_request_matches, actual_client_id, actual_page_id);
                      }
                      harness.expect(result == WebView::TabHibernationPolicy::Reason::TransitionPending, "second real BrowserWindow hibernation request was admitted"sv); } });
    steps.append({ "second hibernation finalized for process restart", [&] {
                      auto candidate = window.session().session_store->load_hibernation_candidate(target_id);
                      if (candidate.is_error() || !candidate.value().has_value())
                          return false;
                      auto const& row = candidate.value()->candidate;
                      auto const* record = window.session().tab_model().tab(target_id);
                      return row.phase == WebView::HibernationCandidatePhase::Hibernated && record
                          && record->lifecycle == WebView::TabLifecycle::Hibernated && record->generation == row.ticket.target_generation
                          && !window.session().tab_host_registry().host(target_id)
                          && window.session().tab_host_registry().host(idle_id)
                          && !WebView::Application::process_manager().find_child(row.ticket.source_process.birth.child_id).has_value();
                  }, [&] {
                      auto candidate = MUST(window.session().session_store->load_hibernation_candidate(target_id));
                      harness.expect(candidate.has_value() && candidate->candidate.session_storage.payload.size() > 0,
                          "second durable checkpoint retains the updated v2 sessionStorage payload"sv);
                      outln("PASS: real hibernate/wake preserved v1 before the first wake script, then durably checkpointed v2 for restart.");
                      std::fflush(stdout);
                  } });
    harness.run(move(steps));
    return application.execute();
}

}

ErrorOr<int> ladybird_main(Main::Arguments arguments)
{
    QCoreApplication::setAttribute(Qt::AA_DontCreateNativeWidgetSiblings);
    auto application = TRY(Ladybird::Application::create(arguments));
    if (application->should_exit_after_profile_coordination())
        return Error::from_string_literal("Browser profile unexpectedly coordinated to another process");

    auto base = ak_string_from_qstring(qEnvironmentVariable("LADYBIRD_HIBERNATION_BASE_URL"));
    if (!base.starts_with_bytes("http://127.0.0.1:"sv))
        return Error::from_string_literal("Hibernation fixture requires a loopback base URL");
    auto secondary_base = ak_string_from_qstring(qEnvironmentVariable("LADYBIRD_HIBERNATION_SECONDARY_BASE_URL"));
    if (!secondary_base.starts_with_bytes("http://localhost:"sv))
        return Error::from_string_literal("Storage barrier fixture requires a distinct localhost loopback origin");

    Ladybird::ChromeStyle::install_application_style();
    Ladybird::SystemAppearance::the().apply_interface_theme(Ladybird::Application::settings().appearance().interface_theme);

    auto live_consumer_mode = ak_string_from_qstring(qEnvironmentVariable("LADYBIRD_HIBERNATION_LIVE_CONSUMER_MODE"));
    if (!live_consumer_mode.is_empty())
        return Ladybird::run_live_consumer_fixture(*application, base, live_consumer_mode);

    Vector<URL::URL> initial_urls;
    bool expect_transient_fallback_warning = qEnvironmentVariableIsSet("LADYBIRD_HIBERNATION_EXPECT_TRANSIENT_FALLBACK");
    bool expect_pending_journal_fallback = qEnvironmentVariableIsSet("LADYBIRD_HIBERNATION_EXPECT_PENDING_FALLBACK");
    bool expect_clear_failure = qEnvironmentVariableIsSet("LADYBIRD_HIBERNATION_EXPECT_CLEAR_FAILURE");
    initial_urls.append(expect_clear_failure ? Ladybird::fixture_url(base, "/clear"sv) : expect_transient_fallback_warning ? URL::about_blank() : Ladybird::fixture_url(base, "/a"sv));
    auto& window = application->new_window(initial_urls, {}, Ladybird::BrowserWindow::IsPopupWindow::No, WebView::IsPrivate::No, nullptr, {}, Ladybird::ShowWindow::Yes);

    if (expect_transient_fallback_warning) {
        VERIFY(application->session_store_fallback_due_to_error());
        VERIFY(window.statusBar()->currentMessage() == QStringLiteral("Session saving is unavailable for this run. Tabs may not be restored next time."));

        auto& private_window = application->new_window({ URL::about_blank() }, {}, Ladybird::BrowserWindow::IsPopupWindow::No, WebView::IsPrivate::Yes, nullptr, {}, Ladybird::ShowWindow::Yes);
        VERIFY(private_window.statusBar()->currentMessage().isEmpty());
        auto& second_regular_window = application->new_window({ URL::about_blank() }, {}, Ladybird::BrowserWindow::IsPopupWindow::No, WebView::IsPrivate::No, nullptr, {}, Ladybird::ShowWindow::Yes);
        VERIFY(second_regular_window.statusBar()->currentMessage().isEmpty());

        if (expect_clear_failure) {
            auto* data_tab = window.current_tab();
            VERIFY(data_tab);
            auto data_tab_id = data_tab->logical_tab_id();
            auto settings_url = URL::Parser::basic_parse("about:settings#clearBrowsingData"sv);
            VERIFY(settings_url.has_value());
            auto& settings_tab = second_regular_window.new_tab_from_url(settings_url.release_value(), Web::HTML::ActivateTab::Yes, Ladybird::BrowserWindow::TabLocation::end());
            auto settings_tab_id = settings_tab.logical_tab_id();
            Ladybird::BrowserWindowTabTestHarness data_harness(window, base);
            Ladybird::BrowserWindowTabTestHarness settings_harness(second_regular_window, base);
            using Step = Ladybird::BrowserWindowTabTestHarness::Step;
            Vector<Step> clear_steps;
            clear_steps.append({ "loopback clear test page is loaded", [&] { return data_tab->is_loaded() && !data_tab->is_loading(); }, [&] {
                                    data_tab->view().run_javascript(R"JS(
                                        sessionStorage.setItem('clear-failure-session', 'preserved');
                                        localStorage.setItem('clear-failure-local', 'preserved');
                                        document.cookie = 'clear-failure-cookie=preserved; path=/; SameSite=Lax';
                                        window.clearFailureNoReload = 'same-document';
                                        document.title = 'Clear site data seeded';
                                    )JS"_string); } });
            clear_steps.append({ "clear test page seeded and settings tab loaded", [&] {
                                    return data_harness.title_is(data_tab_id, "Clear site data seeded"sv)
                                        && settings_tab.is_loaded() && !settings_tab.is_loading();
                                }, [&] {
                                    settings_tab.view().run_javascript(R"JS(
                                        (() => {
                                            const deadline = Date.now() + 15000;
                                            function check() {
                                                const dialog = document.querySelector('#browsing-data-settings-dialog');
                                                if (dialog?.open && document.querySelector('#clear-browsing-data-remove-data') && document.querySelector('#clear-browsing-data-site-data')) {
                                                    document.title = 'Clear dialog ready';
                                                    return;
                                                }
                                                if (Date.now() >= deadline) {
                                                    document.title = 'Clear dialog readiness timed out';
                                                    return;
                                                }
                                                setTimeout(check, 25);
                                            }
                                            check();
                                        })();
                                    )JS"_string); } });
            clear_steps.append({ "real settings clear dialog is ready", [&] {
                                    return settings_harness.title_is(settings_tab_id, "Clear dialog ready"sv)
                                        || settings_harness.title_is(settings_tab_id, "Clear dialog readiness timed out"sv);
                                }, [&] {
                                    data_harness.expect(settings_harness.title_is(settings_tab_id, "Clear dialog ready"sv), "the actual clear-data settings dialog opens in the regular GUI fallback session"sv);
                                    settings_tab.view().run_javascript(R"JS(
                                        (() => {
                                            const dialog = document.querySelector('#browsing-data-settings-dialog');
                                            const button = document.querySelector('#clear-browsing-data-remove-data');
                                            const status = document.querySelector('#clear-browsing-data-status');
                                            for (const id of ['clear-browsing-data-cached-files', 'clear-browsing-data-history', 'clear-browsing-data-download-history'])
                                                document.querySelector(`#${id}`).checked = false;
                                            document.querySelector('#clear-browsing-data-site-data').checked = true;
                                            let attempts = 0;
                                            let flow_done = false;
                                            let pending_guard_is_valid = false;
                                            const cleanup = () => document.removeEventListener('WebUIMessage', receive);
                                            const receive = event => {
                                                if (event.detail.name === 'clearedBrowsingData') {
                                                    flow_done = true;
                                                    cleanup();
                                                    document.title = 'Clear unexpectedly succeeded';
                                                    return;
                                                }
                                                if (event.detail.name !== 'clearBrowsingDataFailed')
                                                    return;
                                                attempts++;
                                                const failure_ui_is_valid = dialog.open && !button.disabled && !status.hidden
                                                    && status.textContent.includes('could not all be cleared') && status.textContent.toLowerCase().includes('retry');
                                                if (!pending_guard_is_valid || !failure_ui_is_valid) {
                                                    flow_done = true;
                                                    cleanup();
                                                    document.title = 'Clear failure UI invalid';
                                                    return;
                                                }
                                                if (attempts === 1) {
                                                    document.title = 'Clear failure visible, retrying';
                                                    setTimeout(() => {
                                                        if (!dialog.open || button.disabled) {
                                                            flow_done = true;
                                                            cleanup();
                                                            document.title = 'Clear retry unavailable';
                                                            return;
                                                        }
                                                        const cached_files = document.querySelector('#clear-browsing-data-cached-files');
                                                        cached_files.checked = false;
                                                        cached_files.dispatchEvent(new Event('change', { bubbles: true }));
                                                        button.click();
                                                    }, 50);
                                                } else {
                                                    flow_done = true;
                                                    cleanup();
                                                    document.title = attempts === 2 ? 'Clear failed twice, retry visible' : 'Clear failure count invalid';
                                                }
                                            };
                                            document.addEventListener('WebUIMessage', receive);
                                            button.click();
                                            pending_guard_is_valid = dialog.open && button.disabled && status.textContent.includes('Removing');
                                            const cached_files = document.querySelector('#clear-browsing-data-cached-files');
                                            cached_files.checked = true;
                                            cached_files.dispatchEvent(new Event('change', { bubbles: true }));
                                            pending_guard_is_valid = pending_guard_is_valid && button.disabled;
                                            if (!pending_guard_is_valid) {
                                                cleanup();
                                                document.title = 'Clear pending guard invalid';
                                                return;
                                            }
                                            setTimeout(() => {
                                                if (!flow_done) {
                                                    cleanup();
                                                    document.title = 'Clear failure timed out';
                                                }
                                            }, 20000);
                                        })();
                                    )JS"_string); } });
            clear_steps.append({ "actual rejected clear and retry remain visible", [&] {
                                    for (auto title : { "Clear failed twice, retry visible"sv, "Clear unexpectedly succeeded"sv, "Clear failure UI invalid"sv,
                                             "Clear retry unavailable"sv, "Clear failure count invalid"sv, "Clear pending guard invalid"sv, "Clear failure timed out"sv }) {
                                        if (settings_harness.title_is(settings_tab_id, title))
                                            return true;
                                    }
                                    return false;
                                }, [&] {
                                    data_harness.expect(settings_harness.title_is(settings_tab_id, "Clear failed twice, retry visible"sv), "actual clear rejection remains visible with an open dialog, retry enabled, and pending checkbox guard"sv);
                                    data_tab->view().run_javascript(R"JS(
                                        const preserved = sessionStorage.getItem('clear-failure-session') === 'preserved'
                                            && localStorage.getItem('clear-failure-local') === 'preserved'
                                            && document.cookie === 'clear-failure-cookie=preserved'
                                            && window.clearFailureNoReload === 'same-document';
                                        document.title = preserved ? 'Clear site data preserved' : 'Clear site data changed';
                                    )JS"_string); } });
            clear_steps.append({ "site data remains in the existing page", [&] {
                                    return data_harness.title_is(data_tab_id, "Clear site data preserved"sv)
                                        || data_harness.title_is(data_tab_id, "Clear site data changed"sv);
                                }, [&] {
                                    data_harness.expect(data_harness.title_is(data_tab_id, "Clear site data preserved"sv), "failed site-data clearing leaves the original live page, storage values, cookie, and no-reload sentinel intact"sv);
                                    outln("PASS: regular Qt transient fallback rejects site-data clear through the real settings UI, preserves live storage, and keeps one retry available.");
                                    std::fflush(stdout); } });
            data_harness.run(move(clear_steps));
            return application->execute();
        } else if (expect_pending_journal_fallback) {
            Ladybird::BrowserWindowTabTestHarness fallback_harness(window, base);
            VERIFY(fallback_harness.transient_session_accepts_snapshot_write());
            outln("PASS: a pending Sessions journal rejected persistent restore, showed the warning, preserved private/later-window warning behavior, and accepted a transient-only tab/snapshot write.");
        } else {
            outln("PASS: a temporary profile with an unsupported Sessions schema shows one persistent, path-free warning on the first regular window; private and later windows do not repeat it.");
        }
        std::fflush(stdout);
        return 0;
    }

    Ladybird::BrowserWindowTabTestHarness harness(window, base);
    Ladybird::CountingTabSettingsObserver settings_observer;
    auto* startup_tab = window.current_tab();
    VERIFY(startup_tab);
    WebView::SessionTabId a = startup_tab->logical_tab_id();
    auto initial_about_blank_observation = startup_tab->view().traversable().begin_handoff_mutation_observation();
    WebView::SessionTabId storage_client_b_tab = 0;
    WebView::SessionTabId b = 0;
    WebView::SessionTabId form = 0;
    WebView::SessionTabId unload = 0;
    size_t hosts_before_hibernate = 0;
    Ladybird::BrowserWindow* private_window = nullptr;
    WebView::SessionTabId private_a = 0;
    WebView::SessionTabId private_b = 0;
    Optional<MonotonicTime> private_pages_wait_started;
    Optional<WebView::CanonicalTraversable::HandoffMutationObservation> same_frame_observation;
    Optional<WebView::CanonicalTraversable::HandoffMutationObservation> unrelated_tab_observation;
    Optional<WebView::CanonicalTraversable::HandoffMutationObservation> removal_observation;
    Optional<WebView::CanonicalTraversable::HandoffMutationObservation> remote_frame_observation;
    Optional<WebView::CanonicalTraversable::HandoffMutationObservation> navigation_observation;
    size_t observation_hosts_before = 0;
    size_t observation_live_tabs_before = 0;
    bool handoff_disconnect_target_isolated = false;

    using Step = Ladybird::BrowserWindowTabTestHarness::Step;
    Vector<Step> steps;
    Optional<Web::HTML::CrossProcessId> operation_canceled_by_close_preflight;
    steps.append({ "first page loaded", [&] {
                      auto* current = window.current_tab();
                      if (!current || current->logical_tab_id() != a)
                          return false;
                      return harness.tab_shows(a, "/a"sv, "Page A"sv); },
        [&] {
            harness.expect(!harness.traversable(a).is_handoff_mutation_observation_current(initial_about_blank_observation), "the first browser navigation invalidates an observation captured during top-level startup"sv);
            auto initial_observation = harness.traversable(a).begin_handoff_mutation_observation();
            harness.expect(harness.traversable(a).is_handoff_mutation_observation_current(initial_observation), "the real BrowserWindow startup path survives ownerless initial about:blank activation and begins with a current observation"sv);
            harness.tab(a)->view().run_javascript("localStorage.setItem('barrier-set', 'set-value'); document.title = 'Storage set sent';"_string);
        } });
    steps.append({ "storage set message dispatched", [&] { return harness.tab_shows(a, "/a"sv, "Storage set sent"sv); },
        [&] {
            auto& client = harness.tab(a)->view().page().client();
            harness.begin_storage_write_drain({ &client }, 0x53544f5241474501ull);
        } });
    steps.append({ "storage set marker acknowledged", [&] { return harness.storage_write_drain_terminal(); },
        [&] {
            auto storage_key = Ladybird::fixture_url(base, "/a"sv).origin().serialize();
            harness.expect(harness.storage_write_drain_is_exact_for(1), "the set operation's connection acknowledged exactly once"sv);
            harness.expect(harness.storage_write_drain_left_browser_state_unchanged(), "storage set marker changes no host, lifecycle, or model revision"sv);
            harness.expect(harness.local_storage_matches(storage_key, "barrier-set"sv, "set-value"sv, true), "the actual set IPC reached the browser jar before its marker"sv);
            harness.clear_storage_write_drain_callbacks();
            harness.tab(a)->view().run_javascript("localStorage.removeItem('barrier-set'); document.title = 'Storage remove sent';"_string);
        } });
    steps.append({ "storage remove message dispatched", [&] { return harness.tab_shows(a, "/a"sv, "Storage remove sent"sv); },
        [&] {
            auto& client = harness.tab(a)->view().page().client();
            harness.begin_storage_write_drain({ &client }, 0x53544f5241474502ull);
        } });
    steps.append({ "storage remove marker acknowledged", [&] { return harness.storage_write_drain_terminal(); },
        [&] {
            auto storage_key = Ladybird::fixture_url(base, "/a"sv).origin().serialize();
            harness.expect(harness.storage_write_drain_is_exact_for(1), "the remove operation's connection acknowledged exactly once"sv);
            harness.expect(harness.storage_write_drain_left_browser_state_unchanged(), "storage remove marker changes no host, lifecycle, or model revision"sv);
            harness.expect(harness.local_storage_matches(storage_key, "barrier-set"sv, ""sv, false), "the actual remove IPC reached the browser jar before its marker"sv);
            harness.clear_storage_write_drain_callbacks();
            harness.tab(a)->view().run_javascript("localStorage.setItem('barrier-clear', 'clear-value'); document.title = 'Storage clear seed sent';"_string);
        } });
    steps.append({ "storage clear seed dispatched", [&] { return harness.tab_shows(a, "/a"sv, "Storage clear seed sent"sv); },
        [&] {
            auto& client = harness.tab(a)->view().page().client();
            harness.begin_storage_write_drain({ &client }, 0x53544f5241474503ull);
        } });
    steps.append({ "storage clear seed marker acknowledged", [&] { return harness.storage_write_drain_terminal(); },
        [&] {
            auto storage_key = Ladybird::fixture_url(base, "/a"sv).origin().serialize();
            harness.expect(harness.storage_write_drain_is_exact_for(1), "the clear-seed operation's connection acknowledged exactly once"sv);
            harness.expect(harness.storage_write_drain_left_browser_state_unchanged(), "storage clear seed marker changes no host, lifecycle, or model revision"sv);
            harness.expect(harness.local_storage_matches(storage_key, "barrier-clear"sv, "clear-value"sv, true), "the seed set reached the browser jar before clear"sv);
            harness.clear_storage_write_drain_callbacks();
            harness.tab(a)->view().run_javascript("localStorage.clear(); document.title = 'Storage clear sent';"_string);
        } });
    steps.append({ "storage clear message dispatched", [&] { return harness.tab_shows(a, "/a"sv, "Storage clear sent"sv); },
        [&] {
            auto& client = harness.tab(a)->view().page().client();
            harness.begin_storage_write_drain({ &client }, 0x53544f5241474504ull);
        } });
    steps.append({ "storage clear marker acknowledged", [&] { return harness.storage_write_drain_terminal(); },
        [&] {
            auto storage_key = Ladybird::fixture_url(base, "/a"sv).origin().serialize();
            harness.expect(harness.storage_write_drain_is_exact_for(1), "the clear operation's connection acknowledged exactly once"sv);
            harness.expect(harness.storage_write_drain_left_browser_state_unchanged(), "storage clear marker changes no host, lifecycle, or model revision"sv);
            harness.expect(harness.local_storage_matches(storage_key, "barrier-clear"sv, ""sv, false), "the actual clear IPC reached the browser jar before its marker"sv);
            harness.clear_storage_write_drain_callbacks();
            outln("PASS: actual localStorage set/remove/clear messages reached the browser storage jar before their same-connection markers; this is not a durability or stopped-document proof.");
            storage_client_b_tab = window.new_tab_from_url(Ladybird::fixture_url(secondary_base, "/client-b"sv), Web::HTML::ActivateTab::No, Ladybird::BrowserWindow::TabLocation::end()).logical_tab_id();
        } });
    steps.append({ "secondary-origin storage client loaded", [&] { return harness.secondary_origin_page_ready(storage_client_b_tab, secondary_base); },
        [&] {
            if (harness.secondary_origin_timed_out()) {
                harness.expect(false, "secondary-origin page did not reach loaded/title-ready state"sv);
                return;
            }
            auto& client_a = harness.tab(a)->view().page().client();
            auto& client_b = harness.tab(storage_client_b_tab)->view().page().client();
            if (client_a.connection_incarnation() == client_b.connection_incarnation()) {
                outln("SKIP: two-client storage marker isolation was not exercised because the pages share one WebContent connection.");
                return;
            }
            harness.tab(a)->view().run_javascript("localStorage.setItem('barrier-client-a', 'a-value'); document.title = 'Client A writes sent';"_string);
            harness.tab(storage_client_b_tab)->view().run_javascript("localStorage.setItem('barrier-client-b', 'b-value'); document.title = 'Client B writes sent';"_string);
        } });
    steps.append({ "distinct storage client writes dispatched", [&] {
                      auto* tab_a = harness.tab(a);
                      auto* tab_b = harness.tab(storage_client_b_tab);
                      if (!tab_a || !tab_b)
                          return false;
                      auto const& client_a = tab_a->view().page().client();
                      auto const& client_b = tab_b->view().page().client();
                      return client_a.connection_incarnation() == client_b.connection_incarnation()
                          || (ak_string_from_qstring(tab_a->title()) == "Client A writes sent"sv
                              && ak_string_from_qstring(tab_b->title()) == "Client B writes sent"sv); }, [&] {
            auto& client_a = harness.tab(a)->view().page().client();
            auto& client_b = harness.tab(storage_client_b_tab)->view().page().client();
            if (client_a.connection_incarnation() != client_b.connection_incarnation()) {
                harness.clear_storage_host_snapshots();
                harness.snapshot_storage_host_identity(a);
                harness.snapshot_storage_host_identity(storage_client_b_tab);
                harness.begin_storage_write_drain({ &client_a, &client_b }, 0x53544f5241474505ull);
            } } });
    steps.append({ "two-client storage markers acknowledged or skipped", [&] {
                      auto& client_a = harness.tab(a)->view().page().client();
                      auto& client_b = harness.tab(storage_client_b_tab)->view().page().client();
                      return client_a.connection_incarnation() == client_b.connection_incarnation() || harness.storage_write_drain_terminal(); }, [&] {
            auto& client_a = harness.tab(a)->view().page().client();
            auto& client_b = harness.tab(storage_client_b_tab)->view().page().client();
            if (client_a.connection_incarnation() != client_b.connection_incarnation()) {
                auto key_a = Ladybird::fixture_url(base, "/a"sv).origin().serialize();
                auto key_b = Ladybird::fixture_url(secondary_base, "/client-b"sv).origin().serialize();
                harness.expect(harness.storage_write_drain_is_exact_for(2), "both distinct connection incarnations acknowledged the same operation exactly once"sv);
                harness.expect(harness.storage_write_drain_left_browser_state_unchanged(), "two-client markers change no host, lifecycle, or model revision"sv);
                harness.expect(harness.storage_host_identities_unchanged(), "both exact host, view, and connection identities remain unchanged across aggregation"sv);
                harness.expect(harness.local_storage_matches(key_a, "barrier-client-a"sv, "a-value"sv, true)
                        && harness.local_storage_matches(key_b, "barrier-client-b"sv, "b-value"sv, true)
                        && harness.local_storage_matches(key_a, "barrier-client-b"sv, ""sv, false)
                        && harness.local_storage_matches(key_b, "barrier-client-a"sv, ""sv, false),
                    "interleaved writes reached distinct origin jars before both acknowledgements"sv);
                harness.clear_storage_write_drain_callbacks();
                outln("PASS: two distinct WebContent connection incarnations acknowledged independently and their writes reached separate origin jars.");
            }
            harness.expect(window.definitely_close_tab(harness.index_of(storage_client_b_tab)), "temporary second storage client tab closes cleanly"sv);
            b = window.new_tab_from_url(Ladybird::fixture_url(base, "/b1"sv), Web::HTML::ActivateTab::No, Ladybird::BrowserWindow::TabLocation::end()).logical_tab_id();
            form = window.new_tab_from_url(Ladybird::fixture_url(base, "/form"sv), Web::HTML::ActivateTab::No, Ladybird::BrowserWindow::TabLocation::end()).logical_tab_id();
            unload = window.new_tab_from_url(Ladybird::fixture_url(base, "/beforeunload"sv), Web::HTML::ActivateTab::No, Ladybird::BrowserWindow::TabLocation::end()).logical_tab_id(); } });
    steps.append({ "background pages loaded", [&] { return harness.tab_shows(b, "/b1"sv, "Page B1"sv) && harness.tab_shows(form, "/form"sv, "Form"sv) && harness.tab_shows(unload, "/beforeunload"sv, "Unload"sv); },
        [&] { harness.tab(b)->navigate(Ladybird::fixture_url(base, "/b2"sv)); } });
    steps.append({ "background tab navigated to its second history entry", [&] { return harness.tab_shows(b, "/b2"sv, "Page B2"sv); },
        [&] {
            auto frame_url = Ladybird::fixture_url(secondary_base, "/frame-beforeunload"sv);
            harness.tab(unload)->view().run_javascript(MUST(String::formatted("(() => {{ const frame = document.createElement('iframe'); frame.id = 'handoff-beforeunload-frame'; const origin = '{}'; window.addEventListener('message', event => {{ if (event.source !== frame.contentWindow || event.origin !== origin) return; if (event.data === 'handler-ready') document.title = 'Beforeunload handler ready'; if (event.data === 'trusted-click') document.title = 'Beforeunload child trusted click'; }}); frame.src = '{}'; frame.style.cssText = 'position:fixed;left:0;top:0;width:320px;height:240px;z-index:2147483647'; document.body.append(frame); }})()", frame_url.origin().serialize(), frame_url.serialize())));
        } });
    steps.append({ "beforeunload child handler is ready in a separate WebContent page", [&] { return harness.navigable_count(unload) == 2 && harness.has_remote_cross_origin_child(unload) && harness.hosting_page_count(unload) > 1 && harness.title_is(unload, "Beforeunload handler ready"sv); },
        [&] {
            window.activate_tab(harness.index_of(unload));
            window.activateWindow();
            auto& view = harness.tab(unload)->view();
            QPointF position { 20, 20 };
            QMouseEvent press(QEvent::MouseButtonPress, position, view.mapToGlobal(position), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
            QApplication::sendEvent(&view, &press);
            QMouseEvent release(QEvent::MouseButtonRelease, position, view.mapToGlobal(position), Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
            QApplication::sendEvent(&view, &release);
        } });
    steps.append({ "trusted click reached the cross-origin beforeunload child", [&] { return harness.title_is(unload, "Beforeunload child trusted click"sv); },
        [&] {
            auto initial_hosts = harness.registry().host_count();
            harness.begin_handoff_beforeunload_check(unload);
            harness.expect(harness.handoff_operation_started(), "the browser starts one identity-tagged check for the live source traversable"sv);
            harness.expect(harness.registry().host_count() == initial_hosts, "starting a tagged check does not create or release hosts"sv);
        } });
    steps.append({ "tagged beforeunload prompt is visible", [&] { return harness.handoff_beforeunload_prompt_is_open(); }, [&] {
                      harness.cancel_handoff_beforeunload_check();
                  } });
    steps.append({ "handoff cancellation is terminal and does not close the tab", [&] { return harness.handoff_beforeunload_result_preserved_state(); }, [&] {
                      harness.expect(harness.handoff_prompt_shown() == Web::HTML::UnloadPromptShown::Yes, "the real renderer beforeunload event opened the tagged prompt"sv);
                      harness.expect(!harness.take_handoff_owed_reply_for_test(), "terminal cancellation removed the exact owed-reply token"sv);
                      harness.deliver_late_handoff_reply_for_test();
                      harness.expect(harness.handoff_completion_count() == 1
                              && harness.handoff_result_is(Web::HTML::CheckIfUnloadingIsCanceledResult::CanceledByBeforeUnload),
                          "a simulated late Continue reply after cancellation cannot complete or revive the operation"sv);
                      outln("PASS: a tagged handoff beforeunload prompt was canceled by its exact operation ID across a real cross-origin child page; the tab, host, lifecycle and model remain unchanged.");
                      std::fflush(stdout);
                  } });
    steps.append({ "second tagged check displays a fresh prompt", nullptr, [&] {
                      auto previous_operation = harness.handoff_operation_id();
                      harness.begin_handoff_beforeunload_check(unload);
                      harness.expect(harness.handoff_operation_started() && harness.handoff_operation_id() != previous_operation,
                          "a repeated handoff check receives a distinct operation ID"sv);
                  } });
    steps.append({ "second tagged prompt is visible", [&] { return harness.handoff_beforeunload_prompt_is_open(); }, [&] {
                      harness.accept_handoff_beforeunload_prompt();
                  } });
    steps.append({ "accepted tagged check completes after remote participant", [&] { return harness.handoff_result_is(Web::HTML::CheckIfUnloadingIsCanceledResult::Continue); }, [&] {
                      harness.expect(harness.handoff_state_preserved(), "accepting the prompt approves only the check and preserves the live tab"sv);
                      outln("PASS: tagged beforeunload cancellation and acceptance completed across a real cross-origin child participant without closing or handing off the live tab.");
                      std::fflush(stdout);
                  } });
    steps.append({ "start a tagged check for ordinary-close overlap", nullptr, [&] {
                      harness.begin_handoff_beforeunload_check(unload);
                      harness.expect(harness.handoff_operation_started(), "a fresh tagged operation starts after the prior accepted check"sv);
                  } });
    steps.append({ "remote tagged prompt is open for ordinary-close overlap", [&] { return harness.handoff_beforeunload_prompt_is_open(); }, [&] {
                      operation_canceled_by_close_preflight = harness.handoff_operation_id();
                      harness.request_ordinary_close_preflight_on_remote_participant();
                  } });
    steps.append({ "remote ordinary-close preflight cancels prompt and releases check", [&] {
                      return harness.handoff_result_is(Web::HTML::CheckIfUnloadingIsCanceledResult::CanceledByBeforeUnload); }, [&] {
                      harness.expect(harness.handoff_state_preserved(), "remote participant close preflight dismisses the tagged overlay and preserves the live tab and model state"sv);
                      harness.expect(harness.handoff_completion_count() == 1, "the canceled handoff callback completes exactly once after prompt unwind"sv);
                      harness.begin_handoff_beforeunload_check(unload);
                      harness.expect(harness.handoff_operation_started()
                              && harness.handoff_operation_id() != operation_canceled_by_close_preflight,
                          "the active-check slot is released immediately, allowing a distinct new operation before timeout"sv);
                  } });
    steps.append({ "fresh prompt follows ordinary-overlap cancellation", [&] { return harness.handoff_beforeunload_prompt_is_open(); }, [&] {
                      harness.accept_handoff_beforeunload_prompt();
                  } });
    steps.append({ "fresh operation completes after overlap cancellation", [&] { return harness.handoff_result_is(Web::HTML::CheckIfUnloadingIsCanceledResult::Continue); }, [&] {
                      harness.expect(harness.handoff_state_preserved(), "the fresh check completes without closing the tab or changing lifecycle"sv);
                      outln("PASS: ordinary close overlap canceled the open tagged prompt, released its reservation immediately, and allowed a fresh check.");
                      std::fflush(stdout);
                  } });
    steps.append({ "wrong-page reply check starts", nullptr, [&] {
                      harness.begin_handoff_beforeunload_check(unload);
                      harness.expect(harness.handoff_operation_started(), "the coordinator admits a check before testing wrong-page reply rejection"sv);
                  } });
    steps.append({ "wrong-page reply check prompt is visible", [&] { return harness.handoff_beforeunload_prompt_is_open(); }, [&] {
                      harness.deliver_wrong_page_handoff_reply_for_test();
                  } });
    steps.append({ "wrong-page reply fails closed and late result is ignored", [&] {
                      return harness.handoff_result_is(Web::HTML::CheckIfUnloadingIsCanceledResult::CanceledByBeforeUnload);
                  }, [&] {
                      harness.expect(harness.handoff_state_preserved(), "a Continue reply from the wrong page cancels the operation without closing or changing the live tab"sv);
                      harness.expect(harness.handoff_completion_count() == 1, "the wrong-page response completes the callback exactly once"sv);
                      harness.deliver_late_handoff_reply_for_test();
                      harness.expect(harness.handoff_completion_count() == 1, "a later response after wrong-page rejection cannot complete the callback again"sv);
                  } });

    steps.append({ "history mutation check starts", nullptr, [&] {
                      harness.begin_handoff_beforeunload_check(unload);
                      harness.expect(harness.handoff_operation_started(), "the coordinator admits a check before testing inventory mutation"sv);
                  } });
    steps.append({ "history mutation check prompt is visible", [&] { return harness.handoff_beforeunload_prompt_is_open(); }, [&] {
                      harness.change_active_history_during_handoff_prompt();
                  } });
    steps.append({ "history mutation is applied while prompt remains open", [&] { return harness.title_is(unload, "Handoff history mutated"sv); }, [&] {
                      harness.expect(harness.handoff_beforeunload_prompt_is_open(), "the exact tagged prompt remains pending while the source observation changes"sv);
                      harness.refresh_handoff_state_baseline_after_expected_test_mutation();
                      harness.accept_handoff_beforeunload_prompt();
                  } });
    steps.append({ "stale inventory result fails closed", [&] {
                      return harness.handoff_result_is(Web::HTML::CheckIfUnloadingIsCanceledResult::CanceledByBeforeUnload);
                  }, [&] {
                      harness.expect(harness.handoff_state_preserved(), "a prompt result after history mutation is rejected without changing tab lifecycle or host ownership"sv);
                      harness.expect(harness.handoff_completion_count() == 1, "stale inventory cancellation completes exactly once"sv);
                  } });

    steps.append({ "deadline check starts", nullptr, [&] {
                      harness.begin_handoff_beforeunload_check(unload);
                      harness.expect(harness.handoff_operation_started(), "the coordinator admits a check for real deadline coverage"sv);
                  } });
    steps.append({ "deadline check prompt is visible", [&] { return harness.handoff_beforeunload_prompt_is_open(); }, {} });
    steps.append({ "real browser deadline cancels unanswered prompt", [&] {
                      return harness.handoff_result_is(Web::HTML::CheckIfUnloadingIsCanceledResult::CanceledByBeforeUnload)
                          && !harness.handoff_beforeunload_prompt_is_open();
                  }, [&] {
                      harness.expect(harness.handoff_state_preserved(), "the real coordinator deadline dismisses the exact prompt without closing or changing the live tab"sv);
                      harness.expect(harness.handoff_completion_count() == 1, "deadline cancellation completes the callback exactly once"sv);
                      harness.expect(!harness.take_handoff_owed_reply_for_test(), "deadline cancellation removes the exact owed-reply token"sv);
                      outln("PASS: the real browser deadline canceled an unanswered cross-origin beforeunload prompt and preserved the live tab.");
                      std::fflush(stdout);
                  } });
    steps.append({ "continue hibernation fixture after tagged check", nullptr,
        [&] {
            harness.begin_viewport_scroll_capture(b, 1);
            // Typing into the focused field needs the form page in front.
            window.activate_tab(harness.index_of(form));
            window.activateWindow();
            auto& view = harness.tab(form)->view();
            view.setFocus(Qt::OtherFocusReason);
            // Click into the field at the top-left of the page so it has focus.
            QPointF position { 20, 12 };
            QMouseEvent press(QEvent::MouseButtonPress, position, view.mapToGlobal(position), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
            QApplication::sendEvent(&view, &press);
            QMouseEvent release(QEvent::MouseButtonRelease, position, view.mapToGlobal(position), Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
            QApplication::sendEvent(&view, &release);
        } });
    steps.append({ "non-destructive viewport scroll capture returned", [&] { return harness.viewport_capture_finished(); }, [&] {
                      harness.expect(!harness.viewport_capture_failed() && harness.viewport_capture_succeeded_for(b), "fresh viewport capture returns identity-bound scroll state for the live tab"sv);
                      harness.expect(harness.tab(b) && harness.tab(b)->is_loaded(), "viewport capture leaves the original page host loaded"sv);
                      harness.expect(harness.model().tab(b)->lifecycle == WebView::TabLifecycle::Live, "viewport capture leaves lifecycle unchanged"sv);
                      harness.expect(harness.viewport_capture_history_unchanged(b), "capture does not mutate active session-history state"sv);
                      outln("PASS: viewport scroll was captured without changing lifecycle, persisting, or releasing a host.");
                      harness.begin_viewport_scroll_capture(b, 1); } });
    steps.append({ "reused caller epoch capture returned", [&] { return harness.viewport_capture_completion_count() == 2; }, [&] {
                      harness.expect(!harness.viewport_capture_failed() && harness.viewport_capture_succeeded_for(b), "a new operation succeeds when the caller reuses its epoch"sv);
                      harness.expect(harness.viewport_capture_history_unchanged(b), "repeated capture keeps canonical active history unchanged"sv);
                      outln("PASS: stale host generations are rejected and reused caller epochs receive distinct browser operation nonces.");
                      harness.begin_form_activity_observation(b); } });
    steps.append({ "clean background form activity returned", [&] { return harness.form_activity_finished(); }, [&] {
                      using Aggregate = Web::HTML::FormStructureObservation::ActivityAggregate;
                      harness.expect(harness.form_activity_is(Aggregate::Status::CompleteClean, Ladybird::TabHibernationFacts::State::Inactive), "a clean background GET page returns complete-clean form activity"sv);
                      harness.expect(harness.form_activity_left_browser_state_unchanged(), "clean activity observation does not change tab lifecycle, revision, or host count"sv);
                      outln("PASS: a background live page reports clean form activity without restricting ordinary live tabs."); } });
    steps.append({ "form field focused", [&] { return harness.tab(form)->view().input_method_state().is_enabled; },
        [&] {
            auto& view = harness.tab(form)->view();
            // Change the DOM value and restore its original empty value. The dirty-value
            // flag must remain set even though the current value matches the default.
            // Confirm only emptiness through a title marker; never expose the field value.
            view.run_javascript("const field = document.querySelector('#field'); field.value = 'temporary-fixture-value'; field.value = ''; document.title = field.value.length === 0 ? 'Form activity ready' : 'Form value was not reset';"_string);
        } });
    steps.append({ "renderer dirty form marker arrived", [&] {
                      auto* live = harness.tab(form);
                      return live && ak_string_from_qstring(live->title()) == "Form activity ready"sv; }, [&] { harness.begin_form_activity_observation(form); } });
    steps.append({ "value-free dirty form activity returned", [&] { return harness.form_activity_finished(); }, [&] {
                      using Aggregate = Web::HTML::FormStructureObservation::ActivityAggregate;
                      harness.expect(harness.form_activity_is(Aggregate::Status::CompleteDirty, Ladybird::TabHibernationFacts::State::Active), "renderer reports dirty form state as an observation-only active fact"sv);
                      harness.expect(harness.form_activity_left_browser_state_unchanged(), "activity observation does not change tab lifecycle, revision, or host count"sv);
                      outln("PASS: renderer form activity returned a dirty, value-free observation without changing lifecycle or hosts.");
                      harness.begin_form_structure_capture(form); } });
    steps.append({ "one-page structural roster returned", [&] { return harness.form_structure_finished(); }, [&] {
                      harness.expect(harness.form_structure_is_exact_value_free_input(form), "one-page structural capture returns the expected value-free input witness"sv);
                      harness.expect(harness.form_structure_left_browser_state_unchanged(), "structural observation leaves host count and model revision unchanged"sv);
                      outln("PASS: one-page structural form roster preserved UTF-16 witness metadata without values or lifecycle changes.");
                      harness.begin_form_candidate_capture(form); } });
    steps.append({ "one-page in-memory form candidate returned", [&] { return harness.form_candidate_finished(); }, [&] {
                      harness.expect(harness.form_candidate_has_dirty_value(form), "single-pass candidate preserves a dirty-but-reverted empty text value with its structural witness"sv);
                      harness.expect(harness.form_candidate_left_browser_state_unchanged(), "candidate capture does not change host count or model revision"sv);
                      outln("PASS: one-page form state candidate stayed in memory and left the live host and model unchanged.");
                      harness.begin_root_form_snapshot_candidate(form); } });
    steps.append({ "one-page root-only snapshot adapter returned", [&] { return harness.root_form_snapshot_finished(); }, [&] {
                      harness.expect(harness.root_form_snapshot_is_valid(form), "root-only adapter returns a validated in-memory snapshot with the exact empty root path"sv);
                      harness.expect(harness.root_form_snapshot_left_browser_state_unchanged(), "root snapshot adapter leaves host, model revision, and lifecycle counts unchanged"sv);
                      outln("PASS: root-only form snapshot adapter produced an in-memory candidate without changing host, model, or lifecycle.");
                      // Preserve the fixture's independent unsaved-input signal after
                      // the dirty-reverted snapshot has been captured.
                      auto& view = harness.tab(form)->view();
                      QKeyEvent press(QEvent::KeyPress, Qt::Key_X, Qt::NoModifier, QStringLiteral("x"));
                      QApplication::sendEvent(&view, &press);
                      QKeyEvent release(QEvent::KeyRelease, Qt::Key_X, Qt::NoModifier, QStringLiteral("x"));
                      QApplication::sendEvent(&view, &release);
                      harness.tab(form)->view().run_javascript("const frame = document.createElement('iframe'); frame.src = '/form-child'; frame.onload = () => document.title = 'Form child loaded'; document.body.append(frame);"_string); } });
    steps.append({ "same-page iframe participant loaded", [&] {
                      auto* live = harness.tab(form);
                      return live && ak_string_from_qstring(live->title()) == "Form child loaded"sv; }, [&] {
                      harness.begin_root_form_snapshot_candidate(form); } });
    steps.append({ "root-only adapter rejects child participant", [&] { return harness.root_form_snapshot_finished(); }, [&] {
                      harness.expect(harness.root_form_snapshot_rejected_multi_frame(), "root-only adapter rejects a live same-page child participant before creating a snapshot"sv);
                      outln("PASS: root-only form adapter rejected a child participant without changing host, model, or lifecycle.");
                      harness.begin_form_candidate_capture(form); } });
    steps.append({ "raw one-page reply confirms child participant", [&] { return harness.form_candidate_finished(); }, [&] {
                      harness.expect(harness.form_candidate_contains_root_and_child(form), "the test page exposes both root and child participants in the same source-page reply"sv);
                      harness.expect(harness.form_candidate_left_browser_state_unchanged(), "multi-frame observation remains in-memory and leaves host count and model revision unchanged"sv);
                      outln("PASS: a one-page multi-frame reply confirms the root-only adapter rejected a child participant rather than a second source page.");
                  } });
    steps.append({ "UI unsaved input marker arrived", [&] {
                      auto* live = harness.tab(form);
                      return live && live->has_unsaved_user_input(); }, [&] { window.activate_tab(harness.index_of(a)); } });
    steps.append({ "eligibility reasons", nullptr, [&] {
                      harness.expect_reason(a, Ladybird::Reason::Active, "the active tab is protected"sv);
                      harness.expect_reason(form, Ladybird::Reason::DirtyForm, "typed form input is protected"sv);
                      harness.expect_reason(unload, Ladybird::Reason::BeforeUnload, "a beforeunload handler is protected"sv);
                      harness.expect_reason(b, Ladybird::Reason::CaptureUnavailable, "a background GET page stays protected without renderer capture evidence"sv);
                      MUST(harness.model().set_keep_awake(WebView::ModelItemId::tab(b), true));
                      harness.expect_reason(b, Ladybird::Reason::KeepAwake, "a kept-awake tab is protected"sv);
                      MUST(harness.model().set_keep_awake(WebView::ModelItemId::tab(b), false));
                      harness.expect_reason(b, Ladybird::Reason::CaptureUnavailable, "clearing keep-awake does not manufacture capture evidence"sv);
                  } });
    steps.append({ "site preference write failure is not published", nullptr, [&] {
                      auto site_url = Ladybird::fixture_url(base, "/b2"sv);
                      auto& settings = Ladybird::Application::settings();
                      MUST(settings.set_hibernation_site_excluded(site_url, false));
                      auto before = settings.serialize_json().serialized();
                      auto notifications_before = settings_observer.tab_settings_change_count;
                      auto result = WebView::SettingsTestAccess::set_hibernation_site_excluded_with_injected_pre_replace_failure(settings, site_url, true);
                      harness.expect(result.is_error(), "an injected pre-replace error is returned to the caller"sv);
                      harness.expect(!settings.is_hibernation_site_excluded(site_url), "failed atomic write leaves the previous in-memory preference unchanged"sv);
                      harness.expect(settings.serialize_json().serialized() == before, "failed atomic write leaves the serialized settings value unchanged"sv);
                      harness.expect(settings_observer.tab_settings_change_count == notifications_before, "failed atomic write emits no tab-settings notification"sv);
                      outln("PASS: failed site-preference replacement preserves in-memory settings and emits no notification.");
                  } });
#if defined(AK_OS_WINDOWS)
    steps.append({ "unsupported atomic site setting leaves the UI unchecked", nullptr, [&] {
                      auto site_url = Ladybird::fixture_url(base, "/b2"sv);
                      auto& settings = Ladybird::Application::settings();
                      MUST(settings.set_hibernation_site_excluded(site_url, false));
                      harness.expect(!harness.set_site_keep_awake_from_menu(b, true), "unsupported atomic replacement is reported and the checkbox reverts"sv);
                      harness.expect(!settings.is_hibernation_site_excluded(site_url), "unsupported platform does not publish the site preference"sv);
                  } });
#else
    steps.append({ "site keep-awake policy stays metadata-only", nullptr, [&] {
                      auto site_url = Ladybird::fixture_url(base, "/b2"sv);
                      auto& settings = Ladybird::Application::settings();
                      MUST(settings.set_hibernation_site_excluded(site_url, false));
                      auto hosts_before = harness.registry().host_count();
                      auto revision_before = harness.model().revision();
                      auto lifecycle_before = harness.model().tab(b)->lifecycle;
                      harness.expect(harness.set_site_keep_awake_from_menu(b, true), "site keep-awake action is available and can be enabled from the Hibernate submenu"sv);
                      harness.expect(settings.is_hibernation_site_excluded(site_url), "site keep-awake action persists the canonical HTTP host preference"sv);
                      harness.expect_reason(b, Ladybird::Reason::KeepAwake, "the site's live tab reports the keep-awake reason before incomplete capture"sv);
                      harness.expect(harness.registry().host_count() == hosts_before && harness.model().revision() == revision_before
                              && harness.model().tab(b)->lifecycle == lifecycle_before,
                          "site preference changes do not materialize, release, or mutate logical tabs"sv);
                      harness.expect(harness.set_site_keep_awake_from_menu(b, false), "site keep-awake action can be cleared from the Hibernate submenu"sv);
                      harness.expect(!settings.is_hibernation_site_excluded(site_url), "clearing the site preference removes it"sv);
                      harness.expect_reason(b, Ladybird::Reason::CaptureUnavailable, "clearing site keep-awake does not weaken the capture gate"sv);
                      outln("PASS: site keep-awake is persisted as metadata and does not release or wake hosts.");
                  } });
#endif
    steps.append({ "manual hibernation fails closed", nullptr, [&] {
                      hosts_before_hibernate = harness.registry().host_count();
                      auto* host_before = harness.tab(b);
                      auto reason = window.hibernate_tab(b, Ladybird::BrowserWindow::HibernationRequest::Manual);
                      harness.expect(reason == Ladybird::Reason::CaptureUnavailable, "manual hibernation reports that fresh renderer state capture is unavailable"sv);
                      auto const* record = harness.model().tab(b);
                      harness.expect(record && record->lifecycle == WebView::TabLifecycle::Live, "the tab lifecycle remains live"sv);
                      harness.expect(record && record->title == "Page B2"sv, "the live tab title is unchanged"sv);
                      harness.expect(record && record->url.serialize() == Ladybird::fixture_url(base, "/b2"sv).serialize(), "the live tab URL is unchanged"sv);
                      harness.expect(harness.tab(b) == host_before && host_before && host_before->is_loaded(), "the original live page host remains attached"sv);
                      harness.expect(harness.registry().host_count() == hosts_before_hibernate, "unknown capture state releases no live host"sv);
                      harness.expect(window.tab_count() == 4, "the protected logical tab stays in the strip"sv);
                      harness.expect(harness.model().lifecycle_counts().hibernated_tab_count == 0, "no record becomes hibernated"sv);
                      harness.expect_tab_menu_action_disabled(b, QStringLiteral("HibernateTabAction"), QStringLiteral("fresh page state capture unavailable"));
                      outln("PASS: manual hibernation was disabled with an explicit reason and released no host.");
                      std::fflush(stdout);
                  } });
    steps.append({ "automatic hibernation also preserves incomplete live state", nullptr, [&] {
                      window.activate_tab(harness.index_of(a));
                      auto settings = Ladybird::Application::settings().tab_settings();
                      settings.automatic_hibernation_enabled = true;
                      settings.automatic_hibernation_timeout_minutes = 1;
                      Ladybird::Application::settings().set_tab_settings(settings);
                      harness.age_background_tab(b);
                      harness.age_background_tab(form);
                      harness.age_background_tab(unload);
                      auto hosts_before_scheduler = harness.registry().host_count();
                      harness.run_scheduler();
                      harness.expect(harness.model().tab(b)->lifecycle == WebView::TabLifecycle::Live, "the scheduler did not hibernate a tab with incomplete capture evidence"sv);
                      harness.expect(harness.model().tab(form)->lifecycle == WebView::TabLifecycle::Live, "the scheduler kept the edited form awake"sv);
                      harness.expect(harness.model().tab(unload)->lifecycle == WebView::TabLifecycle::Live, "the scheduler kept the beforeunload page awake"sv);
                      harness.expect(harness.model().tab(a)->lifecycle == WebView::TabLifecycle::Live, "the scheduler kept the active tab awake"sv);
                      harness.expect(harness.registry().host_count() == hosts_before_scheduler, "the scheduler released no live host without complete evidence"sv);
                      harness.expect_reason(b, Ladybird::Reason::CaptureUnavailable, "automatic hibernation reports unavailable fresh capture"sv);
                      harness.run_scheduler();
                      harness.expect(harness.model().tab(form)->lifecycle == WebView::TabLifecycle::Live, "the protected form stays awake on the next pass"sv);
                      settings.automatic_hibernation_enabled = false;
                      Ladybird::Application::settings().set_tab_settings(settings);
                      outln("PASS: automatic hibernation left every live host attached while renderer capture evidence is absent.");
                      std::fflush(stdout);
                  } });
    steps.append({ "reset endpoint-loss activation marker", nullptr, [&] {
                      window.activate_tab(harness.index_of(unload));
                      window.activateWindow();
                      harness.tab(unload)->view().run_javascript("document.title = 'Waiting for endpoint-loss trusted click';"_string);
                  } });
    steps.append({ "endpoint-loss activation marker reset", [&] {
                      return harness.title_is(unload, "Waiting for endpoint-loss trusted click"sv);
                  }, [&] {
                      auto& view = harness.tab(unload)->view();
                      QPointF position { 20, 20 };
                      QMouseEvent press(QEvent::MouseButtonPress, position, view.mapToGlobal(position), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
                      QApplication::sendEvent(&view, &press);
                      QMouseEvent release(QEvent::MouseButtonRelease, position, view.mapToGlobal(position), Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
                      QApplication::sendEvent(&view, &release);
                  } });
    steps.append({ "trusted child activation re-established", [&] {
                      return harness.title_is(unload, "Beforeunload child trusted click"sv);
                  }, {} });
    steps.append({ "endpoint-loss fixture verifies the remote renderer is isolated", nullptr, [&] {
                      // The next action terminates a renderer process. Require that its
                      // exact WebContentClient contains only this fixture's child page.
                      handoff_disconnect_target_isolated = harness.isolated_remote_cross_origin_child_page(unload) != nullptr;
                      harness.expect(handoff_disconnect_target_isolated,
                          "the endpoint-loss fixture refuses to crash a client hosting any other page"sv);
                      if (handoff_disconnect_target_isolated) {
                          harness.begin_handoff_beforeunload_check(unload);
                          harness.expect(harness.handoff_operation_started(), "the isolated endpoint-loss operation starts"sv);
                      }
                  } });
    steps.append({ "isolated endpoint-loss prompt is visible", [&] {
                      return !handoff_disconnect_target_isolated || harness.handoff_beforeunload_prompt_is_open();
                  }, [&] {
                      if (!handoff_disconnect_target_isolated)
                          return;
                      harness.expect(harness.crash_isolated_remote_cross_origin_child(unload),
                          "the exact one-page remote child client receives the test-only crash request"sv);
                  } });
    steps.append({ "endpoint loss cancels only its tagged prompt and preserves the source tab", [&] {
                      return !handoff_disconnect_target_isolated
                          || (harness.handoff_result_is(Web::HTML::CheckIfUnloadingIsCanceledResult::CanceledByBeforeUnload)
                              && !harness.handoff_beforeunload_prompt_is_open()
                              && harness.hosting_page_count(unload) == 1);
                  }, [&] {
                      if (!handoff_disconnect_target_isolated)
                          return;
                      harness.expect(harness.handoff_completion_count() == 1,
                          "endpoint loss completes the tagged operation exactly once"sv);
                      harness.expect(harness.handoff_state_preserved(),
                          "remote endpoint loss dismisses its overlay while retaining the live source host, model revision, and lifecycle"sv);
                      harness.expect(!harness.take_handoff_owed_reply_for_test(),
                          "endpoint loss removes the exact outstanding beforeunload reply token"sv);
                      outln("PASS: an isolated remote WebContent process loss canceled the exact tagged prompt and retained the source tab and host.");
                      std::fflush(stdout);
                  } });
    steps.append({ "private window created", nullptr, [&] {
                      Vector<URL::URL> private_urls;
                      private_urls.append(Ladybird::fixture_url(base, "/private-a"sv));
                      private_window = &Ladybird::Application::the().new_window(private_urls, {}, Ladybird::BrowserWindow::IsPopupWindow::No, WebView::IsPrivate::Yes, nullptr, {}, Ladybird::ShowWindow::No);
                      VERIFY(private_window->is_private() == WebView::IsPrivate::Yes);
                      VERIFY(&private_window->session() != &window.session());
                      private_a = private_window->current_tab()->logical_tab_id();
                      private_b = private_window->new_tab_from_url(Ladybird::fixture_url(base, "/private-b"sv), Web::HTML::ActivateTab::No, Ladybird::BrowserWindow::TabLocation::end()).logical_tab_id();
                      Ladybird::Application::the().set_active_window(window);
                  } });
    steps.append({ "private pages loaded", [&] {
                      if (!private_window)
                          return false;
                      auto first_loaded = harness.tab_shows(*private_window, private_a, "/private-a"sv, "Private A"sv);
                      auto second_loaded = harness.tab_shows(*private_window, private_b, "/private-b"sv, "Private B"sv);
                      if (!first_loaded || !second_loaded) {
                          if (!private_pages_wait_started.has_value())
                              private_pages_wait_started = MonotonicTime::now();
                          if (MonotonicTime::now() - private_pages_wait_started.value() >= AK::Duration::from_seconds(15))
                              harness.expect(false, "private fixture pages did not become ready within 15 seconds"sv);
                          return false;
                      }
                      return true;
                  },
        nullptr });
    steps.append({ "private site preference is global but cannot be changed privately", nullptr, [&] {
                      auto private_site_url = Ladybird::fixture_url(base, "/private-b"sv);
                      auto& settings = Ladybird::Application::settings();
                      MUST(settings.set_hibernation_site_excluded(private_site_url, true));
                      auto settings_json = settings.serialize_json().serialized();
                      auto private_hosts_before = private_window->session().tab_host_registry().host_count();
                      auto private_revision_before = private_window->session().tab_model().revision();
                      auto private_lifecycle_before = private_window->session().tab_model().tab(private_b)->lifecycle;
                      auto private_url_before = private_window->session().tab_model().tab(private_b)->url.serialize();

                      harness.expect(private_window->hibernation_eligibility(private_b, Ladybird::BrowserWindow::HibernationRequest::Manual) == Ladybird::Reason::KeepAwake,
                          "the private session reads the global site keep-awake preference"sv);
                      harness.expect(harness.private_site_preference_is_read_only(*private_window, private_b, true),
                          "private Hibernate menu displays the global preference but disables and guards mutation"sv);
                      harness.expect(settings.is_hibernation_site_excluded(private_site_url),
                          "attempting the disabled private action does not change the global preference"sv);
                      harness.expect(!settings_json.contains("/private-"sv),
                          "the persisted global preference contains no private page URL"sv);
                      auto const* private_record = private_window->session().tab_model().tab(private_b);
                      harness.expect(private_window->session().is_private() == WebView::IsPrivate::Yes
                              && private_window->session().session_store != nullptr,
                          "private tabs remain in their separate private session store"sv);
                      harness.expect(private_window->session().tab_host_registry().host_count() == private_hosts_before
                              && private_window->session().tab_model().revision() == private_revision_before
                              && private_record && private_record->lifecycle == private_lifecycle_before
                              && private_record && private_record->url.serialize() == private_url_before,
                          "private preference inspection leaves hosts, lifecycle, model revision, and URL unchanged"sv);
                      MUST(settings.set_hibernation_site_excluded(private_site_url, false));
                      Ladybird::Application::the().set_active_window(window);
                      delete private_window;
                      private_window = nullptr;
                      outln("PASS: private windows read the global site keep-awake preference while private menu mutation is blocked and no private URL is persisted.");
                      std::fflush(stdout);
                  } });
    steps.append({ "handoff observation starts without changing source state", nullptr, [&] {
                      same_frame_observation = harness.traversable(a).begin_handoff_mutation_observation();
                      unrelated_tab_observation = harness.traversable(b).begin_handoff_mutation_observation();
                      observation_hosts_before = harness.registry().host_count();
                      observation_live_tabs_before = harness.model().lifecycle_counts().live_tab_count;
                      harness.expect(harness.traversable(a).is_handoff_mutation_observation_current(*same_frame_observation), "a new source observation starts current"sv);
                      harness.expect(harness.traversable(b).is_handoff_mutation_observation_current(*unrelated_tab_observation), "an unrelated tab has its own current observation"sv);
                      harness.expect(!harness.traversable(a).is_handoff_mutation_observation_current(*unrelated_tab_observation), "an observation cannot be reused against another traversable"sv);
                      harness.expect(harness.observation_reads_leave_browser_state_unchanged(a), "creating and checking an observation does not mutate browser state"sv);
                      harness.tab(a)->view().run_javascript(MUST(String::formatted("(() => {{ const frame = document.createElement('iframe'); frame.id = 'handoff-observation-frame'; frame.onload = () => document.title = 'Same-origin observation frame ready'; frame.src = '{}'; document.body.append(frame); }})()", Ladybird::fixture_url(base, "/frame-same"sv).serialize())));
                  } });
    steps.append({ "same-origin iframe admitted", [&] { return harness.navigable_count(a) == 2 && harness.tab_shows(a, "/a"sv, "Same-origin observation frame ready"sv); }, [&] {
                      harness.expect(!harness.traversable(a).is_handoff_mutation_observation_current(*same_frame_observation), "same-page child navigable insertion invalidates only the source tab observation"sv);
                      harness.expect(harness.traversable(b).is_handoff_mutation_observation_current(*unrelated_tab_observation), "same-page iframe mutation in another tab does not invalidate an unrelated tab"sv);
                      harness.expect(harness.registry().host_count() == observation_hosts_before, "same-origin iframe observation adds no logical tab host"sv);
                      harness.expect(harness.model().lifecycle_counts().live_tab_count == observation_live_tabs_before,
                          "same-origin iframe navigation does not change logical tab lifecycle"sv);
                      harness.expect(harness.observation_reads_leave_browser_state_unchanged(a), "observation queries after same-origin iframe admission do not mutate browser state"sv);
                      harness.expect(harness.hosting_page_count(a) == 1, "same-origin iframe remains hosted in its existing page"sv);
                      remote_frame_observation = harness.traversable(a).begin_handoff_mutation_observation();
                      harness.tab(a)->view().run_javascript(MUST(String::formatted("(() => {{ const frame = document.querySelector('#handoff-observation-frame'); frame.onload = () => document.title = 'Cross-origin observation frame ready'; frame.src = '{}'; }})()", Ladybird::fixture_url(secondary_base, "/client-b"sv).serialize()))); } });
    steps.append({ "cross-origin iframe admitted", [&] { return harness.navigable_count(a) == 2 && harness.tab_shows(a, "/a"sv, "Cross-origin observation frame ready"sv); }, [&] {
                      harness.expect(!harness.traversable(a).is_handoff_mutation_observation_current(*remote_frame_observation), "cross-origin child admission invalidates the source observation"sv);
                      harness.expect(harness.has_remote_cross_origin_child(a) && harness.hosting_page_count(a) > 1,
                          "cross-origin iframe is hosted by a distinct WebContent client/page"sv);
                      harness.expect(harness.registry().host_count() == observation_hosts_before
                              && harness.model().lifecycle_counts().live_tab_count == observation_live_tabs_before,
                          "cross-origin iframe navigation leaves logical tab hosts and lifecycle unchanged"sv);
                      harness.expect(harness.observation_reads_leave_browser_state_unchanged(a), "observation queries after cross-origin iframe admission do not mutate browser state"sv);
                      removal_observation = harness.traversable(a).begin_handoff_mutation_observation();
                      harness.tab(a)->view().run_javascript("(() => { document.querySelector('#handoff-observation-frame').remove(); document.title = 'Observation iframe removed'; })()"_string); } });
    steps.append({ "cross-origin iframe removal observed", [&] { return harness.navigable_count(a) == 1 && harness.tab_shows(a, "/a"sv, "Observation iframe removed"sv); }, [&] {
                      harness.expect(!harness.traversable(a).is_handoff_mutation_observation_current(*removal_observation), "cross-origin child removal invalidates the source observation"sv);
                      harness.tab(a)->view().run_javascript("history.pushState({}, '', '#handoff-observation'); document.title = 'History observation changed';"_string); } });
    steps.append({ "active history mutation invalidates observation", [&] { return harness.navigable_count(a) == 1 && harness.title_is(a, "History observation changed"sv); }, [&] {
                      navigation_observation = harness.traversable(a).begin_handoff_mutation_observation();
                      harness.tab(a)->view().run_javascript("history.pushState({}, '', '#handoff-observation-2'); document.title = 'History observation advanced';"_string); } });
    steps.append({ "handoff observation is observational only", [&] { return harness.title_is(a, "History observation advanced"sv); }, [&] {
                      harness.expect(!harness.traversable(a).is_handoff_mutation_observation_current(*navigation_observation), "same-document active history change invalidates the observation"sv);
                      harness.expect(harness.registry().host_count() == observation_hosts_before
                              && harness.model().lifecycle_counts().live_tab_count == observation_live_tabs_before,
                          "the observer neither closes pages nor changes host/model lifecycle state"sv);
                      harness.expect(harness.observation_reads_leave_browser_state_unchanged(a), "observation queries after history changes do not mutate browser state"sv);
                      outln("PASS: canonical host, document/history, child, representation and removal mutations invalidate a per-traversable observation; ordinary same/remote iframe and history operations continue without lifecycle changes.");
                      std::fflush(stdout); } });

    harness.run(move(steps));
    return application->execute();
}
