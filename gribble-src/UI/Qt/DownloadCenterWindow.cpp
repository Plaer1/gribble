/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/HashMap.h>
#include <AK/JsonArray.h>
#include <AK/JsonObject.h>
#include <AK/JsonValue.h>
#include <AK/NumericLimits.h>
#include <AK/StdLibExtras.h>
#include <LibURL/InternalURLs.h>
#include <LibURL/Parser.h>
#include <LibWebCommon/Downloads/DownloadPlanner.h>
#include <LibWebCommon/HTML/ActivateTab.h>
#include <UI/Qt/Application.h>
#include <UI/Qt/BrowserWindow.h>
#include <UI/Qt/DownloadCenterWindow.h>
#include <UI/Qt/DownloadDrag.h>
#include <UI/Qt/DownloadHeaderView.h>
#include <UI/Qt/DownloadPickerDialog.h>
#include <UI/Qt/RemoteDownloadCenter.h>
#include <UI/Qt/StringUtils.h>
#include <UI/Qt/Tab.h>
#include <UI/Qt/Theme.h>
#include <UI/Qt/TorrentPicker.h>

#include <QAbstractTableModel>
#include <QApplication>
#include <QBrush>
#include <QCheckBox>
#include <QClipboard>
#include <QComboBox>
#include <QDateTime>
#include <QDesktopServices>
#include <QDialogButtonBox>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QHash>
#include <QHeaderView>
#include <QInputDialog>
#include <QItemSelectionModel>
#include <QLabel>
#include <QLineEdit>
#include <QMap>
#include <QMenu>
#include <QMessageBox>
#include <QPalette>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSaveFile>
#include <QScrollArea>
#include <QScrollBar>
#include <QSet>
#include <QSortFilterProxyModel>
#include <QSpinBox>
#include <QStringList>
#include <QTableView>
#include <QTableWidget>
#include <QTableWidgetItem>
#include <QTimer>
#include <QToolButton>
#include <QUrl>
#include <QVBoxLayout>
#include <QXmlStreamReader>
#include <QXmlStreamWriter>
#include <algorithm>
#include <cmath>
#include <utility>

namespace Ladybird {

static void apply_download_panel_palette(QWidget& widget, Theme::PanelColors const& panel)
{
    auto palette = widget.palette();
    for (auto group : { QPalette::Active, QPalette::Inactive, QPalette::Disabled }) {
        auto ink = group == QPalette::Disabled ? panel.muted : panel.text;
        palette.setColor(group, QPalette::Window, panel.surface);
        palette.setColor(group, QPalette::WindowText, ink);
        palette.setColor(group, QPalette::Base, panel.page);
        palette.setColor(group, QPalette::AlternateBase, panel.surface);
        palette.setColor(group, QPalette::Text, ink);
        palette.setColor(group, QPalette::Button, panel.control);
        palette.setColor(group, QPalette::ButtonText, ink);
        palette.setColor(group, QPalette::PlaceholderText, panel.muted);
        palette.setColor(group, QPalette::Highlight, panel.pressed);
        palette.setColor(group, QPalette::HighlightedText, panel.text);
    }
    widget.setPalette(palette);
}

static QString registrable_site_key(QUrl const& url)
{
    auto host_text = ak_string_from_qstring(url.host());
    auto host = URL::Parser::parse_host(host_text.bytes_as_string_view());
    if (!host.has_value())
        return {};
    if (auto registrable_domain = host->registrable_domain(); registrable_domain.has_value())
        return qstring_from_ak_string(registrable_domain->bytes_as_string_view());
    auto serialized_host = host->serialize();
    return qstring_from_ak_string(serialized_host.bytes_as_string_view());
}

static QString json_string(JsonObject const& object, StringView key)
{
    return qstring_from_ak_string(object.get_string(key).value_or(String {}));
}

static QString format_duration(u64 seconds)
{
    auto days = seconds / 86400;
    seconds %= 86400;
    auto hours = seconds / 3600;
    seconds %= 3600;
    auto minutes = seconds / 60;
    auto remaining_seconds = seconds % 60;
    if (days)
        return QObject::tr("%1d %2h").arg(days).arg(hours);
    if (hours)
        return QObject::tr("%1h %2m").arg(hours).arg(minutes);
    if (minutes)
        return QObject::tr("%1m %2s").arg(minutes).arg(remaining_seconds);
    return QObject::tr("%1s").arg(remaining_seconds);
}

static QString format_size(u64 size)
{
    static constexpr u64 units[] { 1, 1000, 1000 * 1000, 1000 * 1000 * 1000, 1000ull * 1000 * 1000 * 1000 };
    static constexpr char const* suffixes[] { "B", "KB", "MB", "GB", "TB" };
    size_t unit = 0;
    while (unit + 1 < array_size(units) && size >= units[unit + 1])
        ++unit;
    if (unit == 0)
        return QStringLiteral("%1 B").arg(size);
    return QStringLiteral("%1 %2").arg(static_cast<double>(size) / static_cast<double>(units[unit]), 0, 'f', 1).arg(QString::fromLatin1(suffixes[unit]));
}

static bool is_active_download(JsonObject const& row)
{
    auto state = row.get_string("state"sv);
    return state == "running"sv || state == "checking"sv || state == "resolving"sv || state == "seeding"sv;
}

// Keep the native window and about:downloads on the same capability matrix.
// Hub checks every operation again against the current session and job.
bool DownloadCenterWindow::can_act(JsonObject const& row, StringView action)
{
    auto state = row.get_string("state"sv);
    auto id = row.get_string("id"sv);
    bool managed = id.has_value() && id->bytes_as_string_view().starts_with("queue:"sv);
    bool torrent = row.get_string("kind"sv) == "torrent"sv;
    bool finished = state == "complete"sv || state == "seeding"sv;
    bool directory = row.get_bool("isDirectory"sv).value_or(torrent);
    if (action == "openDownload"sv || action == "showDownloadInFolder"sv)
        return finished;
    if (action == "deleteFiles"sv || action == "dragDownload"sv)
        return state == "complete"sv && !directory;
    if (action == "copyURL"sv || action == "export"sv)
        return !torrent && !row.get_string("url"sv).value_or(String {}).is_empty();
    if (action == "pause"sv)
        return state == "queued"sv || (is_active_download(row) && row.get_bool("canPause"sv).value_or(torrent || row.get_bool("canResume"sv).value_or(false)));
    if (action == "resume"sv)
        return state == "paused"sv;
    if (action == "forceStart"sv)
        return state == "queued"sv || state == "paused"sv;
    if (action == "retry"sv)
        return (managed || row.get_bool("canRetry"sv).value_or(false)) && (state == "failed"sv || state == "canceled"sv);
    if (action == "cancel"sv)
        return state == "paused"sv || state == "queued"sv || is_active_download(row);
    if (action == "moveTop"sv || action == "moveUp"sv || action == "moveDown"sv || action == "moveBottom"sv)
        return managed && (state == "queued"sv || state == "paused"sv);
    return action == "remove"sv;
}

QString DownloadCenterWindow::torrent_details(JsonObject const& row)
{
    if (row.get_string("kind"sv) != "torrent"sv)
        return {};
    QStringList lines;
    lines << tr("BitTorrent %1 · %2 peers · %3 seeds · %4 uploaded · %5/s up · Ratio %6")
                 .arg(json_string(row, "protocol"sv))
                 .arg(row.get_integer<u64>("peers"sv).value_or(0))
                 .arg(row.get_integer<u64>("seeds"sv).value_or(0))
                 .arg(format_size(row.get_integer<u64>("uploadedSize"sv).value_or(0)))
                 .arg(format_size(row.get_integer<u64>("uploadBytesPerSecond"sv).value_or(0)))
                 .arg(row.get_double_with_precision_loss("ratio"sv).value_or(0), 0, 'f', 2);
    if (row.get_string("state"sv) == "checking"sv)
        lines << tr("Verifying downloaded pieces…");
    if (auto error = row.get_string("error"sv); error.has_value() && !error->is_empty())
        lines << qstring_from_ak_string(*error);
    for (auto key : { "v1"sv, "v2"sv }) {
        if (auto hash = row.get_string(key); hash.has_value() && !hash->is_empty())
            lines << qstring_from_ak_string(key) + QStringLiteral("  ") + qstring_from_ak_string(*hash);
    }
    if (auto trackers = row.get_array("trackers"sv); trackers.has_value()) {
        QStringList hosts;
        for (auto const& tracker : trackers->values()) {
            if (!tracker.is_string())
                continue;
            auto address = qstring_from_ak_string(tracker.as_string());
            auto host = QUrl(address.contains(QStringLiteral("://")) ? address : QStringLiteral("//") + address).host();
            if (!host.isEmpty() && !hosts.contains(host))
                hosts << host;
        }
        if (!hosts.isEmpty())
            lines << tr("Trackers · %1").arg(hosts.join(QStringLiteral(", ")));
    }
    if (auto files = row.get_array("files"sv); files.has_value()) {
        QSet<u64> selected;
        if (auto selection = row.get_array("selection"sv); selection.has_value()) {
            for (auto const& index : selection->values()) {
                if (index.is_integer<u64>())
                    selected.insert(index.as_integer<u64>());
            }
        }
        for (auto const& file : files->values()) {
            if (!file.is_object())
                continue;
            auto const& entry = file.as_object();
            auto label = tr("%1  ·  %2").arg(json_string(entry, "path"sv), format_size(entry.get_integer<u64>("size"sv).value_or(0)));
            if (!selected.isEmpty() && !selected.contains(entry.get_integer<u64>("index"sv).value_or(0)))
                label += tr("  ·  Skipped");
            lines << label;
        }
    }
    return lines.join(QLatin1Char('\n'));
}

static constexpr qsizetype MAX_METADATA_BYTES = 8 * 1024 * 1024;
static constexpr size_t MAX_METADATA_RECORDS = 10000;

static JsonValue run_download_planner(JsonObject const& request, QString& error)
{
    auto result = Web::Downloads::plan(JsonValue { request });
    if (result.is_error()) {
        error = QObject::tr("The download metadata planner could not process this request.");
        return {};
    }
    auto value = result.release_value();
    if (!value.is_object() || !value.as_object().get_bool("ok"sv).value_or(false))
        error = value.is_object() ? json_string(value.as_object(), "error"sv) : QObject::tr("The metadata planner returned an invalid result.");
    return value;
}

static JsonArray copy_json_array(JsonObject const& object, StringView key)
{
    if (auto array = object.get_array(key); array.has_value())
        return *array;
    return {};
}

static QString summarize_planner_warnings(JsonArray const& warnings)
{
    if (warnings.is_empty())
        return {};
    QString summary = QObject::tr("%1 imported record(s) had warnings:").arg(warnings.size());
    size_t shown = 0;
    for (auto const& warning : warnings.values()) {
        if (shown >= 4)
            break;
        if (!warning.is_object())
            continue;
        auto const& object = warning.as_object();
        auto detail = json_string(object, "warning"sv);
        if (detail.isEmpty())
            detail = json_string(object, "error"sv);
        if (detail.isEmpty())
            continue;
        summary += QStringLiteral("\n• ") + detail;
        ++shown;
    }
    if (warnings.size() > shown)
        summary += QObject::tr("\n• %1 more warning(s)").arg(warnings.size() - shown);
    return summary;
}

static Optional<JsonArray> parse_metalink_records(QByteArray const& data, QString& error)
{
    if (data.size() > MAX_METADATA_BYTES) {
        error = QObject::tr("The Meta4 file exceeds the 8 MiB import limit.");
        return {};
    }
    auto upper_data = data.toUpper();
    if (upper_data.contains("<!DOCTYPE") || upper_data.contains("<!ENTITY")) {
        error = QObject::tr("DTD and entity declarations are not accepted in Meta4 files.");
        return {};
    }
    QXmlStreamReader reader(data);
    JsonArray records;
    QString current_name;
    Optional<JsonObject> current_record;
    bool inside_file = false;
    bool current_has_url = false;
    qint64 current_url_priority = -1;
    bool saw_root = false;
    while (!reader.atEnd()) {
        auto token = reader.readNext();
        if (token == QXmlStreamReader::DTD || token == QXmlStreamReader::EntityReference) {
            error = QObject::tr("DTD and entity references are not accepted in Meta4 files.");
            return {};
        }
        if (token == QXmlStreamReader::StartElement) {
            auto name = reader.name();
            if (!saw_root) {
                if (name != QLatin1StringView("metalink") || reader.namespaceUri() != QLatin1StringView("urn:ietf:params:xml:ns:metalink")) {
                    error = QObject::tr("The XML root is not a Meta4 metalink document.");
                    return {};
                }
                saw_root = true;
            }
            if (name == QLatin1StringView("file") && reader.namespaceUri() == QLatin1StringView("urn:ietf:params:xml:ns:metalink")) {
                inside_file = true;
                current_name = reader.attributes().value(QLatin1StringView("name")).toString();
                JsonObject record;
                record.set("filename"sv, ak_string_from_qstring(current_name));
                record.set("kind"sv, "link"_string);
                auto const dta_namespace = QLatin1StringView("http://www.downthemall.net/properties#");
                auto const attributes = reader.attributes();
                auto add_integer_attribute = [&](QLatin1StringView name, StringView key) {
                    auto value = attributes.value(dta_namespace, name).toString();
                    if (value.isEmpty())
                        return;
                    bool valid = false;
                    auto number = value.toUInt(&valid);
                    if (valid)
                        record.set(key, number);
                };
                add_integer_attribute(QLatin1StringView("num"), "batch"sv);
                add_integer_attribute(QLatin1StringView("idx"), "idx"sv);
                for (auto const& [attribute, key] : { std::pair { QLatin1StringView("referrer"), "referrer"sv }, std::pair { QLatin1StringView("mask"), "mask"sv }, std::pair { QLatin1StringView("subfolder"), "subfolder"sv } }) {
                    auto value = attributes.value(dta_namespace, attribute).toString();
                    if (!value.isEmpty())
                        record.set(key, ak_string_from_qstring(value));
                }
                auto source_filename = attributes.value(dta_namespace, QLatin1StringView("sourceFilename")).toString();
                if (!source_filename.isEmpty())
                    record.set("sourceFilename"sv, ak_string_from_qstring(source_filename));
                current_record = AK::move(record);
                current_has_url = false;
                current_url_priority = -1;
            } else if (inside_file && name == QLatin1StringView("url") && reader.namespaceUri() == QLatin1StringView("urn:ietf:params:xml:ns:metalink")) {
                auto url_attributes = reader.attributes();
                auto url_text = reader.readElementText(QXmlStreamReader::ErrorOnUnexpectedElement).trimmed();
                QUrl url(url_text);
                bool priority_valid = false;
                auto priority = url_attributes.value(QLatin1StringView("priority")).toLongLong(&priority_valid);
                priority_valid = priority_valid && priority >= 0 && priority <= 1'000'000;
                if (url_text.isEmpty() || !url.isValid() || (url.scheme() != QStringLiteral("http") && url.scheme() != QStringLiteral("https")) || url.host().isEmpty() || !url.userInfo().isEmpty())
                    continue;
                if (!priority_valid)
                    priority = current_url_priority < 1'000'000 ? current_url_priority + 1 : current_url_priority;
                if (!current_has_url || priority > current_url_priority) {
                    current_record->set("url"sv, ak_string_from_qstring(url_text));
                    current_has_url = true;
                    current_url_priority = priority;
                }
            } else if (inside_file && ((name == QLatin1StringView("description") && reader.namespaceUri() == QLatin1StringView("urn:ietf:params:xml:ns:metalink")) || (name == QLatin1StringView("title") && reader.namespaceUri() == QLatin1StringView("http://www.downthemall.net/properties#")))) {
                auto text = reader.readElementText(QXmlStreamReader::ErrorOnUnexpectedElement).trimmed();
                if (!text.isEmpty())
                    current_record->set(name == QLatin1StringView("title") ? "title"sv : "description"sv, ak_string_from_qstring(text));
            }
        } else if (token == QXmlStreamReader::EndElement && reader.name() == QLatin1StringView("file")) {
            if (current_has_url) {
                if (records.size() >= MAX_METADATA_RECORDS) {
                    error = QObject::tr("The Meta4 file exceeds the 10,000-record import limit.");
                    return {};
                }
                records.must_append(*current_record);
            }
            inside_file = false;
            current_has_url = false;
            current_url_priority = -1;
            current_name.clear();
            current_record.clear();
        }
    }
    if (reader.hasError()) {
        error = QObject::tr("The Meta4 file is malformed: %1").arg(reader.errorString());
        return {};
    }
    if (!saw_root) {
        error = QObject::tr("The XML document is empty.");
        return {};
    }
    if (records.is_empty()) {
        error = QObject::tr("The Meta4 file contains no direct download URLs.");
        return {};
    }
    return records;
}

static QByteArray write_metalink(JsonArray const& items, QString& error)
{
    QByteArray bytes;
    QXmlStreamWriter writer(&bytes);
    writer.setAutoFormatting(true);
    writer.writeStartDocument();
    auto const metalink_namespace = QLatin1StringView("urn:ietf:params:xml:ns:metalink");
    auto const dta_namespace = QLatin1StringView("http://www.downthemall.net/properties#");
    writer.writeStartElement(metalink_namespace, QLatin1StringView("metalink"));
    writer.writeDefaultNamespace(metalink_namespace);
    writer.writeNamespace(dta_namespace, QLatin1StringView("dta"));
    writer.writeAttribute(QLatin1StringView("version"), QLatin1StringView("4.0"));
    for (auto const& value : items.values()) {
        if (!value.is_object())
            continue;
        auto const& item = value.as_object();
        auto url = item.get_string("url"sv);
        if (!url.has_value())
            continue;
        writer.writeStartElement(metalink_namespace, QLatin1StringView("file"));
        auto filename = item.get_string("filename"sv).value_or(item.get_string("fileName"sv).value_or(String {}));
        if (!filename.is_empty())
            writer.writeAttribute(QLatin1StringView("name"), qstring_from_ak_string(filename));
        for (auto const& [key, attribute] : { std::pair { "batch"sv, QLatin1StringView("num") }, std::pair { "idx"sv, QLatin1StringView("idx") } }) {
            if (auto value = item.get_integer<u32>(key); value.has_value())
                writer.writeAttribute(dta_namespace, attribute, QString::number(*value));
        }
        for (auto const& [key, attribute] : { std::pair { "referrer"sv, QLatin1StringView("referrer") }, std::pair { "mask"sv, QLatin1StringView("mask") }, std::pair { "subfolder"sv, QLatin1StringView("subfolder") } }) {
            if (auto value = item.get_string(key); value.has_value())
                writer.writeAttribute(dta_namespace, attribute, qstring_from_ak_string(*value));
        }
        if (auto source_filename = item.get_string("sourceFilename"sv); source_filename.has_value() && !source_filename->is_empty())
            writer.writeAttribute(dta_namespace, QLatin1StringView("sourceFilename"), qstring_from_ak_string(*source_filename));
        if (auto description = item.get_string("description"sv); description.has_value() && !description->is_empty()) {
            writer.writeStartElement(metalink_namespace, QLatin1StringView("description"));
            writer.writeCharacters(qstring_from_ak_string(*description));
            writer.writeEndElement();
        }
        if (auto title = item.get_string("title"sv); title.has_value() && !title->is_empty()) {
            writer.writeStartElement(dta_namespace, QLatin1StringView("title"));
            writer.writeCharacters(qstring_from_ak_string(*title));
            writer.writeEndElement();
        }
        writer.writeStartElement(metalink_namespace, QLatin1StringView("url"));
        writer.writeCharacters(qstring_from_ak_string(*url));
        writer.writeEndElement();
        writer.writeEndElement();
        if (bytes.size() > MAX_METADATA_BYTES) {
            error = QObject::tr("The Meta4 export exceeds the 8 MiB output limit.");
            return {};
        }
    }
    writer.writeEndElement();
    writer.writeEndDocument();
    if (writer.hasError() || bytes.size() > MAX_METADATA_BYTES) {
        error = QObject::tr("The Meta4 document could not be written within the 8 MiB output limit.");
        return {};
    }
    return bytes;
}

class DownloadCompletionObserver final : public QObject {
public:
    DownloadCompletionObserver()
    {
        m_completion_timer.setSingleShot(true);
        m_completion_timer.setInterval(1000);
        QObject::connect(&m_completion_timer, &QTimer::timeout, this, [this] { flush_notifications(); });
    }

