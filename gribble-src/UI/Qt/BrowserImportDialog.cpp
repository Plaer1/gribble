/*
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <UI/Qt/BrowserImport.h>
#include <UI/Qt/BrowserImportDialog.h>
#include <UI/Qt/BrowserWindow.h>
#include <UI/Qt/Theme.h>

#include <QCheckBox>
#include <QComboBox>
#include <QCoreApplication>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFileDialog>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QPointer>
#include <QProcess>
#include <QPushButton>
#include <QTimer>
#include <QVBoxLayout>

namespace Ladybird {

class BrowserImportDialog final : public QDialog {
public:
    explicit BrowserImportDialog(BrowserWindow& window)
        : QDialog(&window)
        , m_window(window)
    {
        setWindowTitle(tr("Import browser data"));
        setAttribute(Qt::WA_DeleteOnClose);
        setMinimumWidth(440);
        auto* layout = new QVBoxLayout(this);
        layout->addWidget(new QLabel(tr("Import from")));
        layout->addWidget(&m_source);
        m_source.addItem(tr("Bookmark file or Dia Markdown…"));
        m_bookmarks.setChecked(true);
        m_tabs.setChecked(true);
        for (auto* option : { &m_bookmarks, &m_tabs, &m_history })
            layout->addWidget(option);
        auto* details = new QLabel(tr("Uses the last saved browser session. Tabs load when selected. Passwords, cookies and sign-ins stay in the original browser."));
        details->setWordWrap(true);
        layout->addWidget(details);
        m_status.setWordWrap(true);
        m_status.setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Minimum);
        m_status.setTextFormat(Qt::PlainText);
        layout->addWidget(&m_status);
        auto* buttons = new QDialogButtonBox(QDialogButtonBox::Close);
        m_import = buttons->addButton(tr("Import"), QDialogButtonBox::AcceptRole);
        layout->addWidget(buttons);
        connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
        connect(this, &QDialog::rejected, this, [this] {
            m_reader.disconnect(this);
            m_reader.kill();
        });
        connect(&m_source, &QComboBox::currentIndexChanged, this, [this] {
            m_status.clear();
            update_controls();
        });
        for (auto* option : { &m_bookmarks, &m_tabs, &m_history })
            connect(option, &QCheckBox::toggled, this, [this] { update_controls(); });
        connect(m_import, &QPushButton::clicked, this, [this] {
            if (m_source.currentIndex() == 0) {
                QPointer guard(this);
                auto path = QFileDialog::getOpenFileName(this, tr("Choose a browser export"), {}, tr("Browser exports (*.html *.htm *.json *.plist *.md);;All files (*)"));
                if (!guard || path.isEmpty())
                    return;
                m_label = QFileInfo(path).fileName();
                run({ "--file", path });
                return;
            }
            m_label = m_source.currentText();
            QStringList args { "--read", m_label };
            if (m_bookmarks.isChecked())
                args << "bookmarks";
            if (m_tabs.isChecked())
                args << "tabs";
            if (m_history.isChecked())
                args << "history";
            run(args);
        });
        m_timeout.setSingleShot(true);
        connect(&m_timeout, &QTimer::timeout, &m_reader, &QProcess::kill);
        connect(&m_reader, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
            if (error == QProcess::FailedToStart) {
                m_timeout.stop();
                m_status.setText(tr("The browser import helper is missing or could not start."));
            }
        });
        connect(&m_reader, &QProcess::finished, this, [this](int code, QProcess::ExitStatus status) {
            m_timeout.stop();
            auto result = QJsonDocument::fromJson(m_reader.readAllStandardOutput());
            if (status != QProcess::NormalExit || code || !result.isObject()) {
                m_status.setText(tr("Could not read this source. Try a smaller export or a different file."));
            } else if (m_reader.arguments().first() == "--list") {
                auto sources = result.object().value("sources").toArray();
                for (auto const& item : sources)
                    m_source.addItem(item.toString());
                if (!sources.isEmpty())
                    m_source.setCurrentIndex(1);
                m_status.clear();
            } else {
                auto data = result.object();
                auto summary = apply_browser_import(m_window, data, m_label);
                QStringList unavailable;
                for (auto const& value : data.value("unavailable").toArray())
                    unavailable << value.toString();
                if (!unavailable.isEmpty())
                    summary += tr("\nCould not read %1.").arg(unavailable.join(", "));
                m_status.setText(summary);
                m_history.setChecked(false);
            }
            update_controls();
        });
        auto colors = Theme::interface_palette(palette());
        colors.setResolveMask(~QPalette::ResolveMask { 0 });
        setPalette(colors);
        for (auto* child : findChildren<QWidget*>())
            child->setPalette(colors);
        run({ "--list" });
    }

    ~BrowserImportDialog() override
    {
        m_reader.disconnect(this);
        m_reader.kill();
    }

private:
    void update_controls()
    {
        m_status.setMinimumHeight(m_status.heightForWidth(minimumWidth() - 48));
        bool browser = m_source.currentIndex() > 0;
        for (auto* option : { &m_bookmarks, &m_tabs, &m_history }) {
            option->setVisible(browser);
            option->setEnabled(!m_timeout.isActive());
        }
        m_source.setEnabled(!m_timeout.isActive());
        m_import->setText(browser ? tr("Import") : tr("Choose file…"));
        m_import->setEnabled(!m_timeout.isActive() && (!browser || m_bookmarks.isChecked() || m_tabs.isChecked() || m_history.isChecked()));
        adjustSize();
    }

    void run(QStringList const& args)
    {
        m_status.setText(args.first() == "--list" ? tr("Finding browsers…") : tr("Reading saved data…"));
        m_timeout.start(30000);
        update_controls();
        auto path = QCoreApplication::applicationDirPath() + "/gribble-import";
#ifdef Q_OS_WIN
        path += ".exe";
#endif
        m_reader.start(path, args);
    }

    BrowserWindow& m_window;
    QComboBox m_source;
    QCheckBox m_bookmarks { tr("Bookmarks and folders") };
    QCheckBox m_tabs { tr("Open tabs, groups and pins") };
    QCheckBox m_history { tr("Browsing history (up to 10,000 recent addresses)") };
    QLabel m_status;
    QPushButton* m_import { nullptr };
    QString m_label;
    QTimer m_timeout;
    QProcess m_reader;
};

void show_browser_import(BrowserWindow& window)
{
    if (window.is_private() == WebView::IsPrivate::No)
        (new BrowserImportDialog(window))->open();
}

}
