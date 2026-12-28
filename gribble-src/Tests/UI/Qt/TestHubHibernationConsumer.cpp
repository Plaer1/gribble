/*
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Native UI consumer proposal. Registered separately by the tabs CMake owner.
 */

#include <AK/Format.h>
#include <AK/Function.h>
#include <AK/Vector.h>
#include <LibMain/Main.h>
#include <LibURL/Parser.h>
#include <LibWebCommon/HTML/ActivateTab.h>
#include <UI/Qt/Application.h>
#include <UI/Qt/BrowserWindow.h>
#include <UI/Qt/ChromeStyle.h>
#include <UI/Qt/SessionStore.h>
#include <UI/Qt/StringUtils.h>
#include <UI/Qt/SystemAppearance.h>
#include <UI/Qt/Tab.h>

#include <QCoreApplication>
#include <QStatusBar>
#include <QTimer>

#include <cstdio>

using namespace Ladybird;

namespace Ladybird {

static URL::URL parse_url(StringView text)
{
    auto parsed = URL::Parser::basic_parse(text);
    VERIFY(parsed.has_value());
    return parsed.release_value();
}

static bool await_fixture_ack(char expected)
{
    char line[8] {};
    if (!std::fgets(line, sizeof(line), stdin))
        return false;
    return line[0] == expected && (line[1] == '\n' || line[1] == '\0');
}

class BrowserWindowTabTestHarness {
public:
    struct Step {
        char const* name;
        Function<bool()> ready;
        Function<void()> act;
    };

    explicit BrowserWindowTabTestHarness(BrowserWindow& window)
        : m_window(window)
    {
    }

    // Native sleep releases a tab for URL/history reload. Exercise the Hub's
    // durable capture API explicitly when checking its candidate journal.
    void capture_background_tab(WebView::SessionTabId id)
    {
        auto* source = tab(id);
        VERIFY(source && source != m_window.current_tab() && source->is_loaded());
        auto& model = m_window.session().tab_model();
        auto const* record = model.tab(id);
        VERIFY(record && record->lifecycle == WebView::TabLifecycle::Live);
        auto generation = record->generation + 1;
        MUST(model.update_lifecycle(id, WebView::TabLifecycle::Hibernating, record->generation, generation));
        source->set_hibernation_fenced(true);
        auto started = source->view().begin_hibernation([this, id, source, generation](u64, Hub::HibernationOutcome outcome, String message) {
            if (outcome != Hub::HibernationOutcome::Hibernated) {
                expect(false, message);
                return;
            }
            VERIFY(tab(id) == source);
            auto& model = m_window.session().tab_model();
            auto const* record = model.tab(id);
            VERIFY(record && record->generation == generation);
            auto title = source->title();
            DeferredTab deferred { .session_tab_id = id, .url = record->url, .title = title, .favicon = source->favicon() };
            if (!source->view().retire_hub_view_preserving_identity()) {
                expect(false, "could not retire the captured Hub view"sv);
                return;
            }
            MUST(model.update_lifecycle(id, WebView::TabLifecycle::Hibernated, generation, generation));
            auto* replacement = new Tab(&m_window, move(deferred));
            replacement->set_logical_tab_id(id);
            replacement->set_session_tab_id(id);
            m_window.initialize_tab(replacement);
            m_window.uninitialize_tab(source);
            auto index = m_window.tab_widget().index_of(id).value();
            VERIFY(m_window.tab_widget().take_tab(index) == source);
            m_window.tab_widget().insert_tab(index, replacement, title);
            source->deleteLater();
        });
        if (started.is_error())
            expect(false, started.error());
    }

    bool retry_candidate_wake(WebView::SessionTabId id)
    {
        return m_window.retry_candidate_wake(id);
    }

    Tab* tab(WebView::SessionTabId id) const
    {
        for (int index = 0; index < m_window.tab_count(); ++index) {
            auto* candidate = m_window.tab_at(index);
            if (candidate && candidate->logical_tab_id() == id)
                return candidate;
        }
        return nullptr;
    }