    void initialize()
    {
        if (m_observer_id)
            return;
        m_observer_id = RemoteDownloadCenter::the().add_observer([this] { handle_change(); });
    }

private:
    void handle_change()
    {
        auto const& event = RemoteDownloadCenter::the().last_change();
        if (!event.is_object())
            return;
        auto const& object = event.as_object();
        auto is_private = object.get_bool("isPrivate"sv).value_or(false);
        auto revision = object.get_integer<u64>("revision"sv).value_or(0);
        auto& last_revision = is_private ? m_last_private_revision : m_last_normal_revision;
        if (revision == 0 || revision <= last_revision)
            return;
        last_revision = revision;
        auto& pending_count = is_private ? m_pending_private_count : m_pending_normal_count;
        auto& pending_sound = is_private ? m_pending_private_sound : m_pending_normal_sound;
        if (!object.get_bool("completionNotifications"sv).value_or(true)) {
            pending_count = 0;
            pending_sound = false;
            return;
        }
        auto sound_enabled = object.get_bool("soundNotifications"sv).value_or(false);
        if (!sound_enabled)
            pending_sound = false;
        auto completed_delta = object.get_integer<u32>("completedDelta"sv).value_or(0);
        if (completed_delta == 0)
            return;
        auto maximum = NumericLimits<u32>::max();
        pending_count = completed_delta > maximum - pending_count ? maximum : pending_count + completed_delta;
        pending_sound = pending_sound || sound_enabled;
        if (!m_completion_timer.isActive())
            m_completion_timer.start();
    }

    void flush_notifications()
    {
        if (m_pending_normal_count)
            Application::the().show_download_completion_notification(m_pending_normal_count, false, m_pending_normal_sound);
        if (m_pending_private_count)
            Application::the().show_download_completion_notification(m_pending_private_count, true, m_pending_private_sound);
        m_pending_normal_count = 0;
        m_pending_private_count = 0;
        m_pending_normal_sound = false;
        m_pending_private_sound = false;
    }

    u64 m_observer_id { 0 };
    u64 m_last_normal_revision { 0 };
    u64 m_last_private_revision { 0 };
    QTimer m_completion_timer;
    u32 m_pending_normal_count { 0 };
    u32 m_pending_private_count { 0 };
    bool m_pending_normal_sound { false };
    bool m_pending_private_sound { false };
};

class DownloadCenterTableModel final : public QAbstractTableModel {
public:
    enum Column {
        Name,
        Status,
        Progress,
        Speed,
        ETA,
        Destination,
        Address,
        ColumnCount,
    };
    enum Role {
        StateRole = Qt::UserRole + 1,
        TorrentRole,
        IdRole,
        DestinationRole,
        UrlRole,
        SizeRole,
    };

    explicit DownloadCenterTableModel(QObject* parent)
        : QAbstractTableModel(parent)
    {
    }

    int rowCount(QModelIndex const& parent = {}) const override
    {
        return parent.isValid() ? 0 : static_cast<int>(m_rows.size());
    }

    int columnCount(QModelIndex const& parent = {}) const override
    {
        return parent.isValid() ? 0 : ColumnCount;
    }

    Qt::ItemFlags flags(QModelIndex const& index) const override
    {
        auto flags = QAbstractTableModel::flags(index);
        if (index.isValid() && row(index.row()) && DownloadCenterWindow::can_act(*row(index.row()), "dragDownload"sv))
            flags |= Qt::ItemIsDragEnabled;
        return flags;
    }

    QVariant data(QModelIndex const& index, int role) const override
    {
        if (!index.isValid() || index.row() < 0 || static_cast<size_t>(index.row()) >= m_rows.size())
            return {};
        auto const& row = m_rows[static_cast<size_t>(index.row())];
        auto state = json_string(row, "state"sv);
        auto name = json_string(row, "filename"sv);
        if (name.isEmpty())
            name = json_string(row, "name"sv);
        auto url = m_show_url && row.get_string("kind"sv) != "torrent"sv ? json_string(row, "url"sv) : QString {};
        if (name.isEmpty())
            name = m_show_url ? url : tr("Download");
        auto destination = json_string(row, "destination"sv);
        auto error = json_string(row, "error"sv);
        auto downloaded = row.get_integer<u64>("downloadedSize"sv).value_or(0);
        auto total = row.get_integer<u64>("totalSize"sv);
        auto speed = row.get_double_with_precision_loss("bytesPerSecond"sv);

        if (role == TorrentRole)
            return row.get_string("kind"sv) == "torrent"sv;
        if (role == StateRole)
            return state;
        if (role == DestinationRole)
            return destination;
        if (role == UrlRole)
            return url;
        if (role == SizeRole)
            return QVariant::fromValue<qulonglong>(downloaded);
        if (role == IdRole) {
            auto id = row.get("id"sv);
            if (id.has_value()) {
                if (id->is_integer<u64>())
                    return QVariant::fromValue<qulonglong>(id->as_integer<u64>());
                if (id->is_string())
                    return qstring_from_ak_string(id->as_string());
            }
            return {};
        }
        if (role == Qt::ToolTipRole) {
            if (!m_show_tooltips)
                return {};
            QString tooltip;
            if (m_show_url)
                tooltip = url;
            if (!destination.isEmpty()) {
                if (!tooltip.isEmpty())
                    tooltip += QLatin1Char('\n');
                tooltip += destination;
            }
            if (!error.isEmpty()) {
                if (!tooltip.isEmpty())
                    tooltip += QLatin1Char('\n');
                tooltip += error;
            }
            return tooltip;
        }
        if (role == Qt::ForegroundRole && state == QStringLiteral("failed"))
            return Theme::panel().warning;
        if (role == Qt::TextAlignmentRole && index.column() == Progress)
            return static_cast<int>(Qt::AlignRight | Qt::AlignVCenter);
        if (role == Qt::DisplayRole || role == Qt::EditRole) {
            switch (index.column()) {
            case Name:
                if (row.get_string("kind"sv) == "torrent"sv && role == Qt::DisplayRole)
                    return tr("%1  ·  Torrent %2").arg(name, json_string(row, "protocol"sv));
                return name;
            case Status:
                return state.replace('-', ' ');
            case Progress:
                if (role == Qt::EditRole)
                    return QVariant::fromValue<qulonglong>(downloaded);
                if (total.has_value() && *total > 0)
                    return QObject::tr("%1 of %2").arg(format_size(downloaded), format_size(*total));
                return format_size(downloaded);
            case Speed:
                if (role == Qt::EditRole)
                    return speed.value_or(0);
                if (!speed.has_value())
                    return state == QStringLiteral("running") ? QStringLiteral("—") : QString {};
                return QStringLiteral("%1/s").arg(format_size(static_cast<u64>(*speed)));
            case ETA: {
                if (state != QStringLiteral("running") || !total.has_value() || *total <= downloaded || !speed.has_value() || *speed <= 0)
                    return {};
                auto seconds = static_cast<u64>(std::ceil(static_cast<double>(*total - downloaded) / *speed));
                if (role == Qt::EditRole)
                    return QVariant::fromValue<qulonglong>(seconds);
                return format_duration(seconds);
            }
            case Destination:
                return destination;
            case Address:
                return url;
            default:
                break;
            }
        }
        return {};
    }

    QVariant headerData(int section, Qt::Orientation orientation, int role) const override
    {
        if (orientation != Qt::Horizontal)
            return {};
        if (role != Qt::DisplayRole)
            return {};
        switch (section) {
        case Name:
            return tr("File");
        case Status:
            return tr("Status");
        case Progress:
            return tr("Transferred");
        case Speed:
            return tr("Speed");
        case ETA:
            return tr("ETA");
        case Destination:
            return tr("Destination");
        case Address:
            return tr("Source");
        default:
            return {};
        }
    }

    void set_display_preferences(bool show_url, bool show_tooltips)
    {
        if (m_show_url == show_url && m_show_tooltips == show_tooltips)
            return;
        m_show_url = show_url;
        m_show_tooltips = show_tooltips;
        if (!m_rows.is_empty())
            emit dataChanged(index(0, Name), index(static_cast<int>(m_rows.size() - 1), ColumnCount - 1), { Qt::DisplayRole, Qt::ToolTipRole });
    }

    void set_rows(JsonArray const& rows)
    {
        beginResetModel();
        m_rows.clear();
        m_rows.ensure_capacity(rows.size());
        m_download_rows.clear();
        m_row_by_id.clear();
        for (auto const& value : rows.values()) {
            if (!value.is_object())
                continue;
            m_rows.append(value.as_object());
            auto const& row = m_rows.last();
            if (auto download_id = row.get_integer<u64>("downloadId"sv); download_id.has_value())
                m_download_rows.set(*download_id, static_cast<int>(m_rows.size() - 1));
            auto id = row.get("id"sv);
            if (id.has_value()) {
                auto key = row_id_key(*id);
                if (!key.isEmpty())
                    m_row_by_id.insert(key, static_cast<int>(m_rows.size() - 1));
            }
        }
        recompute_summary();
        endResetModel();
    }

    bool update_native_download(RemoteDownloads::Download const& download)
    {
        auto row_index = m_download_rows.get(download.id);
        if (!row_index.has_value() || *row_index < 0 || static_cast<size_t>(*row_index) >= m_rows.size())
            return false;
        auto& row = m_rows[static_cast<size_t>(*row_index)];
        auto state = json_string(row, "state"sv);
        auto old_downloaded = row.get_integer<u64>("downloadedSize"sv).value_or(0);
        m_total_downloaded -= min(m_total_downloaded, old_downloaded);
        m_total_downloaded = saturating_add(m_total_downloaded, download.downloaded_size);
        if (state == QStringLiteral("running")) {
            auto old_speed = row.get_double_with_precision_loss("bytesPerSecond"sv).value_or(0);
            if (old_speed > 0)
                m_active_speed -= min(m_active_speed, static_cast<u64>(old_speed));
            if (download.bytes_per_second.has_value() && *download.bytes_per_second > 0)
                m_active_speed = saturating_add(m_active_speed, static_cast<u64>(*download.bytes_per_second));

            auto old_total = row.get_integer<u64>("totalSize"sv);
            if (old_total.has_value())
                m_active_remaining -= min(m_active_remaining, *old_total > old_downloaded ? *old_total - old_downloaded : 0);
            else if (m_active_unknown_size_count > 0)
                --m_active_unknown_size_count;
            if (download.total_size.has_value())
                m_active_remaining = saturating_add(m_active_remaining, *download.total_size > download.downloaded_size ? *download.total_size - download.downloaded_size : 0);
            else
                ++m_active_unknown_size_count;
        }
        row.set("canResume"sv, download.can_resume);
        row.set("canPause"sv, download.can_resume);
        row.set("canRetry"sv, download.can_retry);
        row.set("downloadedSize"sv, download.downloaded_size);
        row.set("totalSize"sv, download.total_size.has_value() ? JsonValue { *download.total_size } : JsonValue {});
        row.set("bytesPerSecond"sv, download.bytes_per_second.has_value() ? JsonValue { *download.bytes_per_second } : JsonValue {});
        auto first = index(*row_index, Progress);
        auto last = index(*row_index, ETA);
        emit dataChanged(first, last, { Qt::DisplayRole, Qt::EditRole });
        return true;
    }

