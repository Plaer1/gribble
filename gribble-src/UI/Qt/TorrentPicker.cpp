/*
 * Copyright (c) 2026-present, the Gribble developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/JsonArray.h>
#include <AK/NumericLimits.h>
#include <LibWebView/ExternalURLHandler.h>
#include <UI/Qt/Application.h>
#include <UI/Qt/BrowserWindow.h>
#include <UI/Qt/DownloadCenterWindow.h>
#include <UI/Qt/DownloadPickerDialog.h>
#include <UI/Qt/RemoteDownloadCenter.h>
#include <UI/Qt/StringUtils.h>
#include <UI/Qt/TorrentPicker.h>
#include <UI/Qt/WebContentView.h>

#if defined(AK_OS_WINDOWS)
#    include <QDesktopServices>
#    include <UI/Qt/DefaultBrowserWindows.h>
#endif

#include <QCheckBox>
#include <QDialogButtonBox>
#include <QDir>
#include <QDropEvent>
#include <QFileDialog>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QMimeData>
#include <QPushButton>
#include <QRegularExpression>
#include <QSignalBlocker>
#include <QStandardPaths>
#include <QStorageInfo>
#include <QTimer>
#include <QTreeWidget>
#include <QUrlQuery>
#include <QVBoxLayout>

namespace Ladybird {

static QString field(JsonObject const& object, StringView key)
{
    return qstring_from_ak_string(object.get_string(key).value_or(String {}));
}

// A magnet can contain private tracker credentials. Only display host names and
// allowlisted hash formats. No metadata requests are made while typing.
static QString magnet_summary(QString const& source)
{
    if (!source.startsWith(QStringLiteral("magnet:?"), Qt::CaseInsensitive) || source.toUtf8().size() > 16 * 1024)
        return {};
    QUrl url(source, QUrl::StrictMode);
    if (!url.isValid() || url.hasFragment())
        return {};
    static QRegularExpression const hash(QStringLiteral("^urn:(?:btih:(?:[a-f0-9]{40}|[a-z2-7]{32})|btmh:1220[a-f0-9]{64})$"), QRegularExpression::CaseInsensitiveOption);
    QStringList hashes;
    QStringList hosts;
    QUrlQuery query(url);
    for (auto const& [key, value] : query.queryItems(QUrl::FullyDecoded)) {
        if (key == QStringLiteral("xt")) {
            if (hashes.size() >= 2 || !hash.match(value).hasMatch())
                return {};
            if (!hashes.isEmpty() && hashes.first().left(8).compare(value.left(8), Qt::CaseInsensitive) == 0)
                return {};
            hashes.append(value);
        } else if (key == QStringLiteral("tr")) {
            auto host = QUrl(value).host();
            if (!host.isEmpty() && !hosts.contains(host))
                hosts.append(host);
        }
    }
    if (hashes.isEmpty())
        return {};
    auto name = query.queryItemValue(QStringLiteral("dn"), QUrl::FullyDecoded).left(160).simplified();
    return QObject::tr("Claimed name: %1\n%2\nTracker hosts: %3")
        .arg(name.isEmpty() ? QObject::tr("Unknown") : name, hashes.join('\n'), hosts.isEmpty() ? QObject::tr("None listed") : hosts.mid(0, 6).join(QStringLiteral(", ")) + (hosts.size() > 6 ? QObject::tr(" and %1 more").arg(hosts.size() - 6) : QString {}));
}

class TorrentForm final : public QWidget {
public:
    TorrentForm(QDialog& dialog, u64 view_id, JsonObject const& prefs, QString source)
        : QWidget(&dialog)
        , m_view_id(view_id)
    {
        auto* layout = new QVBoxLayout(this);
        layout->setSpacing(10);
        auto label = [&] {
            auto* result = new QLabel(this);
            result->setWordWrap(true);
            result->setTextFormat(Qt::PlainText);
            layout->addWidget(result);
            return result;
        };
        auto* title = label();
        title->setObjectName(QStringLiteral("DownloadPickerTitle"));
        title->setText(tr("Choose torrent downloads"));
        auto* input = new QHBoxLayout;
        layout->addLayout(input);
        m_magnet = new QLineEdit(this);
        m_magnet->setMaxLength(16 * 1024 + 1);
        m_magnet->setPlaceholderText(tr("Paste a magnet link"));
        m_magnet->setAccessibleName(tr("Magnet link"));
        m_magnet->setEchoMode(QLineEdit::Password);
        m_magnet->setClearButtonEnabled(true);
        input->addWidget(m_magnet, 1);
        m_browse = new QPushButton(tr("Choose .torrent…"), this);
        input->addWidget(m_browse);
        m_summary = label();
        m_summary->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        m_summary->setTextInteractionFlags(Qt::TextSelectableByMouse);
        auto* notice = label();
        auto sharing = !prefs.get_bool("torrentUpload"sv).value_or(false) ? tr("File uploads are off.")
            : prefs.get_bool("torrentSeed"sv).value_or(false)             ? tr("File uploads and seeding after completion are enabled.")
                                                                          : tr("File uploads are enabled during downloads.");
        notice->setText(tr("Resolving a magnet link or downloading files can expose your IP address and torrent hash to peers and trackers. %1").arg(sharing));
        m_tree = new QTreeWidget(this);
        m_tree->setHeaderLabels({ tr("Files"), tr("Size") });
        m_tree->header()->setStretchLastSection(false);
        m_tree->header()->setSectionResizeMode(0, QHeaderView::Stretch);
        m_tree->header()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
        m_tree->setUniformRowHeights(true);
        layout->addWidget(m_tree, 1);
        m_selection = label();
        auto* target = new QHBoxLayout;
        layout->addLayout(target);
        auto directory = field(prefs, "torrentDirectory"sv);
        if (directory.isEmpty())
            directory = field(prefs, "saveDirectory"sv);
        if (directory.isEmpty())
            directory = QStandardPaths::writableLocation(QStandardPaths::DownloadLocation);
        m_directory = new QLineEdit(directory, this);
        m_directory->setAccessibleName(tr("Destination folder"));
        target->addWidget(m_directory, 1);
        auto* choose = new QPushButton(tr("Choose destination…"), this);
        target->addWidget(choose);
        m_paused = new QCheckBox(tr("Start paused"), this);
        m_paused->setChecked(prefs.get_bool("torrentStartPaused"sv).value_or(false));
        layout->addWidget(m_paused);
        m_status = label();
        auto* buttons = new QDialogButtonBox(QDialogButtonBox::Cancel, this);
        layout->addWidget(buttons);
        m_other_app = buttons->addButton(tr("Open in another app…"), QDialogButtonBox::ActionRole);
        m_resolve = buttons->addButton(tr("Resolve magnet"), QDialogButtonBox::ActionRole);
        m_enqueue = buttons->addButton(tr("Enqueue selected"), QDialogButtonBox::AcceptRole);
        m_enqueue->setObjectName(QStringLiteral("DownloadPickerEnqueue"));
        m_enqueue->setEnabled(false);
        for (auto* button : findChildren<QPushButton*>())
            button->setAutoDefault(false);
        connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
        connect(choose, &QPushButton::clicked, this, [this] {
            auto directory = QFileDialog::getExistingDirectory(this, tr("Choose torrent destination"), m_directory->text());
            if (!directory.isEmpty())
                m_directory->setText(directory);
        });
        connect(m_directory, &QLineEdit::textChanged, this, [this] { update_selection(); });
        // Checking a folder emits itemChanged for each descendant.
        auto* selection_timer = new QTimer(this);
        selection_timer->setSingleShot(true);
        connect(selection_timer, &QTimer::timeout, this, [this] { update_selection(); });
        connect(m_tree, &QTreeWidget::itemChanged, this, [selection_timer] { selection_timer->start(0); });
        connect(m_magnet, &QLineEdit::textChanged, this, [this] { review_magnet(); });
        connect(m_browse, &QPushButton::clicked, this, [this] {
            auto path = QFileDialog::getOpenFileName(this, tr("Open torrent"), {}, tr("BitTorrent files (*.torrent)"));
            if (!path.isEmpty())
                preview(path);
        });
        connect(m_resolve, &QPushButton::clicked, this, [this] {
            auto link = m_magnet->text().trimmed();
            if (!magnet_summary(link).isEmpty())
                preview(QStringLiteral("magnet:") + link.mid(7));
        });
        connect(m_other_app, &QPushButton::clicked, this, [this, &dialog] {
            auto link = ak_url_from_qurl(QUrl(m_magnet->text().trimmed()));
            if (!link.has_value() || link->scheme() != "magnet"sv)
                return;
            m_other_app->setEnabled(false);
#if defined(AK_OS_WINDOWS)
            if (DefaultBrowserWindows::can_handoff_magnet() && QDesktopServices::openUrl(QUrl(qstring_from_ak_string(link->serialize()))))
                dialog.reject();
            else
                m_status->setText(tr("No other default magnet app is available."));
#else
            Application::the().resolve_system_url_handler(*link, [guard = QPointer { this }, dialog = QPointer { &dialog }, url = *link](RefPtr<WebView::ExternalURLHandler> handler) {
                if (!guard || !dialog || !dialog->isVisible() || !guard->m_magnet->isEnabled()
                    || QUrl(guard->m_magnet->text().trimmed()) != QUrl(qstring_from_ak_string(url.serialize())))
                    return;
                if (!handler || handler->is_ladybird()) {
                    guard->m_status->setText(tr("No other default magnet app is available."));
                    return;
                }
                handler->launch(url, [guard, dialog](bool ok) {
                    if (guard && dialog) {
                        if (ok)
                            dialog->reject();
                        else
                            guard->m_status->setText(tr("The other app could not open this magnet link."));
                    }
                });
            });
#endif
        });
        connect(m_enqueue, &QPushButton::clicked, this, [this, &dialog] {
            update_selection();
            if (!m_enqueue->isEnabled())
                return;
            JsonArray files;
            for (auto* item : m_files) {
                if (item->checkState(0) == Qt::Checked)
                    files.must_append(item->data(0, Qt::UserRole).toUInt());
            }
            JsonObject request;
            request.set("files"sv, AK::move(files));
            request.set("directory"sv, ak_string_from_qstring(m_directory->text()));
            request.set("startPaused"sv, m_paused->isChecked());
            if (call("torrentEnqueue"sv, AK::move(request)).has_value()) {
                m_token = {};
                dialog.accept();
            }
        });
        connect(&m_poll, &QTimer::timeout, this, [this] { poll(); });
        connect(&dialog, &QDialog::finished, this, [this] { discard(); });
        if (source.startsWith(QStringLiteral("magnet:"), Qt::CaseInsensitive))
            m_magnet->setText(source);
        review_magnet();
        if (!prefs.get_bool("torrentEnabled"sv).value_or(false)) {
            m_enabled = false;
            m_browse->setEnabled(false);
            m_resolve->setEnabled(false);
            m_status->setText(tr("Torrent downloads are disabled or unavailable. Check Settings → Downloads."));
        } else if (!source.isEmpty() && !source.startsWith(QStringLiteral("magnet:"), Qt::CaseInsensitive)) {
            preview(source);
        }
    }

    ~TorrentForm() override { discard(); }

private:
    void review_magnet()
    {
        auto text = m_magnet->text().trimmed();
        auto summary = magnet_summary(text);
        m_summary->setText(text.isEmpty() ? tr("Local torrent files are inspected offline.") : summary.isEmpty() ? tr("Enter a valid v1, v2 or hybrid magnet link.")
                                                                                                                 : summary);
        m_resolve->setEnabled(m_enabled && !summary.isEmpty());
        m_other_app->setEnabled(!summary.isEmpty());
    }

    Optional<JsonObject> call(StringView operation, JsonObject request = {})
    {
        request.set("viewId"sv, m_view_id);
        request.set("operation"sv, operation);
        if (!m_token.is_empty())
            request.set("token"sv, m_token);
        auto result = RemoteDownloadCenter::the().request(request);
        if (result.is_object() && result.as_object().get_bool("ok"sv).value_or(false))
            return AK::move(result.as_object());
        auto error = result.is_object() ? field(result.as_object(), "error"sv) : QString {};
        m_status->setText(error.isEmpty() ? tr("The download service is unavailable.") : error);
        return {};
    }

    void discard()
    {
        m_poll.stop();
        if (m_token.is_empty())
            return;
        (void)call("torrentDiscard"sv);
        m_token = {};
    }

    void preview(QString const& source)
    {
        auto magnet = source.startsWith(QStringLiteral("magnet:"), Qt::CaseInsensitive);
        if (!magnet && (!QDir::isAbsolutePath(source) || !source.endsWith(QStringLiteral(".torrent"), Qt::CaseInsensitive) || !QFileInfo(source).isFile())) {
            m_status->setText(tr("Choose a local .torrent file."));
            return;
        }
        JsonObject request;
        request.set("source"sv, ak_string_from_qstring(source));
        auto result = call("torrentPreview"sv, AK::move(request));
        if (!result.has_value())
            return;
        m_token = result->get_string("token"sv).value_or(String {});
        if (m_token.is_empty()) {
            m_status->setText(tr("No torrent preview was returned."));
            return;
        }
        m_magnet->setEnabled(false);
        m_browse->setEnabled(false);
        m_resolve->hide();
        m_other_app->hide();
        m_status->setText(magnet ? tr("Resolving metadata… Cancel to stop.") : tr("Reading torrent metadata…"));
        m_poll.start(300);
    }

    void poll()
    {
        auto result = call("torrentStatus"sv);
        if (!result.has_value()) {
            discard();
            return;
        }
        auto state = field(*result, "state"sv);
        if (state == QStringLiteral("resolving"))
            return;
        m_poll.stop();
        auto files = result->get_array("files"sv);
        if (state != QStringLiteral("ready") || !files.has_value() || files->is_empty()) {
            auto error = field(*result, "error"sv);
            m_status->setText(error.isEmpty() ? tr("No files were found in this torrent.") : error);
            discard();
            return;
        }
        u64 bytes = 0;
        for (auto const& file : files->values()) {
            if (!file.is_object() || !file.as_object().get_integer<u32>("index"sv).has_value()
                || !file.as_object().get_string("path"sv).has_value()
                || file.as_object().get_integer<u64>("size"sv).value_or(NumericLimits<u64>::max()) > NumericLimits<i64>::max() - bytes) {
                m_status->setText(tr("The metadata contains an invalid file or size."));
                discard();
                return;
            }
            bytes += *file.as_object().get_integer<u64>("size"sv);
        }
        auto v1 = field(*result, "v1"sv);
        auto v2 = field(*result, "v2"sv);
        auto protocol = v2.isEmpty() ? QStringLiteral("v1") : v1.isEmpty() ? QStringLiteral("v2")
                                                                           : tr("hybrid");
        m_name = field(*result, "name"sv);
        m_summary->setText(tr("%1 · %2\n%3").arg(m_name, protocol, QStringList { v1, v2 }.join(' ').trimmed()));
        QSignalBlocker blocker(m_tree);
        auto* root = new QTreeWidgetItem(m_tree, { tr("All files") });
        root->setFlags(root->flags() | Qt::ItemIsAutoTristate | Qt::ItemIsUserCheckable);
        root->setExpanded(true);
        QHash<QString, QTreeWidgetItem*> folders;
        for (auto const& file : files->values()) {
            auto const& item = file.as_object();
            auto path = field(item, "path"sv).split('/');
            auto leaf = path.takeLast();
            auto* parent = root;
            QString key;
            for (auto const& part : path) {
                key += part + '/';
                if (!folders.contains(key)) {
                    auto* child = new QTreeWidgetItem(parent, { part });
                    child->setFlags(child->flags() | Qt::ItemIsAutoTristate | Qt::ItemIsUserCheckable);
                    folders.insert(key, child);
                }
                parent = folders.value(key);
            }
            auto size = item.get_integer<u64>("size"sv).value_or(0);
            auto* row = new QTreeWidgetItem(parent, { leaf, locale().formattedDataSize(size) });
            row->setData(0, Qt::UserRole, item.get_integer<u32>("index"sv).value_or(0));
            row->setData(1, Qt::UserRole, QVariant::fromValue<qulonglong>(size));
            row->setCheckState(0, item.get_bool("selected"sv).value_or(true) ? Qt::Checked : Qt::Unchecked);
            m_files.append(row);
        }
        m_status->setText(tr("Files are verified during download. Existing files will not be overwritten."));
        update_selection();
    }

    void update_selection()
    {
        if (m_files.isEmpty())
            return;
        qint64 total = 0;
        int count = 0;
        for (auto* item : m_files) {
            if (item->checkState(0) == Qt::Checked) {
                total += item->data(1, Qt::UserRole).toLongLong();
                ++count;
            }
        }
        auto path = m_directory->text();
        QStorageInfo storage(path);
        auto free = storage.bytesAvailable();
        auto valid = QDir::isAbsolutePath(path) && QFileInfo(path).isDir() && QFileInfo(path).isWritable() && !storage.isReadOnly();
        auto target = QFileInfo(QDir(path), m_name);
        auto conflict = valid && (target.exists() || target.isSymLink());
        m_enqueue->setEnabled(valid && !conflict && count && free >= total);
        m_selection->setText(tr("%1 selected · %2 · %3").arg(count).arg(locale().formattedDataSize(total), !valid ? tr("Choose a writable folder") : conflict ? tr("Target already exists. Choose another folder.")
                : free < 0                                                                                                                                    ? tr("Free space unavailable")
                                                                                                                                                              : tr("%1 available").arg(locale().formattedDataSize(free))));
    }

    u64 m_view_id;
    String m_token;
    QString m_name;
    bool m_enabled { true };
    QTimer m_poll;
    QLineEdit* m_magnet;
    QPushButton* m_browse;
    QPushButton* m_other_app;
    QPushButton* m_resolve;
    QPushButton* m_enqueue;
    QTreeWidget* m_tree;
    QList<QTreeWidgetItem*> m_files;
    QLineEdit* m_directory;
    QCheckBox* m_paused;
    QLabel* m_summary;
    QLabel* m_selection;
    QLabel* m_status;
};

void DownloadPickerDialog::setup_torrent_picker(QString source)
{
    JsonObject request;
    request.set("operation"sv, "getPreferences"sv);
    request.set("viewId"sv, m_view_id);
    auto result = RemoteDownloadCenter::the().request(request);
    if (result.is_object()) {
        if (auto prefs = result.as_object().get_object("preferences"sv); prefs.has_value())
            m_saved_preferences = *prefs;
    }
    setWindowTitle(tr("Choose downloads · BitTorrent"));
    resize(690, 545);
    auto* layout = new QVBoxLayout(this);
    layout->addWidget(new TorrentForm(*this, m_view_id, m_saved_preferences, AK::move(source)));
}

bool handle_torrent_drop(QWidget& target, QDropEvent& event)
{
    if (!(event.possibleActions() & Qt::CopyAction))
        return false;
    auto* window = qobject_cast<BrowserWindow*>(target.window());
    if (!window || !window->current_tab() || !window->current_tab()->is_loaded())
        return false;
    auto const* mime = event.mimeData();
    QString source;
    if (mime->hasUrls()) {
        auto urls = mime->urls();
        if (urls.size() != 1 || (urls.first().isLocalFile() && event.source()))
            return false;
        if (auto url = ak_url_from_qurl(urls.first()); url.has_value())
            source = torrent_source_from_user_url(*url);
    } else if (mime->hasText() && mime->text().trimmed().startsWith("magnet:", Qt::CaseInsensitive)) {
        source = mime->text().trimmed();
    }
    if (source.isEmpty())
        return false;
    event.setDropAction(Qt::CopyAction);
    event.accept();
    if (event.type() == QEvent::Drop) {
        auto id = window->view().view_id();
        QTimer::singleShot(0, window, [window, id, source] {
            open_torrent_picker(*window, id, window->is_private(), source);
        });
    }
    return true;
}

QString torrent_source_from_user_url(URL::URL const& url)
{
    if (url.scheme() == "magnet"sv)
        return qstring_from_ak_string(url.serialize());
    if (url.scheme() != "file"sv)
        return {};
    auto local = QUrl(qstring_from_ak_string(url.serialize()));
    auto path = local.toLocalFile();
    if (!local.host().isEmpty() || path.startsWith("//") || !QDir::isAbsolutePath(path) || !path.endsWith(".torrent", Qt::CaseInsensitive))
        return {};
    return path;
}

void open_torrent_picker(BrowserWindow& window, u64 view_id, WebView::IsPrivate is_private, QString source)
{
    if (window.is_private() != is_private || !window.loaded_download_view_ids().contains_slow(view_id))
        return;
    auto* dialog = new DownloadPickerDialog(window, view_id, is_private, false, AK::move(source));
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    if (dialog->m_saved_preferences.get_bool("openManagerOnQueue"sv).value_or(true)) {
        QObject::connect(dialog, &QDialog::accepted, &window, [&window, view_id, is_private] {
            DownloadCenterWindow::show_for(&window, view_id, is_private);
        });
    }
    dialog->open();
}

}
