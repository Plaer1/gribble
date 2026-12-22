/*
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include "PairingTabs.h"
#include "Application.h"
#include "BrowserWindow.h"
#include "StringUtils.h"
#include "Tab.h"
#include "WebContentView.h"
#include <LibURL/Parser.h>
#include <QApplication>
#include <QDateTime>
#include <QEvent>
#include <QJsonArray>
#include <QJsonDocument>
#include <QPainter>
#include <QPointer>
#include <QRasterWindow>
#include <QTimer>
#include <QUuid>

namespace Ladybird {

// Native child surface above accelerated content. Only verified renderer
// targets become vertices; never synthesize page input or move the OS pointer.
class PairingTabs::Cursor final : public QRasterWindow {
public:
    Cursor(WebContentView& view, QWindow& surface)
        : QRasterWindow(&surface)
        , m_view(&view)
    {
        setFlags(Qt::SubWindow | Qt::WindowTransparentForInput | Qt::WindowDoesNotAcceptFocus);
        auto format = requestedFormat();
        format.setAlphaBufferSize(8);
        setFormat(format);
        view.installEventFilter(this);
        connect(&view, &WebContentView::crash_overlay_changed, this, &Cursor::dismiss);
        m_timeout.setSingleShot(true);
        connect(&m_timeout, &QTimer::timeout, this, &Cursor::dismiss);
        connect(&view, &QObject::destroyed, this, &Cursor::dismiss);
    }

    bool tracks(WebContentView& view) const { return m_view == &view; }

    void mark(QPoint point)
    {
        m_points.append(point);
        if (m_points.size() > 8)
            m_points.removeFirst();
        m_bounds = m_points.boundingRect().adjusted(-10, -10, 32, 28).intersected(m_view->rect());
        auto origin = parent()->mapFromGlobal(m_view->mapToGlobal(m_bounds.topLeft()));
        setGeometry(QRect(origin, m_bounds.size()));
        m_painted = false;
        show();
        update();
        m_timeout.start(3500);
    }

    bool ready() const { return m_view && m_painted && isExposed(); }

    void dismiss()
    {
        m_view.clear();
        hide();
        deleteLater();
    }

private:
    bool eventFilter(QObject*, QEvent* event) override
    {
        if (event->type() == QEvent::Hide || event->type() == QEvent::Resize || event->type() == QEvent::Move || event->type() == QEvent::WindowDeactivate)
            dismiss();
        return false;
    }

    void paintEvent(QPaintEvent*) override
    {
        if (!m_view || m_points.isEmpty())
            return;
        QPainter painter(this);
        if (!painter.isActive())
            return;
        painter.setCompositionMode(QPainter::CompositionMode_Source);
        painter.fillRect(QRect(QPoint(), size()), Qt::transparent);
        painter.setCompositionMode(QPainter::CompositionMode_SourceOver);
        painter.setRenderHint(QPainter::Antialiasing);
        painter.translate(-m_bounds.topLeft());
        QColor amber(255, 194, 48);
        painter.setPen(QPen(Qt::black, 4));
        painter.drawPolyline(m_points);
        painter.setPen(QPen(amber, 2));
        painter.drawPolyline(m_points);
        painter.translate(m_points.last());
        painter.setPen(QPen(Qt::black, 2));
        painter.setBrush(amber);
        painter.drawPolygon(QPolygon { { 0, 0 }, { 6, 21 }, { 10, 14 }, { 19, 12 } });
        m_painted = true;
    }

    QPointer<WebContentView> m_view;
    QTimer m_timeout;
    QRect m_bounds;
    QPolygon m_points;
    bool m_painted { false };
};

void PairingTabs::clear_cursor()
{
    if (m_cursor)
        m_cursor->dismiss();
    m_cursor.clear();
}

static QJsonObject pairing_failure(QString const& code)
{
    return { { "state", "failed" }, { "error", QJsonObject { { "code", code }, { "message", code }, { "retryable", false } } } };
}

static QJsonObject pairing_success(QJsonObject const& result)
{
    return { { "state", "succeeded" }, { "result", result } };
}

static bool ordinary_window(BrowserWindow const* window)
{
    return window && window->isVisible() && window->is_private() == WebView::IsPrivate::No;
}

static bool ordinary_page(Tab const& tab)
{
    if (!tab.is_loaded() || !tab.isEnabled() || tab.is_in_report_review() || tab.is_loading() || tab.url_is_hidden())
        return false;
    auto const& view = tab.view();
    auto const& url = view.url();
    auto id = view.pairing_document();
    return id.namespace_id && id.local_id && view.is_private() == WebView::IsPrivate::No && view.view_id() && !view.crash_overlay_active()
        && !view.is_loading() && url == view.displayed_url() && url.scheme().is_one_of("https"sv, "http"sv) && !url.includes_credentials();
}

// Invalidate even on a same-URL reload. Never recycle a handle on a
// replacement view, moved tab, or return to an earlier document.
struct PairingTabs::Target final : QObject {
    Target(PairingTabs& owner, BrowserWindow& browser, Tab& page)
        : QObject(&owner)
        , window(&browser)
        , tab(&page)
        , view(&page.view())
        , view_id(view->view_id())
        , url(page.url())
        , document_id(view->pairing_document())
    {
        page.installEventFilter(this);
        connect(&page, &Tab::url_changed, this, [this] { invalid = true; });
        connect(&page, &Tab::loading_changed, this, [this] { invalid = true; });
        connect(view.data(), &WebContentView::crash_overlay_changed, this, [this] { invalid = true; });
        listener = view->add_navigation_listener({
            .on_load_start = [this](auto const&) { invalid = true; },
            .on_load_finish = [this](auto const&) { invalid = true; },
        });
    }

    ~Target() override
    {
        if (view)
            view->remove_navigation_listener(listener);
    }

    bool eventFilter(QObject*, QEvent* event) override
    {
        if (event->type() == QEvent::ParentChange)
            invalid = true;
        return false;
    }

    bool current() const
    {
        return !invalid && ordinary_window(window) && tab && view && window->tab_index(tab) >= 0
            && ordinary_page(*tab) && &tab->view() == view && view->view_id() == view_id && tab->url() == url && document_id == view->pairing_document();
    }

    QPointer<BrowserWindow> window;
    QPointer<Tab> tab;
    QPointer<WebContentView> view;
    u64 view_id;
    URL::URL url;
    Web::HTML::CrossProcessId document_id;
    QHash<QString, QString> elements;
    u64 listener;
    bool invalid { false };
    QString handle { QUuid::createUuid().toString(QUuid::Id128) };
    QString document { QUuid::createUuid().toString(QUuid::Id128) };
};

QStringList PairingTabs::capabilities() const
{
    return { "tabs.list", "tabs.create", "page.navigate", "tabs.activate", "tabs.close", "page.inspect", "page.click", "page.type", "page.scroll" };
}

PairingTabs::Target* PairingTabs::resolve(QJsonObject const& command) const
{
    if (m_binding.isEmpty() || command["binding"].toString() != m_binding || command["policy"].toInteger() != m_policy
        || command["deadline"].toInteger() <= QDateTime::currentMSecsSinceEpoch())
        return nullptr;
    auto* target = m_targets.value(command["params"].toObject()["tab"].toString());
    return target && target->current() ? target : nullptr;
}

Tab* PairingTabs::resolve_document(QJsonObject const& command) const
{
    auto* target = resolve(command);
    if (!target || command["params"].toObject()["document"].toString() != target->document)
        return nullptr;
    return target->tab;
}

QJsonObject PairingTabs::describe(Target const& target) const
{
    auto methods = capabilities();
    if (m_downloads_enabled)
        methods.append("downloads.start");
    return { { "tab", target.handle }, { "document", target.document }, { "title", target.tab->document_title().left(512) },
        { "url", qstring_from_ak_string(target.url.serialize()) }, { "capabilities", QJsonArray::fromStringList(methods) } };
}

void PairingTabs::set_scope(QJsonObject const& command)
{
    bool changed = m_binding != command["binding"].toString() || m_policy != command["policy"].toInteger();
    m_binding = command["binding"].toString();
    m_policy = command["policy"].toInteger();
    for (auto it = m_targets.begin(); it != m_targets.end();) {
        auto* target = it.value();
        if (changed || !target->current()) {
            it = m_targets.erase(it);
            delete target;
        } else {
            ++it;
        }
    }
}

QJsonObject PairingTabs::list_tabs(QJsonObject const& command)
{
    set_scope(command);
    QHash<Tab*, Target*> existing;
    for (auto* target : m_targets)
        existing.insert(target->tab, target);
    QJsonArray tabs;
    qsizetype remaining = 64 * 1024 - 32;
    for (auto* widget : QApplication::topLevelWidgets()) {
        auto* window = qobject_cast<BrowserWindow*>(widget);
        if (!ordinary_window(window))
            continue;
        window->for_each_tab([&](Tab& tab) {
            if (remaining < 0 || !ordinary_page(tab))
                return;
            auto* target = existing.value(&tab);
            if (!target) {
                target = new Target(*this, *window, tab);
                m_targets.insert(target->handle, target);
            }
            auto item = describe(*target);
            remaining -= QJsonDocument(item).toJson(QJsonDocument::Compact).size() + 1;
            tabs.append(item);
        });
        if (remaining < 0)
            return pairing_failure("failed");
    }
    return pairing_success({ { "tabs", tabs } });
}

void PairingTabs::navigate(QJsonObject const& command, std::function<bool()> may_act, std::function<void(QJsonObject)> done)
{
    auto address = ak_string_from_qstring(command["params"].toObject()["url"].toString());
    auto url = URL::Parser::basic_parse(address.bytes_as_string_view());
    if (!url.has_value() || !url->scheme().is_one_of("http"sv, "https"sv) || url->includes_credentials())
        return done(pairing_failure("denied"));
    if (QApplication::activeModalWidget())
        return done(pairing_failure("needs_foreground"));
    auto deadline = command["deadline"].toInteger();
    auto allowed = [may_act, deadline] { return may_act() && deadline > QDateTime::currentMSecsSinceEpoch(); };
    QPointer<BrowserWindow> window;
    QPointer<Tab> tab;
    Web::HTML::CrossProcessId source;
    bool create = command["method"] == "tabs.create";
    if (create) {
        set_scope(command);
        window = Application::the().non_private_window_if_any();
        if (!ordinary_window(window) || !allowed())
            return done(pairing_failure("needs_foreground"));
        // Only the newly created blank tab may use the zero source ID.
        tab = window->try_create_new_tab(Web::HTML::ActivateTab::Yes, BrowserWindow::TabLocation::end());
    } else {
        QPointer<Target> target = resolve(command);
        if (!target)
            return done(pairing_failure("stale_target"));
        tab = target->tab;
        window = target->window;
        source = target->document_id;
        if (tab->has_open_dialog() || tab->has_unsaved_user_input() || tab->view().needs_beforeunload_check())
            return done(pairing_failure("needs_foreground"));
        if (!target || !target->current())
            return done(pairing_failure("stale_target"));
    }
    auto uncertain = [] { return QJsonObject { { "state", "unknown_outcome" } }; };
    auto* hub = HubConnection::the_if_connected();
    if (!hub || !allowed() || !ordinary_window(window) || !tab || window->tab_index(tab) < 0 || !tab->is_loaded()
        || tab->view().is_private() != WebView::IsPrivate::No || !tab->view().view_id())
        return done(create ? uncertain() : pairing_failure("stale_target"));

    auto view_id = tab->view().view_id();
    auto request = ++tab->view().pairing_request;
    auto accepted = hub->try_view_pairing_navigate(view_id, request, source.namespace_id, source.local_id, url.release_value(), deadline);
    if (accepted.is_error())
        return done(uncertain());
    if (!accepted.value())
        return done(create ? uncertain() : pairing_failure("denied"));

    // Wait for the exact Hub commit, not just the next URL change. A
    // cancelled load or unrelated replacement cannot grant a new handle.
    auto* timer = new QTimer(this);
    connect(timer, &QTimer::timeout, this, [this, timer, allowed, deadline, done, window, tab, view_id, request, uncertain,
        binding = m_binding, policy = m_policy, started = false]() mutable {
        bool stale = deadline <= QDateTime::currentMSecsSinceEpoch() || binding != m_binding || policy != m_policy || !ordinary_window(window) || !tab
            || window->tab_index(tab) < 0 || !tab->is_loaded() || tab->view().view_id() != view_id
            || tab->view().pairing_request != request || tab->view().crash_overlay_active();
        if (!stale) {
            auto loading = tab->is_loading() || tab->view().is_loading();
            started |= loading;
            if (loading || (!started && tab->view().pairing_commit() != request))
                return;
        }
        timer->stop();
        timer->deleteLater();
        if (stale || !allowed() || tab->view().pairing_commit() != request || !ordinary_page(*tab))
            return done(uncertain());
        auto* target = new Target(*this, *window, *tab);
        m_targets.insert(target->handle, target);
        done(pairing_success(describe(*target)));
    });
    timer->start(100);
}

// Renderer replies are untrusted. Rebuild only the fields allowed by C1.
// Node IDs never leave the device and cannot be supplied by the controller.
static QJsonObject page_response(QByteArray const& bytes, bool inspection, QJsonObject const& metadata, QHash<QString, QString>& elements)
{
    auto response = QJsonDocument::fromJson(bytes).object();
    auto error = response["error"].toString();
    if (error == "stale_target" || error == "denied" || error == "unsupported" || error == "expired" || error == "failed")
        return pairing_failure(error);
    if (!inspection) {
        if (!response["ok"].toBool())
            return { { "state", "unknown_outcome" } };
        return pairing_success({ { "ok", true } });
    }
    if (!response["text"].isString() || !response["nodes"].isArray() || response["nodes"].toArray().size() > 256)
        return pairing_failure("failed");

    QJsonArray nodes;
    QHash<QString, QString> inspected;
    for (auto const& value : response["nodes"].toArray()) {
        auto node = value.toObject();
        auto id = node["element"].toString();
        if (!node["role"].isString() || !node["name"].isString() || !id.toULongLong() || QString::number(id.toULongLong()) != id)
            return pairing_failure("failed");
        auto token = QUuid::createUuid().toString(QUuid::Id128);
        inspected.insert(token, id);
        nodes.append(QJsonObject { { "element", token }, { "role", node["role"] }, { "name", node["name"] } });
    }
    QJsonObject result { { "tab", metadata["tab"] }, { "document", metadata["document"] }, { "title", metadata["title"] },
        { "url", metadata["url"] }, { "text", response["text"] }, { "nodes", nodes } };
    if (QJsonDocument(result).toJson(QJsonDocument::Compact).size() > 65536)
        return pairing_failure("failed");
    elements.swap(inspected);
    return pairing_success(result);
}

void PairingTabs::dispatch(QJsonObject const& command, std::function<bool()> may_act, std::function<void(QJsonObject)> done)
{
    auto allowed = [&] { return may_act() && command["deadline"].toInteger() > QDateTime::currentMSecsSinceEpoch(); };
    if (command["binding"].toString().isEmpty() || command["policy"].toInteger() < 1 || !allowed())
        return done(pairing_failure("denied"));
    auto method = command["method"].toString();
    if (!capabilities().contains(method))
        return done(pairing_failure("unsupported"));
    if (method != "page.click" && method != "page.type" && method != "page.inspect" && method != "tabs.list")
        clear_cursor();
    if (method == "tabs.create" || method == "page.navigate")
        return navigate(command, std::move(may_act), std::move(done));
    if (method == "tabs.list") {
        auto result = list_tabs(command);
        return done(allowed() ? result : pairing_failure("denied"));
    }
    QPointer<Target> target = resolve(command);
    if (!target)
        return done(pairing_failure("stale_target"));
    auto window = target->window;
    auto tab = target->tab;
    if (QApplication::activeModalWidget() || tab->has_open_dialog())
        return done(pairing_failure("needs_foreground"));

    if (method.startsWith("page.")) {
        if (resolve_document(command) != tab)
            return done(pairing_failure("stale_target"));
        bool inspection = method == "page.inspect";
        if (!inspection && (window->current_tab() != tab || !window->isActiveWindow()))
            return done(pairing_failure("needs_foreground"));
        auto params = command["params"].toObject();
        if (params.contains("cursor"))
            return done(pairing_failure("unsupported"));
        if (method == "page.click" || method == "page.type") {
            auto id = target->elements.value(params["element"].toString());
            if (id.isEmpty())
                return done(pairing_failure("stale_target"));
            params["element"] = id;
        }
        params.remove("tab");
        params.remove("document");
        auto* hub = HubConnection::the_if_connected();
        if (!hub || !allowed() || !target || !target->current())
            return done(pairing_failure("stale_target"));

        auto& view = tab->view();
        auto id = target->document_id;
        auto request = ++view.pairing_request;
        // PairingClient serializes commands and enforces a terminal timeout.
        // Late replies cannot replace the next command's handles.
        auto finish = [this, target, inspection, may_act, done, deadline = command["deadline"].toInteger()](String response) {
            if (!target || !may_act() || QDateTime::currentMSecsSinceEpoch() >= deadline || !target->current()) {
                if (inspection)
                    return done(pairing_failure("stale_target"));
                return done({ { "state", "unknown_outcome" } });
            }
            auto bytes = response.bytes_as_string_view();
            done(page_response(QByteArray::fromRawData(bytes.characters_without_null_termination(), bytes.length()), inspection, describe(*target), target->elements));
        };
        auto deadline = command["deadline"].toInteger();
        if (!inspection)
            deadline = qMin(deadline, QDateTime::currentMSecsSinceEpoch() + 1000);
        if (method == "page.click" || method == "page.type") {
            auto element = params.value("element");
            view.on_pairing_page_ready = [this, target, may_act, done, finish, deadline, method, params, request](String response) mutable {
                auto point = QJsonDocument::fromJson(qstring_from_ak_string(response).toUtf8()).object();
                auto x = point["x"].toInt(-1);
                auto y = point["y"].toInt(-1);
                if (x < 0 || y < 0 || !target || !target->current() || !may_act() || QDateTime::currentMSecsSinceEpoch() >= deadline)
                    return done(pairing_failure("stale_target"));
                auto& view = *target->view;
                auto zoom = view.zoom_level();
                auto position = QPointF(x * zoom, y * zoom).toPoint();
                auto* surface = view.windowHandle() ? view.windowHandle() : view.window()->windowHandle();
                if (!surface || !view.isVisible() || !view.rect().contains(position) || !target->window->isActiveWindow() || target->window->current_tab() != target->tab)
                    return done(pairing_failure("needs_foreground"));
                if (!m_cursor || !m_cursor->tracks(view)) {
                    clear_cursor();
                    m_cursor = new Cursor(view, *surface);
                }
                m_cursor->mark(position);
                params["targetX"] = x;
                params["targetY"] = y;
                params.remove("locate");
                // Allow a visible frame and a chance to pause before commit.
                QTimer::singleShot(150, this, [this, target, may_act, done, finish, deadline, method, params, request, zoom, cursor = m_cursor]() mutable {
                    auto* hub = HubConnection::the_if_connected();
                    if (!hub || !target || !target->current() || !may_act() || QDateTime::currentMSecsSinceEpoch() >= deadline
                        || target->view->pairing_request != request || target->view->zoom_level() != zoom)
                        return done(pairing_failure("stale_target"));
                    if (!cursor || cursor != m_cursor || !cursor->ready() || !target->window->isActiveWindow()
                        || target->window->current_tab() != target->tab || target->tab->has_open_dialog() || QApplication::activeModalWidget())
                        return done(pairing_failure("needs_foreground"));
                    auto& view = *target->view;
                    auto id = target->document_id;
                    view.on_pairing_page_ready = std::move(finish);
                    hub->async_view_pairing_page(view.view_id(), ++view.pairing_request, id.namespace_id, id.local_id, target->url, deadline,
                        ak_string_from_qstring(method), ak_string_from_qstring(QString::fromUtf8(QJsonDocument(params).toJson(QJsonDocument::Compact))));
                });
            };
            params = { { "element", element }, { "locate", true } };
        } else {
            view.on_pairing_page_ready = std::move(finish);
        }
        auto payload = QJsonDocument(params).toJson(QJsonDocument::Compact);
        hub->async_view_pairing_page(view.view_id(), request, id.namespace_id, id.local_id, target->url, deadline,
            ak_string_from_qstring(method), ak_string_from_qstring(QString::fromUtf8(payload)));
        return;
    }

    if (method == "tabs.close") {
        // Never use the native repeated-close escape hatch to override a
        // beforeunload veto. Leave unsaved pages for local confirmation.
        if (tab->has_unsaved_user_input() || tab->view().needs_beforeunload_check())
            return done(pairing_failure("needs_foreground"));
        if (!allowed() || !target || !target->current())
            return done(pairing_failure("stale_target"));
        window->request_to_close_tab(window->tab_index(tab));
        if (!allowed() || (window && tab && window->tab_index(tab) >= 0))
            return done({ { "state", "unknown_outcome" } });
        return done(pairing_success({ { "ok", true } }));
    }

    if (!allowed() || !target || !target->current())
        return done(pairing_failure("stale_target"));
    window->activate_tab(window->tab_index(tab));
    if (!allowed() || !target || !target->current() || window->current_tab() != tab)
        return done({ { "state", "unknown_outcome" } });
    window->raise();
    if (!allowed() || !target || !target->current() || window->current_tab() != tab)
        return done({ { "state", "unknown_outcome" } });
    window->activateWindow();
    if (!allowed() || !target || !target->current() || window->current_tab() != tab)
        return done({ { "state", "unknown_outcome" } });
    done(pairing_success(describe(*target)));
}

}