    size_t queued_count() const { return m_queued_count; }
    size_t managed_active_count() const { return m_managed_active_count; }
    size_t ordinary_active_count() const { return m_ordinary_active_count; }
    u64 total_downloaded() const { return m_total_downloaded; }
    u64 active_speed() const { return m_active_speed; }
    u64 active_remaining() const { return m_active_remaining; }
    bool all_active_sizes_known() const { return m_active_unknown_size_count == 0; }

    int row_for_id(JsonValue const& id) const
    {
        auto key = row_id_key(id);
        return key.isEmpty() ? -1 : m_row_by_id.value(key, -1);
    }

    JsonObject const* row(int index) const
    {
        if (index < 0 || static_cast<size_t>(index) >= m_rows.size())
            return nullptr;
        return &m_rows[static_cast<size_t>(index)];
    }

    JsonArray ids_for_state(QString const& state = {}) const
    {
        JsonArray ids;
        for (auto const& row : m_rows) {
            auto row_state = json_string(row, "state"sv);
            if (!state.isEmpty() && row_state != state)
                continue;
            if (auto id = row.get("id"sv); id.has_value())
                ids.must_append(*id);
        }
        return ids;
    }

    JsonArray managed_terminal_ids(QStringList const& states) const
    {
        JsonArray ids;
        for (auto const& row : m_rows) {
            auto id = row.get_string("id"sv);
            if (!id.has_value() || !id->bytes_as_string_view().starts_with("queue:"sv))
                continue;
            auto state = json_string(row, "state"sv);
            if (states.contains(state))
                ids.must_append(*id);
        }
        return ids;
    }

private:
    static QString row_id_key(JsonValue const& id)
    {
        if (id.is_string())
            return QStringLiteral("s:") + qstring_from_ak_string(id.as_string());
        if (id.is_integer<u64>())
            return QStringLiteral("n:") + QString::number(id.as_integer<u64>());
        return {};
    }

    static u64 saturating_add(u64 left, u64 right)
    {
        return right > NumericLimits<u64>::max() - left ? NumericLimits<u64>::max() : left + right;
    }

    static u64 speed_for(JsonObject const& row)
    {
        auto speed = row.get_double_with_precision_loss("bytesPerSecond"sv).value_or(0);
        return speed > 0 ? static_cast<u64>(speed) : 0;
    }

    void recompute_summary()
    {
        m_queued_count = 0;
        m_managed_active_count = 0;
        m_ordinary_active_count = 0;
        m_total_downloaded = 0;
        m_active_speed = 0;
        m_active_remaining = 0;
        m_active_unknown_size_count = 0;
        for (auto const& row : m_rows) {
            m_total_downloaded = saturating_add(m_total_downloaded, row.get_integer<u64>("downloadedSize"sv).value_or(0));
            auto state = json_string(row, "state"sv);
            if (state == QStringLiteral("queued")) {
                ++m_queued_count;
                continue;
            }
            if (!is_active_download(row) || state == QStringLiteral("seeding"))
                continue;
            auto id = row.get_string("id"sv).value_or(String {});
            if (id.bytes_as_string_view().starts_with("queue:"sv))
                ++m_managed_active_count;
            else
                ++m_ordinary_active_count;
            m_active_speed = saturating_add(m_active_speed, speed_for(row));
            auto downloaded = row.get_integer<u64>("downloadedSize"sv).value_or(0);
            auto total = row.get_integer<u64>("totalSize"sv);
            if (!total.has_value())
                ++m_active_unknown_size_count;
            else if (*total > downloaded)
                m_active_remaining = saturating_add(m_active_remaining, *total - downloaded);
        }
    }

    Vector<JsonObject> m_rows;
    HashMap<u64, int> m_download_rows;
    QHash<QString, int> m_row_by_id;
    size_t m_queued_count { 0 };
    size_t m_managed_active_count { 0 };
    size_t m_ordinary_active_count { 0 };
    size_t m_active_unknown_size_count { 0 };
    u64 m_total_downloaded { 0 };
    u64 m_active_speed { 0 };
    u64 m_active_remaining { 0 };
    bool m_show_url { true };
    bool m_show_tooltips { true };
};

class DownloadFileTable final : public QTableView {
public:
    using QTableView::QTableView;

private:
    void startDrag(Qt::DropActions) override
    {
        QStringList paths;
        for (auto const& index : selectionModel()->selectedRows()) {
            if (index.flags().testFlag(Qt::ItemIsDragEnabled))
                paths.append(index.data(DownloadCenterTableModel::DestinationRole).toString());
        }
        paths.removeDuplicates();
        drag_download_files(paths);
    }
};

class DownloadCenterFilterModel final : public QSortFilterProxyModel {
public:
    explicit DownloadCenterFilterModel(QObject* parent)
        : QSortFilterProxyModel(parent)
    {
        setFilterCaseSensitivity(Qt::CaseInsensitive);
        setFilterKeyColumn(-1);
        setSortCaseSensitivity(Qt::CaseInsensitive);
        setSortRole(Qt::EditRole);
    }

    void set_state_filter(QString state)
    {
        if (m_state_filter == state)
            return;
        beginFilterChange();
        m_state_filter = AK::move(state);
        endFilterChange();
    }

protected:
    bool filterAcceptsRow(int source_row, QModelIndex const& source_parent) const override
    {
        auto state_index = sourceModel()->index(source_row, DownloadCenterTableModel::Status, source_parent);
        auto state = state_index.data(DownloadCenterTableModel::StateRole).toString();
        if (m_state_filter == QStringLiteral("active")) {
            if (state != QStringLiteral("running") && state != QStringLiteral("checking") && state != QStringLiteral("resolving") && state != QStringLiteral("seeding"))
                return false;
        } else if (m_state_filter == QStringLiteral("torrent")) {
            if (!state_index.data(DownloadCenterTableModel::TorrentRole).toBool())
                return false;
        } else if (!m_state_filter.isEmpty() && state != m_state_filter) {
            return false;
        }
        if (filterRegularExpression().pattern().isEmpty())
            return true;
        for (int column = 0; column < sourceModel()->columnCount(source_parent); ++column) {
            auto value = sourceModel()->index(source_row, column, source_parent).data(Qt::DisplayRole).toString();
            if (filterRegularExpression().match(value).hasMatch())
                return true;
        }
        return false;
    }

private:
    QString m_state_filter;
};

static constexpr StringView DOWNLOAD_COLUMN_IDS[] {
    "file"sv,
    "status"sv,
    "transferred"sv,
    "speed"sv,
    "eta"sv,
    "destination"sv,
    "source"sv,
};

static constexpr int DOWNLOAD_COLUMN_DEFAULT_WIDTHS[] { 260, 100, 140, 100, 80, 240, 260 };

static StringView download_column_id(int column)
{
    if (column < 0 || column >= static_cast<int>(array_size(DOWNLOAD_COLUMN_IDS)))
        return {};
    return DOWNLOAD_COLUMN_IDS[column];
}

static Optional<int> download_column_for_id(StringView id)
{
    for (int column = 0; column < static_cast<int>(array_size(DOWNLOAD_COLUMN_IDS)); ++column) {
        if (DOWNLOAD_COLUMN_IDS[column] == id)
            return column;
    }
    return {};
}

DownloadCenterWindow::DownloadCenterWindow(QWidget* parent, u64 view_id, WebView::IsPrivate is_private)
    : QDialog(parent, Qt::Window)
    , WebView::SettingsObserver(Application::settings())
    , m_view_id(view_id)
    , m_is_private(is_private)
{
    setObjectName(QStringLiteral("LadybirdDownloadCenterWindow"));
    setWindowTitle(is_private == WebView::IsPrivate::Yes ? tr("Private Downloads") : tr("Downloads"));
    setMinimumSize(760, 460);
    resize(1120, 680);
    setAttribute(Qt::WA_DeleteOnClose, false);

    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(20, 18, 20, 16);
    root->setSpacing(12);

    auto* title = new QLabel(tr("Downloads"), this);
    title->setObjectName(QStringLiteral("DownloadCenterTitle"));
    root->addWidget(title);

    m_summary = new QLabel(this);
    m_summary->setObjectName(QStringLiteral("DownloadCenterSummary"));
    root->addWidget(m_summary);
    m_summary_timer = new QTimer(this);
    m_summary_timer->setSingleShot(true);
    m_summary_timer->setInterval(250);
    QObject::connect(m_summary_timer, &QTimer::timeout, this, [this] {
        update_summary();
        update_selection();
    });

    auto* actions = new QHBoxLayout;
    actions->setSpacing(8);
    auto* new_download = new QPushButton(tr("New downloads…"), this);
    new_download->setObjectName(QStringLiteral("DownloadCenterNewDownload"));
    QObject::connect(new_download, &QPushButton::clicked, this, [this] { open_picker(); });
    actions->addWidget(new_download);
    auto* quick_download = new QPushButton(tr("Quick download"), this);
    quick_download->setObjectName(QStringLiteral("DownloadCenterQuickDownload"));
    quick_download->setToolTip(tr("Collect with the saved scope and filters, then confirm the filename preview."));
    QObject::connect(quick_download, &QPushButton::clicked, this, [this] { open_quick_picker(); });
    actions->addWidget(quick_download);
    auto* torrent = new QPushButton(tr("Add torrent…"), this);
    torrent->setObjectName(QStringLiteral("DownloadCenterAddTorrent"));
    QObject::connect(torrent, &QPushButton::clicked, this, [this] {
        if (rebind_request_view())
            open_torrent_picker(*qobject_cast<BrowserWindow*>(parentWidget()), m_view_id, m_is_private);
    });
    actions->addWidget(torrent);
    auto* metadata_button = new QToolButton(this);
    metadata_button->setText(tr("Import / export"));
    metadata_button->setPopupMode(QToolButton::InstantPopup);
    auto* metadata_menu = new QMenu(metadata_button);
    auto* import_menu = metadata_menu->addMenu(tr("Import metadata…"));
    auto* import_json = import_menu->addAction(tr("Download list (JSON)…"));
    auto* import_metalink = import_menu->addAction(tr("Metalink 4 (Meta4)…"));
    auto* import_aria2 = import_menu->addAction(tr("Aria2 input list…"));
    auto* import_text = import_menu->addAction(tr("Plain URL list…"));
    QObject::connect(import_json, &QAction::triggered, this, [this] { run_dialog("import"sv, "json"sv); });
    QObject::connect(import_metalink, &QAction::triggered, this, [this] { run_dialog("import"sv, "meta4"sv); });
    QObject::connect(import_aria2, &QAction::triggered, this, [this] { run_dialog("import"sv, "aria2"sv); });
    QObject::connect(import_text, &QAction::triggered, this, [this] { run_dialog("import"sv, "text"sv); });
    auto* export_menu = metadata_menu->addMenu(tr("Export selected…"));
    QObject::connect(metadata_menu, &QMenu::aboutToShow, this, [this, export_menu] {
        export_menu->setEnabled(selection_supports("export"sv));
    });
    auto* export_json = export_menu->addAction(tr("Download list (JSON)…"));
    auto* export_metalink = export_menu->addAction(tr("Metalink 4 (Meta4)…"));
    auto* export_aria2 = export_menu->addAction(tr("Aria2 input list…"));
    auto* export_text = export_menu->addAction(tr("Plain URL list…"));
    QObject::connect(export_json, &QAction::triggered, this, [this] { run_dialog("export"sv, "json"sv); });
    QObject::connect(export_metalink, &QAction::triggered, this, [this] { run_dialog("export"sv, "meta4"sv); });
    QObject::connect(export_aria2, &QAction::triggered, this, [this] { run_dialog("export"sv, "aria2"sv); });
    QObject::connect(export_text, &QAction::triggered, this, [this] { run_dialog("export"sv, "text"sv); });
    auto* settings_menu = metadata_menu->addMenu(tr("Picker and queue settings"));
    auto* import_settings = settings_menu->addAction(tr("Import settings (JSON)…"));
    auto* export_settings = settings_menu->addAction(tr("Export settings (JSON)…"));
    QObject::connect(import_settings, &QAction::triggered, this, [this] { run_dialog("importSettings"sv); });
    QObject::connect(export_settings, &QAction::triggered, this, [this] { run_dialog("exportSettings"sv); });
    metadata_button->setMenu(metadata_menu);
    actions->addWidget(metadata_button);
    auto* preferences_button = new QPushButton(tr("Download settings…"), this);
    actions->addStretch();
    actions->addWidget(preferences_button);
    QObject::connect(preferences_button, &QPushButton::clicked, this, [this] {
        if (rebind_request_view()) {
            hide();
            open_settings(*qobject_cast<BrowserWindow*>(parentWidget()));
        }
    });
    auto* queue_preferences = settings_menu->addAction(tr("Edit queue defaults…"));
    QObject::connect(queue_preferences, &QAction::triggered, this, [this] { edit_queue_preferences(); });
    root->addLayout(actions);

    auto* commands = new QHBoxLayout;
    auto add_button = [&](QString const& text, StringView action, bool selected = true) {
        auto* button = new QPushButton(text, this);
        button->setProperty("downloadAction", qstring_from_ak_string(action));
        commands->addWidget(button);
        QObject::connect(button, &QPushButton::clicked, this, [this, action = MUST(String::from_utf8(action)), selected] {
            perform_action(action, selected);
        });
        return button;
    };
    add_button(tr("Pause"), "pause"sv);
    add_button(tr("Resume"), "resume"sv);
    add_button(tr("Start now"), "forceStart"sv);
    add_button(tr("Retry"), "retry"sv);
    add_button(tr("Cancel"), "cancel"sv);
    commands->addStretch(1);
    add_button(tr("Clear completed"), "clearCompleted"sv, false);
    root->addLayout(commands);

    auto* filters = new QHBoxLayout;
    m_state_filter = new QComboBox(this);
    m_state_filter->setObjectName(QStringLiteral("DownloadCenterStateFilter"));
    m_state_filter->addItem(tr("All downloads"), QString {});
    m_state_filter->addItem(tr("Active"), QStringLiteral("active"));
    m_state_filter->addItem(tr("Queued"), QStringLiteral("queued"));
    m_state_filter->addItem(tr("Paused"), QStringLiteral("paused"));
    m_state_filter->addItem(tr("Completed"), QStringLiteral("complete"));
    m_state_filter->addItem(tr("Failed"), QStringLiteral("failed"));
    m_state_filter->addItem(tr("Canceled"), QStringLiteral("canceled"));
    m_state_filter->addItem(tr("Torrents"), QStringLiteral("torrent"));
    m_state_filter->addItem(tr("Resolving"), QStringLiteral("resolving"));
    m_state_filter->addItem(tr("Checking"), QStringLiteral("checking"));
    m_state_filter->addItem(tr("Seeding"), QStringLiteral("seeding"));
    filters->addWidget(m_state_filter);
    m_search = new QLineEdit(this);
    m_search->setObjectName(QStringLiteral("DownloadCenterSearch"));
    m_search->setPlaceholderText(tr("Search files, URLs, and destinations"));
    filters->addWidget(m_search, 1);
    root->addLayout(filters);

    m_model = new DownloadCenterTableModel(this);
    m_filter_model = new DownloadCenterFilterModel(this);
    m_filter_model->setSourceModel(m_model);
    m_table = new DownloadFileTable(this);
    m_table->setDragDropMode(QAbstractItemView::DragOnly);
    m_table->setObjectName(QStringLiteral("DownloadCenterTable"));
    m_table->setModel(m_filter_model);
    m_table->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_table->setSelectionMode(QAbstractItemView::ExtendedSelection);
    m_table->setSortingEnabled(true);
    m_table->setContextMenuPolicy(Qt::CustomContextMenu);
    m_table->verticalHeader()->hide();
    m_table->setHorizontalHeader(new DownloadHeaderView(m_table));
    auto* table_header = m_table->horizontalHeader();
    table_header->setSectionsMovable(true);
    table_header->setSortIndicatorClearable(true);
    m_table->sortByColumn(-1, Qt::AscendingOrder);
    table_header->setContextMenuPolicy(Qt::CustomContextMenu);
    table_header->setStretchLastSection(false);
    for (int column = 0; column < DownloadCenterTableModel::ColumnCount; ++column) {
        table_header->setSectionResizeMode(column, QHeaderView::Interactive);
        table_header->resizeSection(column, DOWNLOAD_COLUMN_DEFAULT_WIDTHS[column]);
    }
    m_table_layout_save_timer = new QTimer(this);
    m_table_layout_save_timer->setSingleShot(true);
    m_table_layout_save_timer->setInterval(500);
    QObject::connect(m_table_layout_save_timer, &QTimer::timeout, this, [this] { save_table_layout(); });
    QObject::connect(table_header, &QHeaderView::sectionMoved, this, [this] {
        if (!m_applying_table_layout)
            schedule_table_layout_save();
    });
    QObject::connect(table_header, &QHeaderView::sectionResized, this, [this] {
        if (!m_applying_table_layout)
            schedule_table_layout_save();
    });
    QObject::connect(table_header, &QWidget::customContextMenuRequested, this, [this](QPoint const& point) { show_table_column_menu(point); });
    root->addWidget(m_table, 1);

    m_details = new QPlainTextEdit(this);
    m_details->setAccessibleName(tr("Torrent details"));
    m_details->setReadOnly(true);
    m_details->setMaximumHeight(145);
    m_details->hide();
    root->addWidget(m_details);
    m_feedback = new QLabel(this);
    m_feedback->setTextFormat(Qt::PlainText);
    m_feedback->setObjectName(QStringLiteral("DownloadCenterFeedback"));
    root->addWidget(m_feedback);

    auto* footer = new QHBoxLayout;
    auto* remove = new QPushButton(tr("Remove selected"), this);
    QObject::connect(remove, &QPushButton::clicked, this, [this] { perform_action("remove"sv); });
    remove->setProperty("downloadAction", QStringLiteral("remove"));
    footer->addWidget(remove);
    auto* remove_scopes = new QToolButton(this);
    remove_scopes->setText(tr("Remove finished…"));
    remove_scopes->setPopupMode(QToolButton::InstantPopup);
    auto* remove_menu = new QMenu(remove_scopes);
    remove_scopes->setMenu(remove_menu);
    auto* remove_completed = remove_menu->addAction(tr("Remove completed queue items"));
    auto* remove_failed = remove_menu->addAction(tr("Remove failed or canceled queue items"));
    remove_menu->addSeparator();
    auto* remove_visible = remove_menu->addAction(tr("Remove visible matches (current status/search)"));
    auto* remove_all_queue = remove_menu->addAction(tr("Remove all managed queue entries…"));
    auto* remove_batch = remove_menu->addAction(tr("Remove a queue batch…"));
    auto* remove_host = remove_menu->addAction(tr("Remove downloads from a host…"));
    auto* remove_site = remove_menu->addAction(tr("Remove downloads from a site (registrable domain)…"));
    QObject::connect(remove_completed, &QAction::triggered, this, [this] { run_dialog("removeCompleted"sv); });
    QObject::connect(remove_failed, &QAction::triggered, this, [this] { run_dialog("removeFailed"sv); });
    QObject::connect(remove_visible, &QAction::triggered, this, [this] { run_dialog("removeVisible"sv); });
    QObject::connect(remove_all_queue, &QAction::triggered, this, [this] { run_dialog("removeManaged"sv); });
    QObject::connect(remove_batch, &QAction::triggered, this, [this] { run_dialog("removeBatch"sv); });
    QObject::connect(remove_host, &QAction::triggered, this, [this] { run_dialog("removeHost"sv); });
    QObject::connect(remove_site, &QAction::triggered, this, [this] { run_dialog("removeSite"sv); });
    footer->addWidget(remove_scopes);
    auto* delete_files = new QPushButton(tr("Delete files…"), this);
    QObject::connect(delete_files, &QPushButton::clicked, this, [this] { perform_action("deleteFiles"sv, true, true); });
    delete_files->setProperty("downloadAction", QStringLiteral("deleteFiles"));
    footer->addWidget(delete_files);
    footer->addStretch(1);
    auto* refresh = new QPushButton(tr("Refresh"), this);
    QObject::connect(refresh, &QPushButton::clicked, this, [this] { refresh_snapshot(); });
    footer->addWidget(refresh);
    auto* close = new QPushButton(tr("Close"), this);
    QObject::connect(close, &QPushButton::clicked, this, &QDialog::hide);
    footer->addWidget(close);
    root->addLayout(footer);

    QObject::connect(m_search, &QLineEdit::textChanged, m_filter_model, [this](QString const& text) {
        m_filter_model->setFilterFixedString(text);
    });
    QObject::connect(m_state_filter, &QComboBox::currentIndexChanged, m_filter_model, [this](int index) {
        m_filter_model->set_state_filter(m_state_filter->itemData(index).toString());
    });
    QObject::connect(m_table, &QTableView::customContextMenuRequested, this, [this](QPoint const& position) {
        show_context_menu(position);
    });
    QObject::connect(m_table, &QTableView::doubleClicked, this, [this] { open_selected_file(false); });
    QObject::connect(m_table->selectionModel(), &QItemSelectionModel::selectionChanged, this, [this] {
        if (!m_restoring_selection)
            update_selection();
    });

    QPointer<DownloadCenterWindow> self(this);
    m_observer_id = RemoteDownloadCenter::the().add_observer([self] {
        if (self)
            self->handle_service_change();
    });

    refresh_appearance();
    apply_display_preferences();
    refresh_snapshot();
}

DownloadCenterWindow::~DownloadCenterWindow()
{
    if (m_observer_id)
        RemoteDownloadCenter::the().remove_observer(m_observer_id);
}

void DownloadCenterWindow::initialize_completion_notifications()
{
    static DownloadCompletionObserver observer;
    observer.initialize();
}

void DownloadCenterWindow::show_for(QWidget* parent, u64 view_id, WebView::IsPrivate is_private)
{
    auto* existing = parent ? parent->findChild<DownloadCenterWindow*>(QStringLiteral("LadybirdDownloadCenterWindow")) : nullptr;
    if (!existing)
        existing = new DownloadCenterWindow(parent, view_id, is_private);
    else
        existing->set_context(view_id, is_private);
    existing->show();
    existing->raise();
    existing->activateWindow();
}

void DownloadCenterWindow::set_context(u64 view_id, WebView::IsPrivate is_private)
{
    if (m_view_id == view_id && m_is_private == is_private)
        return;
    if (m_table_layout_save_timer && m_table_layout_save_timer->isActive()) {
        m_table_layout_save_timer->stop();
        save_table_layout();
    }
    m_table_layout_applied = false;
    m_view_id = view_id;
    m_is_private = is_private;
    setWindowTitle(is_private == WebView::IsPrivate::Yes ? tr("Private Downloads") : tr("Downloads"));
    refresh_snapshot();
}

// Both presentations resolve IDs against a fresh Hub snapshot. Only the native
// dialog may choose local files, confirm removal or authorize overwrites.
class DownloadDialogs {
    Q_DECLARE_TR_FUNCTIONS(DownloadCenterWindow)
public:
    DownloadDialogs(BrowserWindow& window, u64 id)
        : m_parent(&window)
        , m_view_id(id)
    {
    }

