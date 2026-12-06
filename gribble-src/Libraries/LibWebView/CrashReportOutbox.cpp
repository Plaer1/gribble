/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/NeverDestroyed.h>
#include <LibWebView/CrashReportOutbox.h>

namespace WebView {

static constexpr auto expiry_interval = AK::Duration::from_seconds(60 * 60);

CrashReportOutbox& CrashReportOutbox::the()
{
    static NeverDestroyed<CrashReportOutbox> outbox;
    return *outbox;
}

CrashReportOutbox::CrashReportOutbox(CrashReportStore& store)
    : m_store(store)
{
}

void CrashReportOutbox::send(Vector<Report>)
{
    // Ignore legacy queued requests. No old send state is resumed in this fork.
}

Optional<String> CrashReportOutbox::send_from_review(CrashReportReview&, String const&, Optional<String> const&)
{
    return "Crash reports stay on this device. Open a Gribble issue draft if you choose to report this crash."_string;
}

void CrashReportOutbox::remove(ReadonlySpan<ByteString> names)
{
    for (auto const& name : names) {
        if (auto result = m_store.remove_report(name); result.is_error())
            warnln("Could not delete crash report {}: {}", name, result.error());
    }
    reports_changed();
}

void CrashReportOutbox::discard_all()
{
    if (auto result = m_store.remove_all_reports(); result.is_error())
        warnln("Could not delete crash reports: {}", result.error());
    reports_changed();
}

size_t CrashReportOutbox::waiting_report_count() const
{
    auto names = m_store.pending_report_names();
    if (names.is_error())
        return 0;
    return names.value().size();
}

void CrashReportOutbox::start_removing_expired_reports()
{
    VERIFY(!m_expiry_timer);
    m_expiry_timer = Core::Timer::create_repeating(expiry_interval, [this] { remove_expired_reports(); });
    m_expiry_timer->start();
}

void CrashReportOutbox::remove_expired_reports()
{
    if (auto result = m_store.remove_expired_reports(); result.is_error())
        warnln("Could not remove expired crash reports: {}", result.error());
    reports_changed();
}

void CrashReportOutbox::reports_changed()
{
    for (auto& observer : m_observers)
        observer.crash_reports_changed();
}

void CrashReportOutbox::add_observer(Badge<CrashReportOutboxObserver>, CrashReportOutboxObserver& observer)
{
    m_observers.append(observer);
}

void CrashReportOutbox::remove_observer(Badge<CrashReportOutboxObserver>, CrashReportOutboxObserver& observer)
{
    m_observers.remove_first_matching([&](auto& candidate) { return &candidate == &observer; });
}

CrashReportOutboxObserver::CrashReportOutboxObserver()
{
    CrashReportOutbox::the().add_observer({}, *this);
}

CrashReportOutboxObserver::~CrashReportOutboxObserver()
{
    CrashReportOutbox::the().remove_observer({}, *this);
}

}