    bool title_is(WebView::SessionTabId id, StringView expected) const
    {
        auto* candidate = tab(id);
        return candidate && candidate->is_loaded() && !candidate->view().is_loading()
            && ak_string_from_qstring(candidate->title()) == expected;
    }

    bool fail_if_wake_failed_closed(WebView::SessionTabId id)
    {
        auto* candidate = tab(id);
        if (!candidate || !candidate->is_loaded())
            return false;
        auto const& view = candidate->view();
        if (view.tab_restore_disposition() != WebView::TabRestoreDisposition::FailedClosed)
            return false;
        expect(false, view.restore_failure_message());
        return true;
    }

    void expect(bool condition, StringView message)
    {
        if (condition)
            return;
        warnln("Hub hibernation consumer fixture failed: {}", message);
        m_failed = true;
        QCoreApplication::exit(1);
    }

    void run(Vector<Step> steps, StringView completion_message = "PASS: two native Hub hibernation and activation wake cycles restored sessionStorage before the first script."sv)
    {
        m_steps = move(steps);
        m_completion_message = completion_message;
        auto* timer = new QTimer(&m_window);
        timer->setInterval(20);
        QObject::connect(timer, &QTimer::timeout, &m_window, [this, timer] {
            if (m_failed) {
                timer->stop();
                return;
            }
            if (m_step_index == m_steps.size()) {
                timer->stop();
                outln("{}", m_completion_message);
                std::fflush(stdout);
                QCoreApplication::exit(0);
                return;
            }
            auto& step = m_steps[m_step_index];
            if (step.ready && !step.ready())
                return;
            outln("HIBERNATION_FIXTURE_STEP: {}", step.name);
            std::fflush(stdout);
            if (step.act)
                step.act();
            ++m_step_index;
        });
        auto* timeout = new QTimer(&m_window);
        timeout->setSingleShot(true);
        QObject::connect(timeout, &QTimer::timeout, &m_window, [this] {
            auto name = m_step_index < m_steps.size() ? m_steps[m_step_index].name : "done";
            warnln("Hub hibernation consumer fixture timed out at '{}'", name);
            for (int index = 0; index < m_window.tab_count(); ++index) {
                auto* tab = m_window.tab_at(index);
                if (!tab)
                    continue;
                auto logical_id = tab->logical_tab_id();
                auto const* record = logical_id > 0 ? m_window.session().tab_model().tab(logical_id) : nullptr;
                auto const lifecycle = record ? record->lifecycle : WebView::TabLifecycle::Failed;
                auto const generation = record ? record->generation : 0;
                auto const loaded = tab->is_loaded();
                auto const hub_status = loaded ? tab->view().hibernation_status() : Hub::HibernationStatus::Idle;
                auto const hub_message = loaded ? tab->view().hibernation_status_message() : String {};
                outln("HIBERNATION_FIXTURE_TIMEOUT_TAB index={} logical_id={} lifecycle={} generation={} loaded={} hub_status={} hub_message={}",
                    index, logical_id, static_cast<unsigned>(lifecycle), generation, loaded, static_cast<unsigned>(hub_status), hub_message);
            }
            outln("HIBERNATION_FIXTURE_TIMEOUT_WINDOW message={}", ak_string_from_qstring(m_window.statusBar()->currentMessage()));
            std::fflush(stdout);
            QCoreApplication::exit(1);
        });
        timeout->start(120'000);
        timer->start();
    }

private:
    BrowserWindow& m_window;
    Vector<Step> m_steps;
    size_t m_step_index { 0 };
    bool m_failed { false };
    StringView m_completion_message;
};

}

ErrorOr<int> ladybird_main(Main::Arguments arguments)
{
    QCoreApplication::setAttribute(Qt::AA_DontCreateNativeWidgetSiblings);
    auto application = TRY(Application::create(arguments));

    auto base = ak_string_from_qstring(qEnvironmentVariable("HUB_HIBERNATION_CONSUMER_BASE"));
    if (base.is_empty())
        return Error::from_string_literal("HUB_HIBERNATION_CONSUMER_BASE is required");
    auto fixture_mode = ak_string_from_qstring(qEnvironmentVariable("HUB_HIBERNATION_MODE"));
    bool reload_capture_fixture = fixture_mode == "reload-capture"sv || fixture_mode == "reload-capture-bypass"sv;

    ChromeStyle::install_application_style();
    SystemAppearance::the().apply_interface_theme(Application::settings().appearance().interface_theme);

    if (fixture_mode == "restart-wake"sv) {
        bool tab_id_is_valid = false;
        auto expected_tab_id = qEnvironmentVariable("HUB_HIBERNATION_EXPECTED_TAB").toLongLong(&tab_id_is_valid);
        auto expected_incarnation = ak_string_from_qstring(qEnvironmentVariable("HUB_HIBERNATION_EXPECTED_INCARNATION"));
        if (!tab_id_is_valid || expected_tab_id <= 0 || expected_incarnation.is_empty())
            return Error::from_string_literal("The restart-wake fixture requires the exact persisted tab identity");

        auto* window = application->restore_previous_session({});
        if (!window)
            return Error::from_string_literal("The native session store did not restore the prior window");
        auto id = static_cast<WebView::SessionTabId>(expected_tab_id);
        auto identity = TRY(window->session().logical_tab_identity(id));
        auto const* record = window->session().tab_model().tab(id);
        BrowserWindowTabTestHarness harness(*window);
        auto* candidate = harness.tab(id);
        auto expected_url = parse_url(MUST(String::formatted("{}/hibernation-live", base)));
        if (!identity.has_value() || identity->incarnation != expected_incarnation || !record || !candidate
            || record->url != expected_url || record->pinned || record->lifecycle != WebView::TabLifecycle::Dormant
            || candidate->is_loaded() || candidate == window->current_tab())
            return Error::from_string_literal("The exact prior candidate was not restored as an unselected deferred tab");

        outln("HIBERNATION_RESTART_DORMANT tab={} incarnation={}", id, identity->incarnation);
        std::fflush(stdout);
        if (!await_fixture_ack('A'))
            return Error::from_string_literal("The restart fixture did not receive its no-request-before-activation acknowledgement");
        Vector<BrowserWindowTabTestHarness::Step> restart_steps;
        restart_steps.append({ "explicitly activate the restored deferred candidate", [] { return true; }, [&] {
                                  auto* restored = harness.tab(id);
                                  VERIFY(restored);
                                  window->activate_tab(window->tab_index(restored));
                              } });
        restart_steps.append({ "restart wake first script sees v1", [&] {
                                  if (harness.fail_if_wake_failed_closed(id))
                                      return false;
                                  return harness.title_is(id, "hibernation-seen:v1"sv);
                              }, [&] {
                                  auto* restored = harness.tab(id);
                                  harness.expect(restored && restored->view().web_content_pid() > 0,
                                      "the restarted candidate completed its Hub-owned wake"sv);
                                  outln("HIBERNATION_RESTART_TITLE hibernation-seen:v1");
                                  outln("HIBERNATION_RESTART_WAKE_LIVE pid={}", restored ? restored->view().web_content_pid() : 0);
                                  std::fflush(stdout);
                              } });
        harness.run(move(restart_steps), "PASS: clean restart kept the exact candidate dormant until activation and restored sessionStorage before its first script."sv);
        return application->execute();
    }

    if (fixture_mode == "restart-source"sv)
        Application::settings().set_restore_previous_session(true);

    Vector<URL::URL> initial_urls;
    initial_urls.append(parse_url(MUST(String::formatted("{}/a", base))));
    auto& window = application->new_window(initial_urls, {}, BrowserWindow::IsPopupWindow::No, WebView::IsPrivate::No, {}, ShowWindow::Yes);
    bool loading_fixture = fixture_mode == "loading"sv;
    auto background_url = parse_url(MUST(String::formatted("{}/{}", base, loading_fixture ? "pending-get"sv : "hibernation-live"sv)));
    auto* background = window.try_new_tab_from_url(background_url,
        Web::HTML::ActivateTab::No, BrowserWindow::TabLocation::end());
    if (!background)
        return Error::from_string_literal("Unable to create the background hibernation fixture tab");
    auto id = background->logical_tab_id();
    if (!id)
        return Error::from_string_literal("The background fixture tab has no logical identity");
    auto identity = TRY(window.session().logical_tab_identity(id));
    if (!identity.has_value())
        return Error::from_string_literal("The background fixture tab has no persisted incarnation");

    auto* harness = new BrowserWindowTabTestHarness(window);
    Vector<BrowserWindowTabTestHarness::Step> steps;
    if (loading_fixture) {
        steps.append({ "wait for the first background GET", [&] {
                          return background->pending_initial_get_for_hibernation() == background_url;
                      }, [&] {
                          outln("HIBERNATION_WAIT_FOR_PENDING_GET");
                          std::fflush(stdout);
                          if (!await_fixture_ack('A')) {
                              harness->expect(false, "server did not receive the first GET"sv);
                              return;
                          }
                          auto pending = background->pending_initial_get_for_hibernation();
                          auto snapshot = background->view().session_history_snapshot();
                          if (!snapshot.has_value()) {
                              harness->expect(false, "missing history snapshot for pending GET"sv);
                              return;
                          }
                          outln("HIBERNATION_LOADING_HISTORY: pending={} entries={} first={}", pending.has_value(), snapshot->entries.size(),
                              snapshot->entries.is_empty() ? String {} : snapshot->entries.first().url.serialize());
                          auto reason = window.hibernation_eligibility(id, BrowserWindow::HibernationRequest::Manual);
                          outln("HIBERNATION_LOADING_ADMISSION: {} foreground_pid={} background_pid={}",
                              WebView::TabHibernationPolicy::reason_description(reason), window.current_tab()->view().web_content_pid(), background->view().web_content_pid());
                          QObject::connect(window.statusBar(), &QStatusBar::messageChanged, &window, [](QString const& message) {
                              outln("HIBERNATION_BATCH_STATUS: {}", ak_string_from_qstring(message));
                              std::fflush(stdout);
                          });
                          window.hibernate_background_tabs();
                      } });
        steps.append({ "activate the deferred tab with its original URL", [&] {
                          auto* candidate = harness->tab(id);
                          auto const* record = window.session().tab_model().tab(id);
                          return candidate && !candidate->is_loaded() && record && record->lifecycle == WebView::TabLifecycle::Hibernated;
                      }, [&] {
                          auto* candidate = harness->tab(id);
                          harness->expect(candidate != window.current_tab() && candidate->url() == background_url, "hibernation lost the pending GET or changed selection"sv);
                          window.activate_tab(window.tab_index(candidate));
                      } });
        steps.append({ "fresh GET completes after activation", [&] { return harness->title_is(id, "Awake pending GET"sv); }, {} });
        harness->run(move(steps), "PASS: manual background hibernation retained the pending GET until explicit wake."sv);
        return application->execute();
    }
    pid_t cycle_one_pid { 0 };
    pid_t cycle_two_pid { 0 };
    u64 cycle_one_source_ui_epoch { 0 };
    u64 cycle_two_source_ui_epoch { 0 };

    steps.append({ "initial source script observes empty sessionStorage and seeds v1", [&] {
                      auto* active = window.tab_at(0);
                      return active && active->is_loaded() && active->view().web_content_pid() > 0
                          && harness->title_is(id, "hibernation-seen:MISSING"sv);
                  }, [&] {
                      auto* active = window.tab_at(0);
                      auto* candidate = harness->tab(id);
                      VERIFY(active && candidate);
                      auto active_pid = active->view().web_content_pid();
                      auto candidate_pid = candidate->view().web_content_pid();
                      harness->expect(active_pid > 0 && candidate_pid > 0 && active_pid != candidate_pid,
                          "same-origin tab sharing is disabled and the active/candidate pages use distinct renderer processes"sv);
                      harness->expect(window.current_tab() == active, "the ordinary tab remains selected while the candidate is backgrounded"sv);
                      outln("HIBERNATION_PROCESS_ISOLATION active_pid={} candidate_pid={}", active_pid, candidate_pid);
                      std::fflush(stdout);
                  } });
    if (reload_capture_fixture) {
        steps.append({ "issue a native browser UI reload for the candidate", [&] {
                          return harness->title_is(id, "hibernation-seen:MISSING"sv);
                      }, [&] {
                          auto* candidate = harness->tab(id);
                          VERIFY(candidate);
                          window.activate_tab(window.tab_index(candidate));
                          auto bypass_cache = fixture_mode == "reload-capture-bypass"sv ? WebView::BypassCache::Yes : WebView::BypassCache::No;
                          candidate->view().reload(bypass_cache);
                      } });
        steps.append({ "reload response ran author script before capture", [&] {
                          return harness->title_is(id, "hibernation-seen:v1"sv);
                      }, [&] {
                          auto* active = window.tab_at(0);
                          VERIFY(active);
                          auto* candidate = harness->tab(id);
                          VERIFY(candidate);
                          outln("HIBERNATION_UI_RELOAD_DONE bypass_cache={} pid={}", fixture_mode == "reload-capture-bypass"sv, candidate->view().web_content_pid());
                          std::fflush(stdout);
                          window.activate_tab(window.tab_index(active));
                      } });
    }
    steps.append({ "request cycle one durable capture through Hub", [&] {
                      return harness->title_is(id, reload_capture_fixture ? "hibernation-seen:v1"sv : "hibernation-seen:MISSING"sv);
                  }, [&] {
                      auto* candidate = harness->tab(id);
                      VERIFY(candidate && candidate->is_loaded());
                      auto const* record = window.session().tab_model().tab(id);
                      VERIFY(record && record->lifecycle == WebView::TabLifecycle::Live);
                      cycle_one_source_ui_epoch = record->generation;
                      harness->expect(cycle_one_source_ui_epoch > 0, "cycle one begins at a live local UI epoch"sv);
                      cycle_one_pid = candidate->view().web_content_pid();
                      harness->expect(cycle_one_pid > 0, "source renderer PID is available before cycle one"sv);
                      harness->capture_background_tab(id);
                  } });
    steps.append({ "cycle one is durably Hibernated and source host is gone", [&] {
                      auto const* record = window.session().tab_model().tab(id);
                      auto* candidate = harness->tab(id);
                      return record && record->lifecycle == WebView::TabLifecycle::Hibernated && candidate && !candidate->is_loaded();
                  }, [&] {
                      auto const* record = window.session().tab_model().tab(id);
                      harness->expect(record && record->generation == cycle_one_source_ui_epoch + 1, "cycle one advances the local UI epoch for the hibernation transition"sv);
                      outln("HIBERNATION_CYCLE_1_DURABLE tab={} incarnation={} source_pid={} ui_epoch={}", id, identity->incarnation, cycle_one_pid, cycle_one_source_ui_epoch);
                      std::fflush(stdout);
                      if (fixture_mode == "restart-source"sv)
                          return;
                      if (fixture_mode == "http-failure"sv) {
                          outln("HIBERNATION_HTTP_FAILURE_ARM_WAIT");
                          std::fflush(stdout);
                          if (!await_fixture_ack('F')) {
                              harness->expect(false, "Python armed the one-shot HTTP 500 before candidate activation"sv);
                              return;
                          }
                      }
                      QTimer::singleShot(1000, &window, [harness, &window, id] {
                          auto* candidate = harness->tab(id);
                          VERIFY(candidate);
                          window.activate_tab(window.tab_index(candidate));
                      });
                  } });
    if (fixture_mode == "http-failure"sv) {
        pid_t failed_wake_pid { 0 };
        steps.append({ "failed wake child is selected", [&] {
                          auto* candidate = harness->tab(id);
                          return candidate && candidate->is_loaded() && candidate->view().web_content_pid() > 0
                              && candidate->view().web_content_pid() != cycle_one_pid;
                      }, [&] {
                          auto* candidate = harness->tab(id);
                          VERIFY(candidate);
                          failed_wake_pid = candidate->view().web_content_pid();
                          outln("HIBERNATION_FAILURE_WAKE_CHILD pid={}", failed_wake_pid);
                          std::fflush(stdout);
                      } });
        steps.append({ "HTTP 500 fails closed with its candidate retained", [&] {
                          auto* candidate = harness->tab(id);
                          if (!candidate || !candidate->is_loaded())
                              return false;
                          if (harness->title_is(id, "hibernation-error-body-executed"sv)) {
                              harness->expect(false, "the controlled HTTP 500 body must not execute author script"sv);
                              return false;
                          }
                          auto const& view = candidate->view();
                          return view.tab_restore_disposition() == WebView::TabRestoreDisposition::FailedClosed
                              && view.candidate_wake_retry_ready();
                      }, [&] {
                          auto* candidate = harness->tab(id);
                          auto const* record = window.session().tab_model().tab(id);
                          VERIFY(candidate);
                          harness->expect(record && record->lifecycle == WebView::TabLifecycle::Failed,
                              "the failed wake remains visibly failed until explicit retry"sv);
                          outln("HIBERNATION_RETRY_READY tab={} incarnation={} failed_pid={}", id, identity->incarnation, failed_wake_pid);
                          std::fflush(stdout);
                          if (!await_fixture_ack('R')) {
                              harness->expect(false, "Python verified the retained candidate payload before explicit retry"sv);
                              return;
                          }
                          if (!harness->retry_candidate_wake(id))
                              harness->expect(false, "Retry Restore rejected the exact retry-ready candidate"sv);
                      } });
        steps.append({ "explicit retry first script sees original v1", [&] {
                          if (harness->fail_if_wake_failed_closed(id))
                              return false;
                          return harness->title_is(id, "hibernation-seen:v1"sv);
                      }, [&] {
                          auto* candidate = harness->tab(id);
                          VERIFY(candidate);
                          outln("HIBERNATION_FAILURE_RETRY_TITLE hibernation-seen:v1");
                          outln("HIBERNATION_FAILURE_RETRY_LIVE pid={}", candidate->view().web_content_pid());
                          std::fflush(stdout);
                      } });
        harness->run(move(steps), "PASS: a failed native wake preserved its candidate and explicit Retry Restore restored sessionStorage before the first script."sv);
        return application->execute();
    }
    if (fixture_mode != "restart-source"sv)
        steps.append({ "wake one first script sees preserved storage", [&] {
                      if (harness->fail_if_wake_failed_closed(id))
                          return false;
                      auto* candidate = harness->tab(id);
                      return candidate && candidate->is_loaded() && !candidate->is_loading()
                          && harness->title_is(id, reload_capture_fixture ? "hibernation-seen:v2"sv : "hibernation-seen:v1"sv);
                  }, [&] {
                      // This success callback runs only after the predicate observed the exact title.
                      outln("HIBERNATION_WAKE_1_TITLE hibernation-seen:{}", reload_capture_fixture ? "v2"sv : "v1"sv);
                      auto const* record = window.session().tab_model().tab(id);
                      auto* candidate = harness->tab(id);
                      harness->expect(record && record->lifecycle == WebView::TabLifecycle::Live && record->generation == cycle_one_source_ui_epoch + 2,
                          "cycle one wake advances the local UI epoch once from the hibernated epoch"sv);
                      harness->expect(candidate && candidate->view().web_content_pid() > 0,
                          "cycle one wake has a published renderer PID"sv);
                      outln("HIBERNATION_WAKE_1_LIVE pid={}", candidate->view().web_content_pid());
                      std::fflush(stdout);
                      auto* active = window.tab_at(0);
                      VERIFY(active);
                      window.activate_tab(window.tab_index(active));
                      candidate = harness->tab(id);
                      VERIFY(candidate);
                      record = window.session().tab_model().tab(id);
                      VERIFY(record && record->lifecycle == WebView::TabLifecycle::Live);
                      cycle_two_source_ui_epoch = record->generation;
                      harness->expect(cycle_two_source_ui_epoch == cycle_one_source_ui_epoch + 2,
                          "cycle two starts from the exact live local UI epoch produced by cycle one wake"sv);
                      cycle_two_pid = candidate->view().web_content_pid();
                      harness->expect(cycle_two_pid > 0, "cycle two has a published source renderer PID"sv);
                      harness->capture_background_tab(id);
                  } });
    if (fixture_mode != "restart-source"sv) {
    steps.append({ "cycle two is durably Hibernated and source host is gone", [&] {
                      auto const* record = window.session().tab_model().tab(id);
                      auto* candidate = harness->tab(id);
                      auto const lifecycle = record ? record->lifecycle : WebView::TabLifecycle::Failed;
                      auto const hub_status = candidate && candidate->is_loaded() ? candidate->view().hibernation_status() : Hub::HibernationStatus::Idle;
                      auto const terminal_hub_status = hub_status == Hub::HibernationStatus::CommittedPendingRecovery || hub_status == Hub::HibernationStatus::RecoveryRequired;
                      auto const hub_message = candidate && candidate->is_loaded() ? candidate->view().hibernation_status_message() : String {};
                      auto const settled_without_hibernating = lifecycle == WebView::TabLifecycle::Live && hub_status == Hub::HibernationStatus::Idle;
                      auto const failed_lifecycle = lifecycle == WebView::TabLifecycle::Failed;
                      if (terminal_hub_status || settled_without_hibernating || failed_lifecycle) {
                          outln("HIBERNATION_FIXTURE_CYCLE_2_FAILED hub_status={} lifecycle={} hub_message={} window_message={}",
                              static_cast<unsigned>(hub_status), static_cast<unsigned>(lifecycle), hub_message, ak_string_from_qstring(window.statusBar()->currentMessage()));
                          std::fflush(stdout);
                          harness->expect(false, "cycle two hibernation ended without durable release"sv);
                          return false;
                      }
                      return record && record->lifecycle == WebView::TabLifecycle::Hibernated && candidate && !candidate->is_loaded();
                  }, [&] {
                      auto const* record = window.session().tab_model().tab(id);
                      harness->expect(record && record->generation == cycle_two_source_ui_epoch + 1, "cycle two advances the local UI epoch for the hibernation transition"sv);
                      outln("HIBERNATION_CYCLE_2_DURABLE tab={} incarnation={} source_pid={} ui_epoch={}", id, identity->incarnation, cycle_two_pid, cycle_two_source_ui_epoch);
                      std::fflush(stdout);
                      QTimer::singleShot(1000, &window, [harness, &window, id] {
                          auto* candidate = harness->tab(id);
                          VERIFY(candidate);
                          window.activate_tab(window.tab_index(candidate));
                      });
                  } });
    steps.append({ "wake two first script sees preserved storage", [&] {
                      if (harness->fail_if_wake_failed_closed(id))
                          return false;
                      return harness->title_is(id, reload_capture_fixture ? "hibernation-seen:v3"sv : "hibernation-seen:v2"sv);
                  }, [&] {
                      // This success callback runs only after the predicate observed the exact title.
                      outln("HIBERNATION_WAKE_2_TITLE hibernation-seen:{}", reload_capture_fixture ? "v3"sv : "v2"sv);
                      auto const* record = window.session().tab_model().tab(id);
                      auto* candidate = harness->tab(id);
                      harness->expect(record && record->lifecycle == WebView::TabLifecycle::Live && record->generation == cycle_two_source_ui_epoch + 2,
                          "cycle two wake advances the local UI epoch once from the hibernated epoch"sv);
                      harness->expect(candidate && candidate->view().web_content_pid() > 0,
                          "cycle two wake has a published renderer PID"sv);
                      outln("HIBERNATION_WAKE_2_LIVE pid={}", candidate->view().web_content_pid());
                      std::fflush(stdout);
                  } });
    }
    if (fixture_mode == "restart-source"sv)
        harness->run(move(steps), "HIBERNATION_RESTART_SOURCE_READY"sv);
    else
        harness->run(move(steps));
    return application->execute();
}