    QString run(StringView command, StringView format, JsonArray const& ids)
    {
        if (command == "importSettings"sv) {
            import_preferences_file();
        } else if (command == "exportSettings"sv) {
            export_preferences_file();
        } else {
            JsonObject request;
            request.set("operation"sv, "snapshot"_string);
            request.set("viewId"sv, m_view_id);
            auto snapshot = RemoteDownloadCenter::the().request(request);
            if (!snapshot.is_object() || !snapshot.as_object().get_bool("ok"sv).value_or(false))
                return tr("The download session is no longer available.");
            auto const& object = snapshot.as_object();
            m_preferences = object.get_object("preferences"sv).value_or(JsonObject {});
            m_model.set_rows(copy_json_array(object, "jobs"sv));
            if (command == "import"sv || command == "export"sv) {
                if (format != "json"sv && format != "meta4"sv && format != "aria2"sv && format != "text"sv)
                    return tr("Unknown download list format.");
                if (command == "import"sv)
                    import_metadata(format);
                else
                    export_metadata(format, ids);
            } else if (command == "removeCompleted"sv)
                remove_terminal_queue_entries({ QStringLiteral("complete") });
            else if (command == "removeFailed"sv)
                remove_terminal_queue_entries({ QStringLiteral("failed"), QStringLiteral("canceled") });
            else if (command == "removeVisible"sv)
                remove_ids(ids, tr("the current status and search filters"));
            else if (command == "removeManaged"sv)
                remove_all_managed_queue_entries();
            else if (command == "removeBatch"sv)
                remove_queue_batch();
            else if (command == "removeHost"sv)
                remove_by_host();
            else if (command == "removeSite"sv)
                remove_by_site();
            else if (command == "remove"sv)
                remove_ids(ids, tr("the selection"));
            else if (command == "deleteFiles"sv)
                delete_files(ids);
        }
        return m_feedback;
    }

private:
    void import_metadata(StringView format);
    void export_metadata(StringView format, JsonArray const& ids);
    void import_preferences_file();
    void export_preferences_file();
    void queue_imported_metadata(JsonArray const& records, JsonArray const& warnings);
    void remove_terminal_queue_entries(QStringList const& states);
    void remove_all_managed_queue_entries();
    void remove_queue_batch();
    void remove_by_host();
    void remove_by_site();
    void remove_ids(JsonArray ids, QString const& scope);
    void delete_files(JsonArray const& ids);

