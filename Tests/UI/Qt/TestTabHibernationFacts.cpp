/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/Assertions.h>
#include <AK/Vector.h>
#include <LibMain/Main.h>
#include <LibURL/Parser.h>
#include <LibWebView/TabModel.h>
#include <UI/Qt/Application.h>
#include <UI/Qt/BrowserWindow.h>
#include <UI/Qt/Tab.h>
#include <UI/Qt/TabHibernationFacts.h>

#include <QApplication>
#include <QCoreApplication>
#include <QTimer>

static void verify_form_activity_is_observation_only()
{
    using Aggregate = Web::HTML::FormStructureObservation::ActivityAggregate;
    using State = Ladybird::TabHibernationFacts::State;
    Ladybird::TabHibernationFacts::Observation observation;
    observation.dirty_edits = State::Unknown;

    Optional<Aggregate> absent;
    Ladybird::TabHibernationFacts::update_form_activity(observation, absent);
    VERIFY(observation.dirty_edits == State::Unknown);

    Optional<Aggregate> clean { Aggregate { .status = Aggregate::Status::CompleteClean } };
    Ladybird::TabHibernationFacts::update_form_activity(observation, clean);
    VERIFY(observation.dirty_edits == State::Inactive);
    VERIFY(!observation.may_dispose_page());

    Optional<Aggregate> dirty { Aggregate { .status = Aggregate::Status::CompleteDirty } };
    Ladybird::TabHibernationFacts::update_form_activity(observation, dirty);
    VERIFY(observation.dirty_edits == State::Active);
    VERIFY(!observation.may_dispose_page());

    Optional<Aggregate> protected_result { Aggregate { .status = Aggregate::Status::Protected } };
    Ladybird::TabHibernationFacts::update_form_activity(observation, protected_result);
    VERIFY(observation.dirty_edits == State::Unsupported);
    VERIFY(!observation.may_dispose_page());
}

ErrorOr<int> ladybird_main(Main::Arguments arguments)
{
    verify_form_activity_is_observation_only();
    QCoreApplication::setAttribute(Qt::AA_DontCreateNativeWidgetSiblings);
    auto application = TRY(Ladybird::Application::create(arguments));
    if (application->should_exit_after_profile_coordination())
        return Error::from_string_literal("Facts fixture unexpectedly coordinated to another process");

    auto blank = URL::Parser::basic_parse("about:blank"sv);
    if (!blank.has_value())
        return Error::from_string_literal("Unable to parse fixture URL");
    auto blank_url = blank.release_value();
    Vector<URL::URL> initial_urls;
    initial_urls.append(blank_url);
    auto& first_window = application->new_window(initial_urls);
    auto& second_window = application->new_window(initial_urls);

    auto* timeout = new QTimer(&first_window);
    timeout->setSingleShot(true);
    timeout->start(30000);
    QObject::connect(timeout, &QTimer::timeout, &first_window, [] {
        VERIFY_NOT_REACHED();
    });

    auto* poll = new QTimer(&first_window);
    poll->setInterval(25);
    QObject::connect(poll, &QTimer::timeout, &first_window, [&, timeout, poll] {
        auto* first_tab = first_window.current_tab();
        auto* second_tab = second_window.current_tab();
        if (!first_tab || !second_tab || !first_tab->is_loaded() || !second_tab->is_loaded() || first_tab->is_loading() || second_tab->is_loading())
            return;

        auto& session = first_window.session();
        VERIFY(&session == &second_window.session());
        auto& model = session.tab_model();
        auto first_id = first_tab->logical_tab_id();
        auto second_id = second_tab->logical_tab_id();
        VERIFY(first_id != second_id);
        auto first_window_id = first_window.session_window_id();
        auto second_window_id = second_window.session_window_id();
        VERIFY(first_window_id.has_value() && second_window_id.has_value());
        VERIFY(model.active_tab(first_window_id.value()) == first_id);
        VERIFY(model.active_tab(second_window_id.value()) == second_id);

        auto initial_host_count = session.tab_host_registry().host_count();
        auto initial_lifecycle = model.lifecycle_counts();
        auto initial_revision = model.revision();
        auto first_facts = Ladybird::TabHibernationFacts::observe(session, first_id);
        auto second_facts = Ladybird::TabHibernationFacts::observe(session, second_id);
        VERIFY(first_facts.active_in_any_window == Ladybird::TabHibernationFacts::State::Active);
        VERIFY(second_facts.active_in_any_window == Ladybird::TabHibernationFacts::State::Active);
        VERIFY(first_facts.selected_in_any_window == Ladybird::TabHibernationFacts::State::Active);
        VERIFY(second_facts.selected_in_any_window == Ladybird::TabHibernationFacts::State::Active);
        VERIFY(first_facts.pinned == Ladybird::TabHibernationFacts::State::Inactive);
        VERIFY(first_facts.loading == Ladybird::TabHibernationFacts::State::Inactive);
        VERIFY(first_facts.audible != Ladybird::TabHibernationFacts::State::Unknown);
        VERIFY(first_facts.beforeunload_or_modal != Ladybird::TabHibernationFacts::State::Unknown);
        VERIFY(first_facts.devtools == Ladybird::TabHibernationFacts::State::Unknown);
        VERIFY(first_facts.capture_or_call == Ladybird::TabHibernationFacts::State::Unknown);
        VERIFY(first_facts.participant_inventory == Ladybird::TabHibernationFacts::State::Unknown);
        VERIFY(first_facts.contains_unknowns());
        VERIFY(!first_facts.may_dispose_page());

        MUST(model.set_pinned(first_id, true));
        auto pinned_facts = Ladybird::TabHibernationFacts::observe(session, first_id);
        VERIFY(pinned_facts.pinned == Ladybird::TabHibernationFacts::State::Active);
        MUST(model.set_pinned(first_id, false));

        VERIFY(session.session_store);
        auto missing_host_id = MUST(session.session_store->reserve_untracked_tab_id());
        MUST(model.insert_tab({
            .id = missing_host_id,
            .window_id = first_window_id.value(),
            .title = "Logical row without host"_string,
            .url = blank_url,
            .lifecycle = WebView::TabLifecycle::Dormant,
        }));
        auto missing_host_facts = Ladybird::TabHibernationFacts::observe(session, missing_host_id);
        VERIFY(missing_host_facts.lifecycle == WebView::TabLifecycle::Dormant);
        VERIFY(missing_host_facts.loading == Ladybird::TabHibernationFacts::State::Unknown);
        VERIFY(missing_host_facts.contains_unknowns());
        VERIFY(!missing_host_facts.may_dispose_page());

        VERIFY(session.tab_host_registry().host_count() == initial_host_count);
        VERIFY(model.lifecycle_counts().live_tab_count == initial_lifecycle.live_tab_count);
        VERIFY(model.lifecycle_counts().dormant_tab_count == initial_lifecycle.dormant_tab_count + 1);
        VERIFY(model.revision() == initial_revision + 3);
        outln("PASS: observation reports per-window active tabs and known browser facts, keeps missing or unsupported data unknown, and does not create or dispose hosts.");
        poll->stop();
        timeout->stop();
        QCoreApplication::exit(0);
    });
    poll->start();
    return application->execute();
}
