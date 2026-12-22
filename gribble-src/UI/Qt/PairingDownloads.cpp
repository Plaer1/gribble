/*
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include "PairingDownloads.h"
#include "PairingTabs.h"
#include "RemoteDownloadCenter.h"
#include "StringUtils.h"
#include "Tab.h"
#include "WebContentView.h"
#include <AK/JsonArray.h>
#include <QMessageBox>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QTimer>
#include <QUuid>

namespace Ladybird {

QStringList PairingDownloads::capabilities() const
{
    return { "downloads.start", "downloads.status", "downloads.cancel" };
}

static QJsonObject failure(QString const& code)
{
    return { { "state", "failed" }, { "error", QJsonObject { { "code", code }, { "message", "Download request unavailable." }, { "retryable", false } } } };
}

static QJsonObject report(JsonValue const& reply, QString const& handle, QString const& job)
{
    if (!reply.is_object() || !reply.as_object().get_bool("ok"sv).value_or(false))
        return failure("failed");
    auto jobs = reply.as_object().get_array("jobs"sv);
    if (!jobs.has_value())
        return failure("failed");
    auto id = ak_string_from_qstring(job);
    String empty;
    for (auto const& entry : jobs->values()) {
        if (!entry.is_object() || entry.as_object().get_string("id"sv).value_or(empty) != id)
            continue;
        auto raw = entry.as_object().get_string("state"sv).value_or(empty);
        QString state;
        if (raw == "complete"sv)
            state = "completed";
        else if (raw == "running"sv)
            state = "running";
        else if (raw == "queued"sv || raw == "paused"sv)
            state = "pending";
        else if (raw == "canceled"sv)
            state = "cancelled";
        else if (raw == "failed"sv)
            state = "failed";
        else
            return failure("failed");
        return { { "state", "succeeded" }, { "result", QJsonObject { { "download", handle }, { "state", state } } } };
    }
    return failure("stale_target");
}

void PairingDownloads::dispatch(QJsonObject const& command, std::function<bool()> may_act, std::function<void(QJsonObject)> done)
{
    auto method = command["method"].toString();
    auto params = command["params"].toObject();
    auto binding = command["binding"].toString();
    auto policy = command["policy"].toInteger();
    if (!may_act() || binding.isEmpty() || policy < 1)
        return done(failure("denied"));
    if (binding != m_binding || policy != m_policy) {
        m_binding = binding;
        m_policy = policy;
        m_transfers.clear();
    }
    if (method == "downloads.status" || method == "downloads.cancel") {
        auto handle = params["download"].toString();
        auto transfer = m_transfers.value(handle);
        if (!transfer.tab || !transfer.tab->is_loaded())
            return done(failure("stale_target"));
        JsonObject request;
        request.set("viewId"sv, transfer.tab->view().view_id());
        request.set("operation"sv, "snapshot"sv);
        auto status = report(RemoteDownloadCenter::the().request(request), handle, transfer.job);
        auto state = status["result"].toObject()["state"].toString();
        if (method == "downloads.cancel" && (state == "pending" || state == "running")) {
            JsonArray ids;
            ids.must_append(ak_string_from_qstring(transfer.job));
            request.set("operation"sv, "action"sv);
            request.set("action"sv, "cancel"sv);
            request.set("ids"sv, move(ids));
            if (!may_act())
                return done(failure("denied"));
            status = report(RemoteDownloadCenter::the().request(request), handle, transfer.job);
        }
        return done(may_act() ? status : failure("denied"));
    }
    if (method != "downloads.start")
        return done(failure("unsupported"));
    auto text = params["url"].toString();
    QUrl url(text, QUrl::StrictMode);
    if (text.size() > 8192 || text.contains(QRegularExpression(R"([\s\\\x00-\x1f\x7f-\x9f])")) || !url.isValid() || url.host().isEmpty() || url.authority().contains('@') || (url.scheme() != "https" && url.scheme() != "http") || m_transfers.size() >= 4096)
        return done(failure("denied"));
    QPointer<Tab> tab = m_tabs.resolve_document(command);
    if (!tab)
        return done(failure("stale_target"));
    auto directory = QStandardPaths::writableLocation(QStandardPaths::DownloadLocation);
    if (directory.isEmpty())
        return done(failure("failed"));
    auto name = url.fileName().replace(QRegularExpression("[^A-Za-z0-9._-]"), "_").left(160);
    if (name.isEmpty() || name.startsWith('.'))
        name.prepend("download");
    auto* prompt = new QMessageBox(QMessageBox::Question, tr("Open Clank download"), {}, QMessageBox::Yes | QMessageBox::Cancel);
    prompt->setTextFormat(Qt::PlainText);
    prompt->setText(tr("Save %1 from %2 to %3?").arg(name, url.toString(QUrl::RemovePath | QUrl::RemoveQuery | QUrl::RemoveFragment | QUrl::FullyEncoded), directory));
    prompt->setDefaultButton(QMessageBox::Cancel);
    prompt->setAttribute(Qt::WA_DeleteOnClose);
    auto* expiry = new QTimer(prompt);
    connect(expiry, &QTimer::timeout, prompt, [prompt, may_act] {
        if (!may_act())
            prompt->reject();
    });
    connect(this, &QObject::destroyed, prompt, &QObject::deleteLater);
    connect(prompt, &QDialog::finished, this, [this, tab, command, may_act, done, directory, name, url](int answer) {
        if (answer != QMessageBox::Yes || !may_act())
            return done(failure("denied"));
        if (!tab || m_tabs.resolve_document(command) != tab)
            return done(failure("stale_target"));
        JsonObject request;
        request.set("operation"sv, "enqueue"sv);
        request.set("viewId"sv, tab->view().view_id());
        request.set("directory"sv, ak_string_from_qstring(directory));
        request.set("conflict"sv, "uniquify"sv);
        JsonArray items;
        JsonObject item;
        item.set("url"sv, ak_string_from_qstring(url.toString(QUrl::FullyEncoded)));
        item.set("relativePath"sv, ak_string_from_qstring(name));
        items.must_append(move(item));
        request.set("items"sv, move(items));
        auto reply = RemoteDownloadCenter::the().request(request);
        if (!reply.is_object() || !may_act())
            return done({ { "state", "unknown_outcome" } });
        if (!reply.as_object().get_bool("ok"sv).value_or(false))
            return done(failure("failed"));
        auto ids = reply.as_object().get_array("acceptedIds"sv);
        if (!ids.has_value() || ids->size() != 1 || !ids->at(0).is_string())
            return done({ { "state", "unknown_outcome" } });
        auto job = qstring_from_ak_string(ids->at(0).as_string());
        auto handle = QUuid::createUuid().toString(QUuid::WithoutBraces);
        m_transfers.insert(handle, { tab, job });
        done(report(reply, handle, job));
    });
    expiry->start(250);
    prompt->open();
}

}