    QPointer<BrowserWindow> m_parent;
    u64 m_view_id;
    DownloadCenterTableModel m_model { nullptr };
    JsonObject m_preferences;
    QString m_feedback;
};

QString DownloadCenterWindow::transfer_preferences(BrowserWindow& window, u64 id, WebView::IsPrivate privacy, bool import_file)
{
    return run_dialog(window, id, privacy, import_file ? "importSettings"sv : "exportSettings"sv, {}, {});
}

QString DownloadCenterWindow::run_dialog(BrowserWindow& window, u64 id, WebView::IsPrivate privacy, StringView command, StringView format, JsonArray const& ids)
{
    auto* owner = RemoteView::find(id);
    if (!owner || window.is_private() != privacy || !window.tab_for_view(*owner))
        return tr("The download session is no longer available.");
    return DownloadDialogs(window, id).run(command, format, ids);
}

void DownloadCenterWindow::run_dialog(StringView command, StringView format)
{
    if (!rebind_request_view())
        return;
    JsonArray ids;
    if (command == "removeVisible"sv) {
        for (int i = 0; i < m_filter_model->rowCount(); ++i) {
            auto index = m_filter_model->mapToSource(m_filter_model->index(i, 0));
            if (auto const* row = m_model->row(index.row()))
                ids.must_append(row->get("id"sv).value_or(JsonValue {}));
        }
    } else {
        for (auto const& id : selected_ids())
            ids.must_append(id);
    }
    QPointer<DownloadCenterWindow> self(this);
    auto feedback = run_dialog(*qobject_cast<BrowserWindow*>(parentWidget()), m_view_id, m_is_private, command, format, ids);
    if (self) {
        refresh_snapshot();
        m_feedback->setText(feedback);
    }
}

void DownloadCenterWindow::open_settings(BrowserWindow& window)
{
    auto url = URL::about_settings();
    url.set_fragment("downloads"sv);
    if (Application::the().active_window_if_any() == &window)
        Application::the().activate_or_open_tab_with_url(url);
    else
        (void)window.try_new_tab_from_url(url, Web::HTML::ActivateTab::Yes, BrowserWindow::TabLocation::after_current_tab());
}

void DownloadDialogs::delete_files(JsonArray const& ids)
{
    if (ids.is_empty())
        return;
    QStringList preview;
    for (auto const& id : ids.values()) {
        auto const* row = m_model.row(m_model.row_for_id(id));
        if (!row || !DownloadCenterWindow::can_act(*row, "deleteFiles"sv)) {
            m_feedback = tr("Only completed files can be deleted.");
            return;
        }
        if (preview.size() < 6)
            preview.append(json_string(*row, "destination"sv));
    }
    QMessageBox confirm(QMessageBox::Warning, tr("Delete downloaded files?"), tr("Delete %1 file(s) from disk? This cannot be undone.").arg(ids.size()), QMessageBox::Yes | QMessageBox::Cancel, m_parent);
    confirm.setDefaultButton(QMessageBox::Cancel);
    confirm.setTextFormat(Qt::PlainText);
    confirm.setInformativeText(preview.join(QLatin1Char('\n')));
    if (confirm.exec() != QMessageBox::Yes || !m_parent)
        return;
    JsonObject request;
    request.set("operation"sv, "action"_string);
    request.set("viewId"sv, m_view_id);
    request.set("action"sv, "deleteFiles"_string);
    request.set("confirmed"sv, true);
    request.set("ids"sv, ids);
    auto result = RemoteDownloadCenter::the().request(request);
    if (!result.is_object() || !result.as_object().get_bool("ok"sv).value_or(false))
        m_feedback = result.is_object() ? json_string(result.as_object(), "error"sv) : tr("Could not delete the selected files.");
}

void DownloadDialogs::import_metadata(StringView format)
{
    QString filter;
    if (format == "json"sv)
        filter = tr("Download list (*.json)");
    else if (format == "meta4"sv)
        filter = tr("Metalink 4 (*.meta4 *.metalink *.xml)");
    else if (format == "aria2"sv)
        filter = tr("Aria2 input (*.txt *.aria2)");
    else
        filter = tr("Plain URL list (*.txt)");
    auto file_name = QFileDialog::getOpenFileName(m_parent, tr("Import downloads"), {}, filter);
    if (!m_parent || file_name.isEmpty())
        return;
    QFile file(file_name);
    if (!file.open(QIODevice::ReadOnly)) {
        m_feedback = tr("The selected metadata file could not be opened.");
        return;
    }
    auto data = file.read(MAX_METADATA_BYTES + 1);
    if (data.size() > MAX_METADATA_BYTES) {
        m_feedback = tr("The metadata file exceeds the 8 MiB import limit.");
        return;
    }
    QString error;
    if (format == "meta4"sv) {
        auto parsed = parse_metalink_records(data, error);
        if (!parsed.has_value()) {
            m_feedback = error;
            return;
        }
        JsonObject normalize_request;
        normalize_request.set("operation"sv, "normalizeImportedRecords"_string);
        normalize_request.set("records"sv, parsed.release_value());
        auto normalized = run_download_planner(normalize_request, error);
        if (!error.isEmpty()) {
            m_feedback = error;
            return;
        }
        auto imported = normalized.as_object().get_array("items"sv);
        if (!imported.has_value() || imported->is_empty()) {
            m_feedback = tr("The Meta4 file contains no valid download items.");
            return;
        }
        queue_imported_metadata(*imported, copy_json_array(normalized.as_object(), "warnings"sv));
        return;
    }
    JsonObject import_request;
    import_request.set("operation"sv, "importMetadata"_string);
    import_request.set("format"sv, MUST(String::from_utf8(format)));
    import_request.set("data"sv, ak_string_from_qstring(QString::fromUtf8(data)));
    auto imported = run_download_planner(import_request, error);
    if (!error.isEmpty()) {
        m_feedback = error;
        return;
    }
    auto items = imported.as_object().get_array("items"sv);
    if (!items.has_value() || items->is_empty()) {
        m_feedback = tr("The metadata file contains no valid download items.");
        return;
    }
    queue_imported_metadata(*items, copy_json_array(imported.as_object(), "warnings"sv));
}

void DownloadDialogs::queue_imported_metadata(JsonArray const& records, JsonArray const& warnings)
{
    if (records.is_empty() || records.size() > MAX_METADATA_RECORDS) {
        m_feedback = tr("The import must contain between 1 and 10,000 valid records.");
        return;
    }
    auto directory = json_string(m_preferences, "directory"sv);
    if (directory.isEmpty())
        directory = json_string(m_preferences, "saveDirectory"sv);
    if (directory.isEmpty())
        directory = QFileDialog::getExistingDirectory(m_parent, tr("Choose download folder"));
    if (!m_parent || directory.isEmpty())
        return;
    JsonArray planned_records;
    planned_records.ensure_capacity(records.size());
    auto default_mask = m_preferences.get_string("mask"sv).value_or("*name*.*ext*"_string);
    auto default_subfolder = m_preferences.get_string("subfolder"sv).value_or(String {});
    auto batch = m_preferences.get_integer<u32>("nextBatch"sv).value_or(1);
    if (batch < 1 || batch > 10000)
        batch = 1;
    u32 next_index = 1;
    auto now = QDateTime::currentDateTime();
    for (auto const& value : records.values()) {
        if (!value.is_object())
            continue;
        auto record = value.as_object();
        if (!record.get_object("dateParts"sv).has_value()) {
            auto date_for_mask = now;
            if (auto start_date = record.get_integer<u64>("startDate"sv); start_date.has_value() && *start_date <= static_cast<u64>(NumericLimits<qint64>::max())) {
                auto imported_date = QDateTime::fromMSecsSinceEpoch(static_cast<qint64>(*start_date));
                if (imported_date.isValid())
                    date_for_mask = imported_date.toLocalTime();
            }
            JsonObject date_parts;
            date_parts.set("y"sv, date_for_mask.date().year());
            date_parts.set("m"sv, date_for_mask.date().month());
            date_parts.set("d"sv, date_for_mask.date().day());
            date_parts.set("hh"sv, date_for_mask.time().hour());
            date_parts.set("mm"sv, date_for_mask.time().minute());
            date_parts.set("ss"sv, date_for_mask.time().second());
            record.set("dateParts"sv, AK::move(date_parts));
        }
        record.remove("viewId"sv);
        if (!record.get_string("mask"sv).has_value())
            record.set("mask"sv, default_mask);
        if (!record.get_string("subfolder"sv).has_value() && !default_subfolder.is_empty())
            record.set("subfolder"sv, default_subfolder);
        if (!record.get_integer<u32>("batch"sv).has_value())
            record.set("batch"sv, batch);
        if (!record.get_integer<u32>("idx"sv).has_value())
            record.set("idx"sv, next_index);
        ++next_index;
        planned_records.must_append(AK::move(record));
    }
    JsonObject rename_request;
    rename_request.set("operation"sv, "rename"_string);
    rename_request.set("candidates"sv, AK::move(planned_records));
    QString error;
    auto renamed = run_download_planner(rename_request, error);
    if (!error.isEmpty()) {
        m_feedback = error;
        return;
    }
    auto items = renamed.as_object().get_array("files"sv);
    if (!items.has_value() || items->is_empty()) {
        m_feedback = tr("The filename mask did not produce safe paths for the imported records.");
        return;
    }
    QString preview = tr("Destination: %1\nConflict policy: %2\nStart paused: %3").arg(directory, qstring_from_ak_string(m_preferences.get_string("conflict"sv).value_or("uniquify"_string)), m_preferences.get_bool("startPaused"sv).value_or(false) ? tr("Yes") : tr("No"));
    size_t previewed_paths = 0;
    for (auto const& item : items->values()) {
        if (previewed_paths >= 5 || !item.is_object())
            break;
        auto relative_path = item.as_object().get_string("relativePath"sv);
        if (relative_path.has_value()) {
            preview += QStringLiteral("\n• ") + qstring_from_ak_string(*relative_path);
            ++previewed_paths;
        }
    }
    auto warning_summary = summarize_planner_warnings(warnings);
    if (!warning_summary.isEmpty())
        preview += QStringLiteral("\n\n") + warning_summary;
    auto answer = QMessageBox::question(m_parent, tr("Queue imported downloads?"), tr("Queue %1 item(s)?\n\n%2").arg(items->size()).arg(preview), QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel);
    if (!m_parent || answer != QMessageBox::Yes)
        return;

    auto conflict = m_preferences.get_string("conflict"sv).value_or("uniquify"_string);
    bool confirm_overwrite = false;
    if (conflict == "overwrite"sv) {
        auto overwrite = QMessageBox::warning(m_parent, tr("Replace existing files?"), tr("Files with matching names in the destination may be replaced. Continue?"), QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel);
        if (!m_parent || overwrite != QMessageBox::Yes)
            return;
        confirm_overwrite = true;
    }
    JsonObject enqueue_request;
    enqueue_request.set("operation"sv, "enqueue"_string);
    enqueue_request.set("viewId"sv, m_view_id);
    enqueue_request.set("directory"sv, ak_string_from_qstring(directory));
    enqueue_request.set("items"sv, *items);
    enqueue_request.set("expectedBatch"sv, batch);
    enqueue_request.set("startPaused"sv, m_preferences.get_bool("startPaused"sv).value_or(false));
    enqueue_request.set("conflict"sv, conflict);
    if (confirm_overwrite)
        enqueue_request.set("confirmOverwrite"sv, true);
    auto result = RemoteDownloadCenter::the().request(enqueue_request);
    if (!result.is_object() || !result.as_object().get_bool("ok"sv).value_or(false)) {
        auto message = result.is_object() ? json_string(result.as_object(), "error"sv) : tr("The Hub rejected the imported queue request.");
        if (result.is_object() && result.as_object().get_integer<u32>("nextBatch"sv).has_value()) {
            message = tr("The batch counter changed in another window. Refresh the queue and import again.");
        }
        m_feedback = message;
        return;
    }
    m_feedback = tr("Queued %1 imported download(s).").arg(items->size());
}

void DownloadDialogs::export_metadata(StringView format, JsonArray const& ids)
{
    if (ids.is_empty()) {
        m_feedback = tr("Select one or more downloads to export.");
        return;
    }
    JsonArray records;
    records.ensure_capacity(ids.size());
    for (auto const& id : ids.values()) {
        auto row_index = m_model.row_for_id(id);
        auto const* row = m_model.row(row_index);
        if (!row)
            continue;
        if (row->get_string("kind"sv) == "torrent"sv) {
            m_feedback = tr("Torrent sources cannot be exported. Select only web downloads.");
            return;
        }
        auto candidate = row->get_object("candidate"sv);
        JsonObject record = candidate.value_or(JsonObject {});
        auto url = record.get_string("url"sv).value_or(row->get_string("url"sv).value_or(String {}));
        if (url.is_empty())
            continue;
        record.set("url"sv, url);
        if (!record.get_string("filename"sv).has_value()) {
            auto destination = qstring_from_ak_string(row->get_string("destination"sv).value_or(String {}));
            if (!destination.isEmpty())
                record.set("filename"sv, ak_string_from_qstring(QFileInfo(destination).fileName()));
        }
        record.remove("viewId"sv);
        records.must_append(record);
    }
    if (records.is_empty()) {
        m_feedback = tr("The selected rows contain no exportable URLs.");
        return;
    }
    QString error;
    JsonObject normalize_request;
    normalize_request.set("operation"sv, "normalizeImportedRecords"_string);
    normalize_request.set("records"sv, records);
    auto normalized = run_download_planner(normalize_request, error);
    if (!error.isEmpty()) {
        m_feedback = error;
        return;
    }
    auto normalized_items = normalized.as_object().get_array("items"sv);
    if (!normalized_items.has_value() || normalized_items->is_empty()) {
        m_feedback = tr("The selection contains no valid metadata records.");
        return;
    }
    QByteArray output;
    bool meta4_omits_fields = false;
    QString export_warnings;
    if (format == "meta4"sv) {
        for (auto const& value : normalized_items->values()) {
            if (!value.is_object())
                continue;
            auto const& item = value.as_object();
            auto kind = item.get_string("kind"sv);
            if (item.get_string("pageTitle"sv).has_value() || item.get_integer<u64>("startDate"sv).has_value() || item.get_string("mime"sv).has_value() || item.get_string("sourceUrl"sv).has_value() || (kind.has_value() && *kind != "link"sv))
                meta4_omits_fields = true;
        }
        output = write_metalink(*normalized_items, error);
        if (!error.isEmpty()) {
            m_feedback = error;
            return;
        }
    } else {
        JsonObject export_request;
        export_request.set("operation"sv, "exportMetadata"_string);
        export_request.set("format"sv, MUST(String::from_utf8(format)));
        export_request.set("items"sv, *normalized_items);
        auto exported = run_download_planner(export_request, error);
        if (!error.isEmpty()) {
            m_feedback = error;
            return;
        }
        output = json_string(exported.as_object(), "data"sv).toUtf8();
        export_warnings = summarize_planner_warnings(copy_json_array(exported.as_object(), "warnings"sv));
    }
    auto suffix = format == "json"sv ? QStringLiteral("json") : format == "meta4"sv ? QStringLiteral("meta4")
        : format == "aria2"sv                                                       ? QStringLiteral("txt")
                                                                                    : QStringLiteral("txt");
    auto path = QFileDialog::getSaveFileName(m_parent, tr("Export selected downloads"), QStringLiteral("downloads.") + suffix, tr("Metadata files (*.%1)").arg(suffix));
    if (!m_parent || path.isEmpty())
        return;
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly) || file.write(output) != output.size() || !file.commit()) {
        m_feedback = tr("The metadata file could not be written.");
        return;
    }
    auto export_status = tr("Exported %1 selected download(s).").arg(normalized_items->size());
    if (meta4_omits_fields)
        export_status += tr(" Meta4 omits page title, start date, MIME, source-page data, and non-link kind.");
    if (!export_warnings.isEmpty())
        export_status += QStringLiteral("\n") + export_warnings;
    m_feedback = export_status;
}

// Settings travel between machines. Keep paths, recent searches, proxy
// credentials and network/automatic-start permissions local to the owner.
static JsonObject portable_preferences(JsonObject const& source)
{
    JsonObject filtered;
    for (auto key : { "globalLimit"sv, "perHostLimit"sv, "hostLimits"sv, "startPaused"sv, "conflict"sv,
             "retryCount"sv, "retryDelayMs"sv, "completionNotifications"sv, "soundNotifications"sv,
             "showURL"sv, "showTooltips"sv, "removeMissingOnStart"sv, "mask"sv, "subfolder"sv,
             "presets"sv, "enabledPresetIds"sv, "tableLayout"sv, "openManagerOnQueue"sv,
             "toolbarPopoverHeight"sv, "scope"sv, "includeLinks"sv, "includeMedia"sv, "includeText"sv,
             "queryMode"sv, "inverted"sv, "torrentStartPaused"sv, "torrentActive"sv, "torrentPeers"sv,
             "torrentDownloadKiB"sv, "torrentUploadKiB"sv, "torrentRatio"sv, "torrentMinutes"sv }) {
        if (auto value = source.get(key); value.has_value())
            filtered.set(key, *value);
    }
    return filtered;
}

void DownloadDialogs::export_preferences_file()
{
    JsonObject request;
    request.set("operation"sv, "getPreferences"_string);
    request.set("viewId"sv, m_view_id);
    auto result = RemoteDownloadCenter::the().request(request);
    if (!result.is_object() || !result.as_object().get_bool("ok"sv).value_or(false)) {
        m_feedback = tr("Download settings could not be read from this session.");
        return;
    }
    auto preferences = result.as_object().get_object("preferences"sv);
    if (!preferences.has_value()) {
        m_feedback = tr("The download service returned no settings.");
        return;
    }
    JsonObject document;
    document.set("format"sv, "ladybird-download-center-settings-v1"_string);
    document.set("version"sv, 1u);
    document.set("preferences"sv, portable_preferences(*preferences));
    auto serialized = JsonValue { AK::move(document) }.serialized();
    auto path = QFileDialog::getSaveFileName(m_parent, tr("Export download settings"), QStringLiteral("download-settings.json"), tr("JSON settings (*.json)"));
    if (!m_parent || path.isEmpty())
        return;
    QSaveFile file(path);
    auto bytes = serialized.bytes();
    if (!file.open(QIODevice::WriteOnly) || file.write(reinterpret_cast<char const*>(bytes.data()), static_cast<qint64>(bytes.size())) != static_cast<qint64>(bytes.size()) || !file.commit()) {
        m_feedback = tr("The settings file could not be written.");
        return;
    }
    m_feedback = tr("Exported picker and queue settings.");
}

void DownloadDialogs::import_preferences_file()
{
    auto path = QFileDialog::getOpenFileName(m_parent, tr("Import download settings"), {}, tr("JSON settings (*.json)"));
    if (!m_parent || path.isEmpty())
        return;
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly) || file.size() > 2 * 1024 * 1024) {
        m_feedback = tr("The settings file could not be read or exceeds the 2 MiB limit.");
        return;
    }
    auto input = file.readAll();
    auto parsed = JsonValue::from_string(StringView(input.constData(), static_cast<size_t>(input.size())));
    if (parsed.is_error() || !parsed.value().is_object()) {
        m_feedback = tr("The settings file is not valid JSON.");
        return;
    }
    auto const& document = parsed.value().as_object();
    auto format = document.get_string("format"sv);
    if (!format.has_value() || *format != "ladybird-download-center-settings-v1"sv || document.get_integer<u32>("version"sv).value_or(0) != 1) {
        m_feedback = tr("This file is not a supported download settings export.");
        return;
    }
    auto imported = document.get_object("preferences"sv);
    if (!imported.has_value()) {
        m_feedback = tr("The settings file contains no preferences.");
        return;
    }
    auto preferences = portable_preferences(*imported);
    if (preferences.size() == 0) {
        m_feedback = tr("The settings file contains no supported settings.");
        return;
    }
    auto presets = preferences.get_array("presets"sv);
    auto enabled = preferences.get_array("enabledPresetIds"sv);
    auto prompt = tr("Apply %1 settings, including %2 saved file types and %3 enabled types? Local paths, recent items and network permissions will not change.")
                      .arg(preferences.size())
                      .arg(presets.has_value() ? presets->size() : 0)
                      .arg(enabled.has_value() ? enabled->size() : 0);
    if (QMessageBox::question(m_parent, tr("Apply download settings"), prompt, QMessageBox::Apply | QMessageBox::Cancel, QMessageBox::Cancel) != QMessageBox::Apply || !m_parent)
        return;
    JsonObject request;
    request.set("operation"sv, "preferences"_string);
    request.set("viewId"sv, m_view_id);
    request.set("preferences"sv, AK::move(preferences));
    auto result = RemoteDownloadCenter::the().request(request);
    if (!result.is_object() || !result.as_object().get_bool("ok"sv).value_or(false)) {
        m_feedback = result.is_object() ? json_string(result.as_object(), "error"sv) : tr("The service rejected the settings import.");
        return;
    }
    m_feedback = tr("Imported queue and picker settings. New picker dialogs will use them.");
}

void DownloadDialogs::remove_terminal_queue_entries(QStringList const& states)
{
    auto ids = m_model.managed_terminal_ids(states);
    if (ids.is_empty()) {
        m_feedback = tr("There are no matching finished queue items to remove.");
        return;
    }
    auto answer = QMessageBox::question(m_parent, tr("Remove finished queue items?"), tr("Remove %1 finished managed queue item(s) from the list? Downloaded files are kept.").arg(ids.size()), QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel);
    if (!m_parent || answer != QMessageBox::Yes)
        return;
    JsonObject request;
    request.set("operation"sv, "action"_string);
    request.set("viewId"sv, m_view_id);
    request.set("action"sv, "remove"_string);
    request.set("ids"sv, AK::move(ids));
    auto result = RemoteDownloadCenter::the().request(request);
    if (!result.is_object() || !result.as_object().get_bool("ok"sv).value_or(false)) {
        m_feedback = result.is_object() ? json_string(result.as_object(), "error"sv) : tr("The download service did not respond.");
        return;
    }
    m_feedback = tr("Finished queue items were removed; downloaded files were kept.");
}

void DownloadDialogs::remove_ids(JsonArray ids, QString const& scope)
{
    if (ids.is_empty()) {
        m_feedback = tr("No downloads match that removal scope.");
        return;
    }
    bool has_running = false;
    for (auto const& id : ids.values()) {
        auto row_index = m_model.row_for_id(id);
        auto const* row = m_model.row(row_index);
        if (row && is_active_download(*row)) {
            has_running = true;
            break;
        }
    }
    auto prompt = tr("Remove %1 download(s) matching %2? Files already on disk will be kept.").arg(ids.size()).arg(scope);
    if (has_running)
        prompt += tr("\n\nRunning transfers will be canceled first.");
    if (QMessageBox::question(m_parent, tr("Confirm download removal"), prompt, QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel) != QMessageBox::Yes || !m_parent)
        return;
    JsonObject request;
    request.set("operation"sv, "action"_string);
    request.set("viewId"sv, m_view_id);
    request.set("action"sv, "remove"_string);
    request.set("ids"sv, AK::move(ids));
    if (has_running)
        request.set("confirmed"sv, true);
    auto result = RemoteDownloadCenter::the().request(request);
    if (!result.is_object() || !result.as_object().get_bool("ok"sv).value_or(false)) {
        m_feedback = result.is_object() ? json_string(result.as_object(), "error"sv) : tr("The download service did not respond.");
        return;
    }
    m_feedback = tr("Matching downloads were removed; downloaded files were kept.");
}

void DownloadDialogs::remove_all_managed_queue_entries()
{
    JsonArray ids;
    for (int row_index = 0; row_index < m_model.rowCount(); ++row_index) {
        auto const* row = m_model.row(row_index);
        if (!row)
            continue;
        auto id = row->get_string("id"sv);
        if (id.has_value() && id->bytes_as_string_view().starts_with("queue:"sv))
            ids.must_append(*id);
    }
    remove_ids(AK::move(ids), tr("all managed queue entries"));
}

void DownloadDialogs::remove_queue_batch()
{
    struct BatchChoice {
        u32 id { 0 };
        size_t rows { 0 };
        size_t running { 0 };
    };
    Vector<BatchChoice> batches;
    for (int row_index = 0; row_index < m_model.rowCount(); ++row_index) {
        auto const* row = m_model.row(row_index);
        if (!row)
            continue;
        auto id = row->get_string("id"sv);
        auto batch = row->get_integer<u32>("queueBatch"sv);
        if (!id.has_value() || !id->bytes_as_string_view().starts_with("queue:"sv) || !batch.has_value())
            continue;
        auto found = batches.find_if([&](auto const& item) { return item.id == *batch; });
        if (found == batches.end())
            batches.append({ *batch, 1, is_active_download(*row) ? 1u : 0u });
        else {
            ++found->rows;
            if (is_active_download(*row))
                ++found->running;
        }
    }
    if (batches.is_empty()) {
        m_feedback = tr("There are no managed queue batches to remove.");
        return;
    }
    QStringList labels;
    for (auto const& batch : batches)
        labels.append(tr("Batch %1 (%2 entries)").arg(batch.id).arg(batch.rows));
    bool accepted = false;
    auto selected = QInputDialog::getItem(m_parent, tr("Remove queue batch"), tr("Choose an enqueue batch:"), labels, 0, false, &accepted);
    if (!m_parent || !accepted)
        return;
    auto index = labels.indexOf(selected);
    if (index < 0 || static_cast<size_t>(index) >= batches.size())
        return;
    auto const batch = batches[static_cast<size_t>(index)];
    auto prompt = tr("Remove all %1 entries in queue batch %2? Existing files will be kept.").arg(batch.rows).arg(batch.id);
    if (batch.running)
        prompt += tr("\n\n%1 running transfer(s) will be canceled first.").arg(batch.running);
    if (QMessageBox::question(m_parent, tr("Confirm batch removal"), prompt, QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel) != QMessageBox::Yes || !m_parent)
        return;
    JsonObject request;
    request.set("operation"sv, "action"_string);
    request.set("viewId"sv, m_view_id);
    request.set("action"sv, "removeBatch"_string);
    request.set("batch"sv, batch.id);
    if (batch.running)
        request.set("confirmed"sv, true);
    auto result = RemoteDownloadCenter::the().request(request);
    if (!result.is_object() || !result.as_object().get_bool("ok"sv).value_or(false)) {
        m_feedback = result.is_object() ? json_string(result.as_object(), "error"sv) : tr("The download service did not respond.");
        return;
    }
    m_feedback = tr("Queue batch %1 was removed; files were kept.").arg(batch.id);
}

void DownloadDialogs::remove_by_host()
{
    QSet<QString> host_set;
    for (int row_index = 0; row_index < m_model.rowCount(); ++row_index) {
        auto const* row = m_model.row(row_index);
        if (!row)
            continue;
        QUrl url(json_string(*row, "url"sv));
        if (!url.isValid() || url.host().isEmpty())
            continue;
        host_set.insert(url.host().toLower());
    }
    if (host_set.isEmpty()) {
        m_feedback = tr("No downloads with a URL host are available.");
        return;
    }
    QStringList hosts = host_set.values();
    hosts.sort(Qt::CaseInsensitive);
    bool accepted = false;
    auto host = QInputDialog::getItem(m_parent, tr("Remove downloads by host"), tr("Choose an exact source host:"), hosts, 0, false, &accepted);
    if (!m_parent || !accepted || host.isEmpty())
        return;
    JsonArray ids;
    for (int row_index = 0; row_index < m_model.rowCount(); ++row_index) {
        auto const* row = m_model.row(row_index);
        if (!row)
            continue;
        QUrl url(json_string(*row, "url"sv));
        if (!url.isValid() || url.host().compare(host, Qt::CaseInsensitive) != 0)
            continue;
        if (auto id = row->get("id"sv); id.has_value())
            ids.must_append(*id);
    }
    remove_ids(AK::move(ids), tr("host %1").arg(host));
}

void DownloadDialogs::remove_by_site()
{
    QMap<QString, JsonArray> ids_by_site;
    for (int row_index = 0; row_index < m_model.rowCount(); ++row_index) {
        auto const* row = m_model.row(row_index);
        if (!row)
            continue;
        auto site = registrable_site_key(QUrl(json_string(*row, "url"sv)));
        if (site.isEmpty())
            continue;
        if (auto id = row->get("id"sv); id.has_value())
            ids_by_site[site].must_append(*id);
    }
    if (ids_by_site.isEmpty()) {
        m_feedback = tr("No downloads with a registrable site are available.");
        return;
    }

    QStringList labels;
    QHash<QString, QString> site_for_label;
    for (auto it = ids_by_site.cbegin(); it != ids_by_site.cend(); ++it) {
        auto label = tr("%1 (%2 downloads)").arg(it.key()).arg(it.value().size());
        labels.append(label);
        site_for_label.insert(label, it.key());
    }
    bool accepted = false;
    auto label = QInputDialog::getItem(m_parent, tr("Remove downloads by site"), tr("Choose a registrable domain (subdomains are included):"), labels, 0, false, &accepted);
    if (!m_parent || !accepted || !site_for_label.contains(label))
        return;
    auto selected_site = site_for_label.value(label);
    remove_ids(ids_by_site.take(selected_site), tr("site %1, including its subdomains").arg(selected_site));
}

void DownloadCenterWindow::open_picker()
{
    if (!rebind_request_view())
        return;
    auto* window = qobject_cast<BrowserWindow*>(parentWidget());
    if (!window) {
        m_feedback->setText(tr("The source browser window is no longer available."));
        return;
    }
    DownloadPickerDialog::open_for(*window, m_view_id, m_is_private);
    refresh_snapshot();
}

void DownloadCenterWindow::open_quick_picker()
{
    if (!rebind_request_view())
        return;
    auto* window = qobject_cast<BrowserWindow*>(parentWidget());
    if (!window) {
        m_feedback->setText(tr("The source browser window is no longer available."));
        return;
    }
    DownloadPickerDialog::open_quick_for(*window, m_view_id, m_is_private);
    refresh_snapshot();
}

bool DownloadCenterWindow::rebind_request_view()
{
    auto* window = qobject_cast<BrowserWindow*>(parentWidget());
    if (!window || window->is_private() != m_is_private) {
        m_feedback->setText(tr("The browser window for this download session is no longer available."));
        return false;
    }

    if (auto* tab = window->current_tab(); tab && tab->is_loaded()) {
        m_view_id = tab->view().view_id();
        return true;
    }

    Optional<u64> first_loaded_view;
    window->for_each_tab([&](Tab& tab) {
        if (!first_loaded_view.has_value())
            first_loaded_view = tab.view().view_id();
    });
    if (!first_loaded_view.has_value()) {
        m_feedback->setText(tr("Open a loaded tab in this window to manage its downloads."));
        return false;
    }
    m_view_id = first_loaded_view.value();
    return true;
}

void DownloadCenterWindow::refresh_snapshot()
{
    if (!rebind_request_view())
        return;
    JsonObject request;
    request.set("operation"sv, "snapshot"_string);
    request.set("viewId"sv, m_view_id);
    auto result = RemoteDownloadCenter::the().request(request);
    if (!result.is_object() || !result.as_object().get_bool("ok"sv).value_or(false)) {
        report_request_error("snapshot"sv, result);
        return;
    }
    auto const& object = result.as_object();
    auto previous_selection = selected_ids();
    m_restoring_selection = true;
    Optional<JsonValue> top_row_id;
    auto top_index = m_table->indexAt(QPoint(1, 1));
    if (!top_index.isValid() && m_filter_model->rowCount() > 0)
        top_index = m_filter_model->index(0, 0);
    if (top_index.isValid()) {
        auto source_index = m_filter_model->mapToSource(top_index);
        if (auto const* row = m_model->row(source_index.row())) {
            if (auto id = row->get("id"sv); id.has_value())
                top_row_id = *id;
        }
    }
    auto sort_section = m_table->horizontalHeader()->sortIndicatorSection();
    auto sort_order = m_table->horizontalHeader()->sortIndicatorOrder();
    if (auto rows = object.get_array("jobs"sv); rows.has_value())
        m_model->set_rows(*rows);
    if (sort_section >= 0)
        m_filter_model->sort(sort_section, sort_order);
    if (auto preferences = object.get_object("preferences"sv); preferences.has_value()) {
        bool layout_changed = !m_preferences.get("tableLayout"sv).value_or(JsonValue {}).equals(preferences->get("tableLayout"sv).value_or(JsonValue {}));
        m_preferences = *preferences;
        m_global_limit = preferences->get_integer<u32>("globalLimit"sv).value_or(4);
        if (!m_table_layout_applied || (layout_changed && !m_table_layout_save_timer->isActive()))
            restore_table_layout();
        apply_display_preferences();
    }
    for (auto const& download : RemoteDownloads::the().downloads_of_session(m_is_private))
        m_model->update_native_download(download);
    m_table->selectionModel()->clearSelection();
    for (auto const& id : previous_selection) {
        auto source_row = m_model->row_for_id(id);
        if (source_row < 0)
            continue;
        auto proxy_index = m_filter_model->mapFromSource(m_model->index(source_row, 0));
        if (proxy_index.isValid())
            m_table->selectionModel()->select(proxy_index, QItemSelectionModel::Select | QItemSelectionModel::Rows);
    }
    if (top_row_id.has_value()) {
        auto source_row = m_model->row_for_id(*top_row_id);
        if (source_row >= 0) {
            auto proxy_index = m_filter_model->mapFromSource(m_model->index(source_row, 0));
            if (proxy_index.isValid())
                m_table->scrollTo(proxy_index, QAbstractItemView::PositionAtTop);
        }
    }
    m_restoring_selection = false;
    update_selection();
    update_summary();
}

void DownloadCenterWindow::apply_display_preferences()
{
    if (auto* button = findChild<QPushButton*>(QStringLiteral("DownloadCenterAddTorrent")))
        button->setEnabled(m_preferences.get_bool("torrentEnabled"sv).value_or(true));
    auto show_url = m_preferences.get_bool("showURL"sv).value_or(true);
    auto show_tooltips = m_preferences.get_bool("showTooltips"sv).value_or(true);
    m_model->set_display_preferences(show_url, show_tooltips);
    bool source_hidden_by_layout = false;
    if (auto layout = m_preferences.get_object("tableLayout"sv); layout.has_value()) {
        if (auto hidden = layout->get_array("hidden"sv); hidden.has_value()) {
            for (auto const& value : hidden->values()) {
                if (value.is_string() && value.as_string() == "source"sv) {
                    source_hidden_by_layout = true;
                    break;
                }
            }
        }
    }
    m_table->setColumnHidden(DownloadCenterTableModel::Address, !show_url || source_hidden_by_layout);
}

void DownloadCenterWindow::apply_default_table_layout()
{
    auto* header = m_table->horizontalHeader();
    for (int column = 0; column < DownloadCenterTableModel::ColumnCount; ++column) {
        auto visual = header->visualIndex(column);
        if (visual != column)
            header->moveSection(visual, column);
        header->resizeSection(column, DOWNLOAD_COLUMN_DEFAULT_WIDTHS[column]);
        m_table->setColumnHidden(column, false);
    }
}

void DownloadCenterWindow::restore_table_layout()
{
    auto* header = m_table->horizontalHeader();
    m_applying_table_layout = true;
    auto layout = m_preferences.get_object("tableLayout"sv);
    bool valid_layout = layout.has_value() && layout->get_integer<u8>("version"sv).value_or(0) == 1;
    Vector<int> order;
    if (valid_layout) {
        auto saved_order = layout->get_array("order"sv);
        valid_layout = saved_order.has_value() && saved_order->size() == static_cast<size_t>(DownloadCenterTableModel::ColumnCount);
        QSet<int> seen_columns;
        if (saved_order.has_value()) {
            for (auto const& value : saved_order->values()) {
                if (!value.is_string()) {
                    valid_layout = false;
                    continue;
                }
                auto column = download_column_for_id(value.as_string().bytes_as_string_view());
                if (!column.has_value() || seen_columns.contains(*column)) {
                    valid_layout = false;
                    continue;
                }
                seen_columns.insert(*column);
                order.append(*column);
            }
        }
        valid_layout = valid_layout && order.size() == static_cast<size_t>(DownloadCenterTableModel::ColumnCount);
    }

    if (!valid_layout) {
        apply_default_table_layout();
        m_applying_table_layout = false;
        m_table_layout_applied = true;
        return;
    }

    for (int target_visual = 0; target_visual < static_cast<int>(order.size()); ++target_visual) {
        auto logical = order[static_cast<size_t>(target_visual)];
        auto current_visual = header->visualIndex(logical);
        if (current_visual != target_visual)
            header->moveSection(current_visual, target_visual);
    }
    if (auto widths = layout->get_object("widths"sv); widths.has_value()) {
        for (int column = 0; column < DownloadCenterTableModel::ColumnCount; ++column) {
            auto width = widths->get_integer<u32>(download_column_id(column));
            if (width.has_value())
                header->resizeSection(column, static_cast<int>(clamp(*width, 40u, 1600u)));
        }
    }
    QSet<int> hidden_columns;
    if (auto hidden = layout->get_array("hidden"sv); hidden.has_value()) {
        for (auto const& value : hidden->values()) {
            if (!value.is_string())
                continue;
            if (auto column = download_column_for_id(value.as_string().bytes_as_string_view()); column.has_value())
                hidden_columns.insert(*column);
        }
    }
    for (int column = 0; column < DownloadCenterTableModel::ColumnCount; ++column) {
        auto required = column == DownloadCenterTableModel::Name || column == DownloadCenterTableModel::Status;
        m_table->setColumnHidden(column, !required && hidden_columns.contains(column));
    }
    m_applying_table_layout = false;
    m_table_layout_applied = true;
}

void DownloadCenterWindow::schedule_table_layout_save()
{
    if (m_table_layout_save_timer)
        m_table_layout_save_timer->start();
}

void DownloadCenterWindow::save_table_layout()
{
    if (!rebind_request_view())
        return;
    auto* header = m_table->horizontalHeader();
    JsonArray order;
    JsonArray hidden;
    JsonObject widths;
    for (int visual = 0; visual < DownloadCenterTableModel::ColumnCount; ++visual) {
        auto logical = header->logicalIndex(visual);
        auto id = download_column_id(logical);
        order.must_append(MUST(String::from_utf8(id)));
    }
    bool source_hidden_by_layout = false;
    if (auto layout = m_preferences.get_object("tableLayout"sv); layout.has_value()) {
        if (auto saved_hidden = layout->get_array("hidden"sv); saved_hidden.has_value()) {
            for (auto const& value : saved_hidden->values()) {
                if (value.is_string() && value.as_string() == "source"sv) {
                    source_hidden_by_layout = true;
                    break;
                }
            }
        }
    }
    for (int column = 0; column < DownloadCenterTableModel::ColumnCount; ++column) {
        auto id = download_column_id(column);
        auto hidden_by_layout = m_table->isColumnHidden(column);
        if (column == DownloadCenterTableModel::Address && !m_preferences.get_bool("showURL"sv).value_or(true))
            hidden_by_layout = source_hidden_by_layout;
        if (hidden_by_layout)
            hidden.must_append(MUST(String::from_utf8(id)));
        widths.set(id, static_cast<u32>(clamp(header->sectionSize(column), 40, 1600)));
    }
    JsonObject layout;
    layout.set("version"sv, 1u);
    layout.set("order"sv, AK::move(order));
    layout.set("hidden"sv, AK::move(hidden));
    layout.set("widths"sv, AK::move(widths));
    JsonObject preferences;
    preferences.set("tableLayout"sv, AK::move(layout));
    JsonObject request;
    request.set("operation"sv, "preferences"_string);
    request.set("viewId"sv, m_view_id);
    request.set("preferences"sv, AK::move(preferences));
    auto result = RemoteDownloadCenter::the().request(request);
    if (!result.is_object() || !result.as_object().get_bool("ok"sv).value_or(false)) {
        m_feedback->setText(tr("The table layout could not be saved to this browser session."));
        return;
    }
    if (auto snapshot = result.as_object().get_object("snapshot"sv); snapshot.has_value()) {
        if (auto saved = snapshot->get_object("preferences"sv); saved.has_value())
            m_preferences = *saved;
    }
}

void DownloadCenterWindow::reset_table_layout()
{
    m_preferences.remove("tableLayout"sv);
    m_applying_table_layout = true;
    apply_default_table_layout();
    m_applying_table_layout = false;
    apply_display_preferences();
    schedule_table_layout_save();
}

void DownloadCenterWindow::show_table_column_menu(QPoint const& point)
{
    QMenu menu(this);
    auto* header = m_table->horizontalHeader();
    for (int column = 0; column < DownloadCenterTableModel::ColumnCount; ++column) {
        auto label = m_model->headerData(column, Qt::Horizontal, Qt::DisplayRole).toString();
        auto* action = menu.addAction(label);
        action->setCheckable(true);
        action->setChecked(!m_table->isColumnHidden(column));
        auto required = column == DownloadCenterTableModel::Name || column == DownloadCenterTableModel::Status;
        action->setEnabled(!required && (column != DownloadCenterTableModel::Address || m_preferences.get_bool("showURL"sv).value_or(true)));
        if (required)
            action->setToolTip(tr("File and Status columns are always shown."));
        else if (column == DownloadCenterTableModel::Address && !m_preferences.get_bool("showURL"sv).value_or(true))
            action->setToolTip(tr("Enable source URLs in Queue settings to show this column."));
        QObject::connect(action, &QAction::toggled, &menu, [this, column](bool visible) {
            m_table->setColumnHidden(column, !visible);
            schedule_table_layout_save();
        });
    }
    menu.addSeparator();
    auto* reset = menu.addAction(tr("Reset columns to defaults"));
    QObject::connect(reset, &QAction::triggered, &menu, [this] { reset_table_layout(); });
    menu.exec(header->mapToGlobal(point));
}

void DownloadCenterWindow::handle_service_change()
{
    schedule_refresh();
}

void DownloadCenterWindow::schedule_refresh()
{
    if (m_refresh_pending)
        return;
    m_refresh_pending = true;
    QTimer::singleShot(0, this, [this] {
        m_refresh_pending = false;
        if (isVisible())
            refresh_snapshot();
    });
}

Vector<JsonValue> DownloadCenterWindow::selected_ids() const
{
    Vector<JsonValue> ids;
    auto rows = m_table->selectionModel()->selectedRows();
    ids.ensure_capacity(rows.size());
    for (auto const& proxy_index : rows) {
        auto source_index = m_filter_model->mapToSource(proxy_index);
        auto const* row = m_model->row(source_index.row());
        if (!row)
            continue;
        if (auto id = row->get("id"sv); id.has_value())
            ids.append(*id);
    }
    return ids;
}

void DownloadCenterWindow::perform_action(StringView action, bool selected_only, bool confirm_file_deletion)
{
    if (!rebind_request_view())
        return;
    auto ids = selected_only ? selected_ids() : Vector<JsonValue> {};
    if (selected_only && ids.is_empty()) {
        m_feedback->setText(tr("Select one or more downloads first."));
        return;
    }
    if (selected_only && !selection_supports(action))
        return;
    if (action.starts_with("move"sv))
        m_table->sortByColumn(-1, Qt::AscendingOrder);
    if (confirm_file_deletion || action == "remove"sv) {
        run_dialog(action);
        return;
    }
    JsonArray id_array;
    for (auto& id : ids)
        id_array.must_append(AK::move(id));
    JsonObject request;
    request.set("operation"sv, "action"_string);
    request.set("viewId"sv, m_view_id);
    request.set("action"sv, MUST(String::from_utf8(action)));
    request.set("ids"sv, AK::move(id_array));
    auto result = RemoteDownloadCenter::the().request(request);
    if (!result.is_object() || !result.as_object().get_bool("ok"sv).value_or(false)) {
        report_request_error(action, result);
        return;
    }
    m_feedback->setText(tr("Updated the selected downloads."));
    refresh_snapshot();
}

void DownloadCenterWindow::edit_queue_preferences()
{
    if (!rebind_request_view())
        return;
    QDialog dialog(this);
    dialog.setObjectName(QStringLiteral("DownloadQueuePreferencesDialog"));
    dialog.setWindowTitle(tr("Download queue settings"));
    dialog.setFont(font());
    auto const& panel = Theme::panel();
    auto dialog_radius = Theme::chrome_corner_radius(8);
    dialog.setStyleSheet(QStringLiteral(R"(
        QDialog#DownloadQueuePreferencesDialog { background: %1; color: %2; }
        QLabel, QCheckBox { color: %2; }
        QLineEdit, QComboBox, QSpinBox { background: %3; color: %2; border: 1px solid %4; border-radius: %5px; padding: 5px 7px; }
        QPushButton { background: %6; color: %2; border: 1px solid %4; border-radius: %5px; padding: 6px 10px; }
        QPushButton:hover { background: %7; }
        QPushButton:pressed { background: %8; }
    )")
            .arg(panel.surface.name(QColor::HexArgb), panel.text.name(QColor::HexArgb), panel.page.name(QColor::HexArgb), panel.edge.name(QColor::HexArgb), QString::number(dialog_radius), panel.control.name(QColor::HexArgb), panel.pressed.name(QColor::HexArgb), panel.information.name(QColor::HexArgb)));
    dialog.resize(640, 620);
    dialog.setMinimumSize(520, 360);
    auto* dialog_layout = new QVBoxLayout(&dialog);
    auto* scroll_area = new QScrollArea(&dialog);
    scroll_area->setWidgetResizable(true);
    scroll_area->setFrameShape(QFrame::NoFrame);
    auto* form_content = new QWidget(scroll_area);
    auto* form = new QFormLayout(form_content);
    auto* global_limit = new QSpinBox(form_content);
    global_limit->setRange(1, 16);
    global_limit->setValue(m_preferences.get_integer<u32>("globalLimit"sv).value_or(4));
    global_limit->setToolTip(tr("Maximum number of active managed downloads, not TCP connections."));
    form->addRow(tr("Global active downloads"), global_limit);
    auto* per_host_limit = new QSpinBox(form_content);
    per_host_limit->setRange(1, 8);
    per_host_limit->setValue(m_preferences.get_integer<u32>("perHostLimit"sv).value_or(2));
    per_host_limit->setToolTip(tr("Active managed jobs are grouped by registrable domain, including subdomains."));
    form->addRow(tr("Per registrable domain"), per_host_limit);
    auto* host_limits_group = new QWidget(form_content);
    auto* host_limits_layout = new QVBoxLayout(host_limits_group);
    host_limits_layout->setContentsMargins(0, 0, 0, 0);
    auto* host_limits = new QTableWidget(host_limits_group);
    host_limits->setColumnCount(2);
    host_limits->setHorizontalHeaderLabels({ tr("Registrable domain / host"), tr("Active jobs") });
    host_limits->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
    host_limits->horizontalHeader()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    host_limits->verticalHeader()->hide();
    host_limits->setSelectionBehavior(QAbstractItemView::SelectRows);
    host_limits->setSelectionMode(QAbstractItemView::ExtendedSelection);
    host_limits->setMaximumHeight(170);
    if (auto saved_host_limits = m_preferences.get_object("hostLimits"sv); saved_host_limits.has_value()) {
        saved_host_limits->for_each_member([&](String const& host, JsonValue const& value) {
            if (!value.is_integer<u32>() || value.as_integer<u32>() < 1 || value.as_integer<u32>() > 8)
                return;
            auto row = host_limits->rowCount();
            host_limits->insertRow(row);
            host_limits->setItem(row, 0, new QTableWidgetItem(qstring_from_ak_string(host)));
            auto* limit = new QSpinBox(host_limits);
            limit->setRange(1, 8);
            limit->setValue(static_cast<int>(value.as_integer<u32>()));
            host_limits->setCellWidget(row, 1, limit);
        });
    }
    auto* host_limit_actions = new QWidget(host_limits_group);
    auto* host_limit_actions_layout = new QHBoxLayout(host_limit_actions);
    host_limit_actions_layout->setContentsMargins(0, 0, 0, 0);
    auto* add_host_limit = new QPushButton(tr("Add domain"), host_limit_actions);
    auto* remove_host_limit = new QPushButton(tr("Remove selected"), host_limit_actions);
    host_limit_actions_layout->addWidget(add_host_limit);
    host_limit_actions_layout->addWidget(remove_host_limit);
    host_limit_actions_layout->addStretch(1);
    auto update_add_host_limit_enabled = [host_limits, add_host_limit] { add_host_limit->setEnabled(host_limits->rowCount() < 128); };
    update_add_host_limit_enabled();
    QObject::connect(add_host_limit, &QPushButton::clicked, host_limits, [host_limits, update_add_host_limit_enabled] {
        if (host_limits->rowCount() >= 128)
            return;
        auto row = host_limits->rowCount();
        host_limits->insertRow(row);
        host_limits->setItem(row, 0, new QTableWidgetItem);
        auto* limit = new QSpinBox(host_limits);
        limit->setRange(1, 8);
        limit->setValue(2);
        host_limits->setCellWidget(row, 1, limit);
        host_limits->setCurrentCell(row, 0);
        host_limits->editItem(host_limits->item(row, 0));
        update_add_host_limit_enabled();
    });
    QObject::connect(remove_host_limit, &QPushButton::clicked, host_limits, [host_limits, update_add_host_limit_enabled] {
        auto rows = host_limits->selectionModel()->selectedRows();
        QSet<int> row_numbers;
        for (auto const& index : rows)
            row_numbers.insert(index.row());
        while (!row_numbers.isEmpty()) {
            auto largest_row = *row_numbers.begin();
            for (auto row : row_numbers)
                largest_row = qMax(largest_row, row);
            host_limits->removeRow(largest_row);
            row_numbers.remove(largest_row);
        }
        update_add_host_limit_enabled();
    });
    host_limits_layout->addWidget(host_limits);
    host_limits_layout->addWidget(host_limit_actions);
    form->addRow(tr("Per-domain overrides"), host_limits_group);
    auto* retry_count = new QSpinBox(form_content);
    retry_count->setRange(0, 10);
    retry_count->setValue(m_preferences.get_integer<u8>("retryCount"sv).value_or(5));
    retry_count->setToolTip(tr("Maximum native retry attempts for each transfer segment. Permanent client and disk errors are not retried."));
    form->addRow(tr("Retries per segment"), retry_count);
    auto* retry_delay = new QSpinBox(form_content);
    retry_delay->setRange(100, 60000);
    retry_delay->setSingleStep(100);
    retry_delay->setSuffix(tr(" ms"));
    retry_delay->setValue(m_preferences.get_integer<u32>("retryDelayMs"sv).value_or(1000));
    retry_delay->setToolTip(tr("Base delay between retry attempts; native Retry-After responses still apply."));
    form->addRow(tr("Retry delay"), retry_delay);
    auto* start_paused = new QCheckBox(tr("Start new downloads paused"), form_content);
    start_paused->setChecked(m_preferences.get_bool("startPaused"sv).value_or(false));
    form->addRow(start_paused);
    auto* completion_notifications = new QCheckBox(tr("Notify when downloads finish"), form_content);
    completion_notifications->setChecked(m_preferences.get_bool("completionNotifications"sv).value_or(true));
    form->addRow(completion_notifications);
    auto* sound_notifications = new QCheckBox(tr("Play a sound for completion notices"), form_content);
    sound_notifications->setChecked(m_preferences.get_bool("soundNotifications"sv).value_or(false));
    form->addRow(sound_notifications);
    auto* show_url = new QCheckBox(tr("Show source URLs"), form_content);
    show_url->setChecked(m_preferences.get_bool("showURL"sv).value_or(true));
    form->addRow(show_url);
    auto* show_tooltips = new QCheckBox(tr("Show download detail tooltips"), form_content);
    show_tooltips->setChecked(m_preferences.get_bool("showTooltips"sv).value_or(true));
    form->addRow(show_tooltips);
    auto* remove_missing = new QCheckBox(tr("Remove missing downloads when the queue starts"), form_content);
    remove_missing->setChecked(m_preferences.get_bool("removeMissingOnStart"sv).value_or(false));
    form->addRow(remove_missing);
    auto* open_manager_on_queue = new QCheckBox(tr("Open Download Center after adding downloads"), form_content);
    open_manager_on_queue->setChecked(m_preferences.get_bool("openManagerOnQueue"sv).value_or(true));
    form->addRow(open_manager_on_queue);
    auto* conflict = new QComboBox(form_content);
    conflict->addItem(tr("Make unique names"), QStringLiteral("uniquify"));
    conflict->addItem(tr("Skip existing files"), QStringLiteral("skip"));
    conflict->addItem(tr("Replace existing files"), QStringLiteral("overwrite"));
    auto conflict_index = conflict->findData(json_string(m_preferences, "conflict"sv));
    if (conflict_index >= 0)
        conflict->setCurrentIndex(conflict_index);
    form->addRow(tr("When a file exists"), conflict);
    auto* directory = new QLineEdit(json_string(m_preferences, "directory"sv), form_content);
    auto* directory_row = new QWidget(form_content);
    auto* directory_layout = new QHBoxLayout(directory_row);
    directory_layout->setContentsMargins(0, 0, 0, 0);
    directory_layout->addWidget(directory, 1);
    auto* browse = new QPushButton(tr("Choose…"), directory_row);
    directory_layout->addWidget(browse);
    QObject::connect(browse, &QPushButton::clicked, &dialog, [&dialog, directory] {
        auto path = QFileDialog::getExistingDirectory(&dialog, QObject::tr("Choose download folder"), directory->text());
        if (!path.isEmpty())
            directory->setText(path);
    });
    form->addRow(tr("Default destination"), directory_row);
    scroll_area->setWidget(form_content);
    dialog_layout->addWidget(scroll_area, 1);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel, &dialog);
    dialog_layout->addWidget(buttons);
    QObject::connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    if (dialog.exec() != QDialog::Accepted)
        return;
    if (!rebind_request_view())
        return;

    JsonObject preferences;
    JsonObject saved_host_limits;
    QSet<QString> current_hosts;
    for (int row = 0; row < host_limits->rowCount(); ++row) {
        auto* host_item = host_limits->item(row, 0);
        auto host = host_item ? host_item->text().trimmed().toLower() : QString {};
        if (host.isEmpty())
            continue;
        if (current_hosts.contains(host)) {
            QMessageBox::warning(this, tr("Duplicate domain"), tr("Each domain override must be listed once."));
            return;
        }
        current_hosts.insert(host);
        auto* limit = qobject_cast<QSpinBox*>(host_limits->cellWidget(row, 1));
        if (!limit)
            continue;
        saved_host_limits.set(ak_string_from_qstring(host), static_cast<u32>(limit->value()));
    }
    if (auto existing_host_limits = m_preferences.get_object("hostLimits"sv); existing_host_limits.has_value()) {
        existing_host_limits->for_each_member([&](String const& host, JsonValue const&) {
            auto key = qstring_from_ak_string(host).toLower();
            if (!current_hosts.contains(key))
                saved_host_limits.set(host, 0u);
        });
    }
    preferences.set("hostLimits"sv, AK::move(saved_host_limits));
    preferences.set("globalLimit"sv, static_cast<u32>(global_limit->value()));
    preferences.set("perHostLimit"sv, static_cast<u32>(per_host_limit->value()));
    preferences.set("retryCount"sv, static_cast<u8>(retry_count->value()));
    preferences.set("retryDelayMs"sv, static_cast<u32>(retry_delay->value()));
    preferences.set("startPaused"sv, start_paused->isChecked());
    preferences.set("completionNotifications"sv, completion_notifications->isChecked());
    preferences.set("soundNotifications"sv, sound_notifications->isChecked());
    preferences.set("showURL"sv, show_url->isChecked());
    preferences.set("showTooltips"sv, show_tooltips->isChecked());
    preferences.set("removeMissingOnStart"sv, remove_missing->isChecked());
    preferences.set("openManagerOnQueue"sv, open_manager_on_queue->isChecked());
    preferences.set("conflict"sv, ak_string_from_qstring(conflict->currentData().toString()));
    preferences.set("directory"sv, ak_string_from_qstring(directory->text()));
    JsonObject request;
    request.set("operation"sv, "preferences"_string);
    request.set("viewId"sv, m_view_id);
    request.set("preferences"sv, AK::move(preferences));
    auto result = RemoteDownloadCenter::the().request(request);
    if (!result.is_object() || !result.as_object().get_bool("ok"sv).value_or(false)) {
        report_request_error("preferences"sv, result);
        return;
    }
    if (auto snapshot = result.as_object().get_object("snapshot"sv); snapshot.has_value()) {
        if (auto saved = snapshot->get_object("preferences"sv); saved.has_value()) {
            m_preferences = *saved;
            m_global_limit = saved->get_integer<u32>("globalLimit"sv).value_or(4);
            apply_display_preferences();
        }
    }
    m_feedback->setText(tr("Queue settings saved."));
    update_summary();
}

void DownloadCenterWindow::report_request_error(StringView operation, JsonValue const& result)
{
    auto message = result.is_object() ? json_string(result.as_object(), "error"sv) : QString {};
    if (message.isEmpty())
        message = tr("The Download Center could not complete this request.");
    m_feedback->setText(message);
    (void)operation;
}

void DownloadCenterWindow::update_summary()
{
    auto total = m_model->rowCount();
    auto speed = m_model->active_speed();
    auto speed_text = speed ? format_size(speed) + QStringLiteral("/s") : QStringLiteral("—");
    auto eta = QStringLiteral("—");
    if (m_model->managed_active_count() + m_model->ordinary_active_count() > 0 && m_model->all_active_sizes_known() && speed)
        eta = format_duration(static_cast<u64>(std::ceil(static_cast<double>(m_model->active_remaining()) / speed)));
    m_summary->setText(tr("%1 downloads · %2 queued · %3 managed active / %4 slots · %5 other active · %6 transferred · %7 · ETA %8")
            .arg(total)
            .arg(m_model->queued_count())
            .arg(m_model->managed_active_count())
            .arg(m_global_limit)
            .arg(m_model->ordinary_active_count())
            .arg(format_size(m_model->total_downloaded()), speed_text, eta));
}

bool DownloadCenterWindow::selection_supports(StringView action) const
{
    auto rows = m_table->selectionModel()->selectedRows();
    if (rows.isEmpty())
        return false;
    for (auto const& index : rows) {
        auto const* row = m_model->row(m_filter_model->mapToSource(index).row());
        if (!row || !can_act(*row, action))
            return false;
    }
    return true;
}

void DownloadCenterWindow::update_selection()
{
    auto rows = m_table->selectionModel()->selectedRows();
    bool seeding = !rows.isEmpty() && std::all_of(rows.begin(), rows.end(), [](auto const& index) {
        return index.data(DownloadCenterTableModel::StateRole).toString() == QStringLiteral("seeding");
    });
    for (auto* button : findChildren<QPushButton*>()) {
        auto action = button->property("downloadAction").toString();
        if (action == QStringLiteral("cancel"))
            button->setText(seeding ? tr("Stop seeding") : tr("Cancel"));
        if (!action.isEmpty() && action != QStringLiteral("clearCompleted"))
            button->setEnabled(selection_supports(ak_string_from_qstring(action)));
    }
    auto const* row = rows.size() == 1 ? m_model->row(m_filter_model->mapToSource(rows.first()).row()) : nullptr;
    auto details = row ? torrent_details(*row) : QString {};
    if (details != m_details->toPlainText()) {
        auto scroll = m_details->verticalScrollBar()->value();
        m_details->setPlainText(details);
        m_details->verticalScrollBar()->setValue(scroll);
    }
    m_details->setVisible(!details.isEmpty());
}

void DownloadCenterWindow::show_context_menu(QPoint const& position)
{
    auto index = m_table->indexAt(position);
    if (!index.isValid())
        return;
    if (!m_table->selectionModel()->isRowSelected(index.row(), {}))
        m_table->selectRow(index.row());

    QMenu menu(this);
    auto add_action = [&](QString const& title, StringView command) {
        auto* action = menu.addAction(title);
        action->setEnabled(selection_supports(command));
        QObject::connect(action, &QAction::triggered, this, [this, command = MUST(String::from_utf8(command))] { perform_action(command); });
    };
    add_action(tr("Start now"), "forceStart"sv);
    add_action(tr("Pause"), "pause"sv);
    add_action(tr("Resume"), "resume"sv);
    add_action(tr("Retry"), "retry"sv);
    add_action(index.data(DownloadCenterTableModel::StateRole).toString() == QStringLiteral("seeding") ? tr("Stop seeding") : tr("Cancel"), "cancel"sv);
    menu.addSeparator();
    add_action(tr("Move to top"), "moveTop"sv);
    add_action(tr("Move up"), "moveUp"sv);
    add_action(tr("Move down"), "moveDown"sv);
    add_action(tr("Move to bottom"), "moveBottom"sv);
    menu.addSeparator();
    add_action(tr("Remove from list"), "remove"sv);
    auto* delete_files = menu.addAction(tr("Delete files…"));
    delete_files->setEnabled(selection_supports("deleteFiles"sv));
    QObject::connect(delete_files, &QAction::triggered, this, [this] { perform_action("deleteFiles"sv, true, true); });
    menu.addSeparator();
    bool single = m_table->selectionModel()->selectedRows().size() == 1;
    auto* open = menu.addAction(tr("Open"));
    open->setEnabled(single && selection_supports("openDownload"sv));
    QObject::connect(open, &QAction::triggered, this, [this] { open_selected_file(false); });
    auto* copy_url = menu.addAction(tr("Copy source URL"));
    copy_url->setEnabled(single && m_preferences.get_bool("showURL"sv).value_or(true) && selection_supports("copyURL"sv));
    QObject::connect(copy_url, &QAction::triggered, this, &DownloadCenterWindow::copy_selected_url);
    auto* reveal = menu.addAction(tr("Show in folder"));
    reveal->setEnabled(single && selection_supports("showDownloadInFolder"sv));
    QObject::connect(reveal, &QAction::triggered, this, [this] { open_selected_file(true); });
    menu.exec(m_table->viewport()->mapToGlobal(position));
}

void DownloadCenterWindow::open_selected_file(bool show_folder)
{
    auto ids = selected_ids();
    if (ids.is_empty())
        return;
    auto selected_rows = m_table->selectionModel()->selectedRows();
    auto source_index = m_filter_model->mapToSource(selected_rows.first());
    auto const* row = m_model->row(source_index.row());
    if (!row)
        return;
    if (!can_act(*row, "openDownload"sv))
        return;
    auto path = json_string(*row, "destination"sv);
    if (path.isEmpty() || !QFileInfo::exists(path)) {
        m_feedback->setText(tr("The downloaded file is no longer available."));
        return;
    }
    QFileInfo file(path);
    if (!show_folder && file.isFile() && file.suffix().compare(QStringLiteral("torrent"), Qt::CaseInsensitive) == 0 && m_preferences.get_bool("torrentEnabled"sv).value_or(true)) {
        if (rebind_request_view())
            open_torrent_picker(*qobject_cast<BrowserWindow*>(parentWidget()), m_view_id, m_is_private, file.absoluteFilePath());
        return;
    }
    auto target = show_folder && !file.isDir() ? file.absolutePath() : path;
    QDesktopServices::openUrl(QUrl::fromLocalFile(target));
}

void DownloadCenterWindow::copy_selected_url()
{
    auto selected_rows = m_table->selectionModel()->selectedRows();
    if (selected_rows.isEmpty())
        return;
    auto source_index = m_filter_model->mapToSource(selected_rows.first());
    auto url = source_index.sibling(source_index.row(), DownloadCenterTableModel::Address).data().toString();
    if (!url.isEmpty())
        QApplication::clipboard()->setText(url);
}

void DownloadCenterWindow::changeEvent(QEvent* event)
{
    QDialog::changeEvent(event);
    if (event->type() == QEvent::FontChange)
        refresh_typography();
}

void DownloadCenterWindow::refresh_typography()
{
    if (auto* heading = findChild<QLabel*>(QStringLiteral("DownloadCenterTitle"))) {
        auto heading_font = font();
        if (heading_font.pixelSize() > 0)
            heading_font.setPixelSize(heading_font.pixelSize() + 5);
        else if (heading_font.pointSizeF() > 0)
            heading_font.setPointSizeF(heading_font.pointSizeF() + 5);
        heading_font.setWeight(QFont::DemiBold);
        heading->setFont(heading_font);
    }
    if (m_table)
        m_table->verticalHeader()->setDefaultSectionSize(max(m_table->fontMetrics().height() + 8, m_table->verticalHeader()->minimumSectionSize()));
}

void DownloadCenterWindow::refresh_appearance()
{
    setFont(Application::the().browser_ui_font());
    refresh_typography();
    auto const& panel = Theme::panel();
    apply_download_panel_palette(*this, panel);
    for (auto* child : findChildren<QWidget*>())
        apply_download_panel_palette(*child, panel);
    auto radius = Theme::chrome_corner_radius(10);
    auto css = QStringLiteral(R"(
        QDialog#LadybirdDownloadCenterWindow { background: %1; color: %2; }
        QMessageBox { background: %1; color: %2; }
        QMessageBox QLabel { color: %2; }
        QLabel#DownloadCenterTitle { color: %2; }
        QLabel#DownloadCenterSummary, QLabel#DownloadCenterFeedback { color: %3; }
        QPlainTextEdit, QLineEdit#DownloadCenterSearch, QComboBox#DownloadCenterStateFilter {
            background: %4; color: %2; border: 1px solid %5; border-radius: %6px; padding: 7px 10px;
        }
        QTableView#DownloadCenterTable { background: %4; alternate-background-color: %1; color: %2; border: 1px solid %5; border-radius: %6px; gridline-color: %7; }
        QTableView#DownloadCenterTable::item:selected { background: %8; color: %2; }
        QHeaderView#DownloadTableHeader::section { background: %1; border: 0; border-bottom: 1px solid %7; padding: 8px; }
        QHeaderView#DownloadTableHeader::section:hover { background: %9; }
        QPushButton, QToolButton { background: %4; color: %2; border: 1px solid %5; border-radius: %6px; padding: 7px 12px; }
        QPushButton:disabled, QToolButton:disabled { color: %3; }
QPushButton:hover, QToolButton:hover { background: %9; }
        QPushButton:pressed, QToolButton:pressed, QToolButton:checked { background: %8; }
        QPushButton:focus, QToolButton:focus, QLineEdit:focus, QComboBox:focus, QTableView:focus { border: 2px solid %10; }
        QCheckBox { color: %2; spacing: 7px; }
        QCheckBox::indicator { width: 15px; height: 15px; border: 1px solid %5; border-radius: 3px; background: %4; }
        QCheckBox::indicator:hover { border-color: %10; }
        QCheckBox::indicator:checked { background: %10; border-color: %10; }
        QListWidget, QTableWidget { background: %4; alternate-background-color: %1; color: %2; border: 1px solid %5; border-radius: %6px; gridline-color: %7; }
        QListWidget::item:selected, QTableWidget::item:selected { background: %8; color: %2; }
        QScrollBar:vertical { background: %11; width: 12px; margin: 0; }
        QScrollBar:horizontal { background: %11; height: 12px; margin: 0; }
        QScrollBar::handle:vertical { min-height: 24px; background: %10; border-radius: 5px; }
        QScrollBar::handle:horizontal { min-width: 24px; background: %10; border-radius: 5px; }
        QScrollBar::handle:hover { background: %2; }
        QScrollBar::add-line, QScrollBar::sub-line { width: 0; height: 0; border: 0; }
        QScrollBar::add-page, QScrollBar::sub-page { background: transparent; }
    )")
                   .arg(panel.surface.name(QColor::HexArgb), panel.text.name(QColor::HexArgb), panel.muted.name(QColor::HexArgb), panel.page.name(QColor::HexArgb), panel.edge.name(QColor::HexArgb), QString::number(radius), panel.separator_soft.name(QColor::HexArgb), panel.pressed.name(QColor::HexArgb), panel.control.name(QColor::HexArgb))
                   .arg(panel.link.name(QColor::HexArgb), panel.page.name(QColor::HexArgb));
    setStyleSheet(css);
}

void DownloadCenterWindow::appearance_changed()
{
    refresh_appearance();
}

void DownloadCenterWindow::download_added(RemoteDownloads::Download const& download)
{
    if (download.is_private == m_is_private)
        schedule_refresh();
}

void DownloadCenterWindow::download_updated(RemoteDownloads::Download const& download)
{
    if (download.is_private != m_is_private || !m_model->update_native_download(download))
        return;
    if (isVisible() && !m_summary_timer->isActive())
        m_summary_timer->start();
}

void DownloadCenterWindow::download_removed(u64, WebView::IsPrivate is_private)
{
    if (is_private == m_is_private)
        schedule_refresh();
}

}
