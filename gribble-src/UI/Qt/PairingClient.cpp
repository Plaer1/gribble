/*
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include "PairingClient.h"
#include <LibWebCommon/Rust/pairing/gribble_pairing.h>
#include <QApplication>
#include <QDateTime>
#include <QDialog>
#include <QDir>
#include <QJsonDocument>
#include <QLabel>
#include <QLocalServer>
#include <QLocalSocket>
#include <QMessageAuthenticationCode>
#include <QPointer>
#include <QPushButton>
#include <QRandomGenerator>
#include <QRegularExpression>
#include <QSaveFile>
#include <QStandardPaths>
#include <QTimer>
#include <QVBoxLayout>
#include <openssl/crypto.h>
#ifdef Q_OS_UNIX
#    include <unistd.h>
#endif
#ifdef Q_OS_LINUX
#    include <sys/socket.h>
#endif

namespace Ladybird {

static QByteArray random_hex()
{
    quint32 random[8];
    QRandomGenerator::system()->fillRange(random);
    return QByteArray(reinterpret_cast<char const*>(random), sizeof(random)).toHex();
}

static bool save_private(QString const& path, QByteArray const& bytes)
{
    QSaveFile file(path);
    return file.open(QIODevice::WriteOnly) && file.setPermissions(QFile::ReadOwner | QFile::WriteOwner)
        && file.write(bytes) == bytes.size() && file.commit();
}

class PairingClient::State final : public QObject {
public:
    State(QObject* parent, QString directory, QStringList methods, Dispatch handler, std::function<void()> clear)
        : QObject(parent)
        , profile(QDir::cleanPath(directory))
        , capabilities(std::move(methods))
        , dispatch(std::move(handler))
        , clear_cursor(std::move(clear))
    {
        server.setSocketOptions(QLocalServer::UserAccessOption);
        connect(&server, &QLocalServer::newConnection, this, [this] { accept_client(); });
        connect(qApp, &QCoreApplication::aboutToQuit, this, [this] { disable(); });
    }

    void show(QWidget* owner)
    {
        if (!panel) {
            panel = new QDialog(owner, Qt::Tool | Qt::WindowStaysOnTopHint);
            panel->setWindowTitle(tr("Local browser control"));
            panel->setAttribute(Qt::WA_DeleteOnClose);
            auto* layout = new QVBoxLayout(panel);
            status = new QLabel(panel);
            status->setTextFormat(Qt::PlainText);
            layout->addWidget(status);
            auto* identity = new QLabel(profile, panel);
            identity->setTextFormat(Qt::PlainText);
            identity->setTextInteractionFlags(Qt::TextSelectableByMouse);
            layout->addWidget(identity);
            auto button = [&](QString text, auto callback) {
                auto* widget = new QPushButton(text, panel);
                widget->setAutoDefault(false);
                connect(widget, &QPushButton::clicked, this, callback);
                layout->addWidget(widget);
                return widget;
            };
            enable = button(tr("Allow local connection requests"), [this] { listen(); });
            approve = button(tr("Approve this session"), [this] {
                if (!peer || !awaiting_consent)
                    return;
                awaiting_consent = false;
                approved = true;
                refresh();
                send({ { "ok", true }, { "proof", QString::fromLatin1(browser_proof) } });
            });
            pause = button(tr("Pause"), [this] {
                paused = !paused;
                ++generation;
                clear_cursor();
                refresh();
            });
            button(tr("Abort and revoke access"), [this] { disable(); });
            connect(panel, &QDialog::finished, this, [this] { disable(); });
            connect(panel, &QObject::destroyed, this, [this] { panel = nullptr; disable(); });
            refresh();
        }
        panel->showNormal();
        panel->raise();
        panel->activateWindow();
    }

private:
    void refresh()
    {
        if (!panel)
            return;
        enable->setVisible(!server.isListening());
        approve->setVisible(awaiting_consent);
        pause->setVisible(approved);
        pause->setText(paused ? tr("Resume") : tr("Pause"));
        if (!server.isListening())
            status->setText(tr("Off. Closing this panel revokes access."));
        else if (awaiting_consent)
            status->setText(tr("A local program requests control of this profile.\nIt can read pages, type, click, manage tabs and download files.\nApprove only if you just requested this connection."));
        else if (approved)
            status->setText(paused ? tr("Paused") : tr("Browser control active • %1").arg(current_method));
        else
            status->setText(tr("Waiting for a local connection"));
    }

    void disconnect_peer()
    {
        ++generation;
        ++request;
        approved = paused = busy = awaiting_consent = false;
        current_method.clear();
        browser_proof.clear();
        if (auto* socket = peer.data()) {
            peer = nullptr;
            socket->disconnect(this);
            socket->abort();
            socket->deleteLater();
            clear_cursor();
        }
        refresh();
    }

    void disable()
    {
        if (server.isListening()) {
            server.close();
            QFile::remove(profile + "/mcp-token");
            QFile file(discovery);
            if (file.open(QIODevice::ReadOnly) && file.read(4096) == profile.toUtf8()) {
                file.close();
                file.remove();
            }
        }
        token.clear();
        disconnect_peer();
    }

    void listen()
    {
        if (server.isListening())
            return;
        auto failed = [&] {
            disable();
            status->setText(tr("Could not open a private connection for this profile."));
        };
        if (!QDir::isAbsolutePath(profile) || profile.startsWith("//"))
            return failed();
#ifdef Q_OS_UNIX
        QFileInfo directory(profile);
        if (directory.ownerId() != geteuid() || (directory.permissions() & (QFile::WriteGroup | QFile::WriteOther)))
            return failed();
        auto address = profile + "/mcp.sock";
#else
        auto address = "gribble-mcp-" + QString::fromLatin1(QCryptographicHash::hash(profile.toUtf8(), QCryptographicHash::Sha256).toHex().left(24));
#endif
        if (!server.listen(address))
            return failed();
        token = random_hex();
        auto path = QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation) + "/gribble";
        discovery = path + "/mcp-profile";
        if (!save_private(profile + "/mcp-token", token) || !QDir().mkpath(path) || !save_private(discovery, profile.toUtf8()))
            return failed();
        refresh();
    }

    void send(QJsonObject const& data)
    {
        auto bytes = QJsonDocument(data).toJson(QJsonDocument::Compact) + '\n';
        if (peer && (bytes.size() > 262144 || peer->write(bytes) != bytes.size()))
            disconnect_peer();
    }

    void accept_client()
    {
        while (auto* socket = server.nextPendingConnection()) {
            bool valid = !peer && server.isListening() && panel && panel->isVisible();
#ifdef Q_OS_LINUX
            ucred credentials {};
            socklen_t size = sizeof(credentials);
            valid = valid && getsockopt(static_cast<int>(socket->socketDescriptor()), SOL_SOCKET, SO_PEERCRED, &credentials, &size) == 0 && credentials.uid == geteuid();
#endif
            if (!valid) {
                socket->abort();
                socket->deleteLater();
                continue;
            }
            peer = socket;
            nonce = random_hex();
            socket->setReadBufferSize(131073);
            connect(socket, &QLocalSocket::disconnected, this, [this] { disconnect_peer(); });
            connect(socket, &QLocalSocket::readyRead, this, [this] { read_message(); });
            QTimer::singleShot(60000, socket, [this, socket] {
                if (peer == socket && !approved)
                    disconnect_peer();
            });
            send({ { "nonce", QString::fromLatin1(nonce) } });
        }
    }

    void read_message()
    {
        if (!peer || busy || awaiting_consent || peer->bytesAvailable() > 131072)
            return disconnect_peer();
        if (!peer->canReadLine())
            return;
        auto line = peer->readLine();
        if (peer->bytesAvailable())
            return disconnect_peer();
        auto data = QJsonDocument::fromJson(line).object();
        if (!approved) {
            auto other = data["nonce"].toString();
            static QRegularExpression const hex("\\A[0-9a-f]{64}\\z");
            if (!hex.match(other).hasMatch())
                return disconnect_peer();
            auto proof = [&](QByteArray const& role) {
                return QMessageAuthenticationCode::hash(role + ':' + nonce + ':' + other.toLatin1(), token, QCryptographicHash::Sha256).toHex();
            };
            auto supplied = data["proof"].toString().toLatin1();
            if (supplied.size() != 64 || CRYPTO_memcmp(supplied.constData(), proof("helper").constData(), 64))
                return disconnect_peer();
            browser_proof = proof("browser");
            awaiting_consent = true;
            refresh();
            panel->raise();
            return;
        }
        auto method = data["method"].toString();
        if (paused || !panel || !panel->isVisible() || panel->isMinimized() || !capabilities.contains(method) || data.size() != 2)
            return denied();
        data["op"] = "localTool";
        auto* raw = gribble_pairing_call("", QJsonDocument(data).toJson(QJsonDocument::Compact).constData());
        bool valid = raw && QJsonDocument::fromJson(raw).object()["ok"].toBool();
        gribble_pairing_free(raw);
        if (!valid)
            return denied();
        data.remove("op");
        data["binding"] = QString::fromLatin1(nonce);
        data["policy"] = 1;
        data["deadline"] = QDateTime::currentMSecsSinceEpoch() + 30000;
        current_method = method;
        busy = true;
        refresh();
        auto id = ++request;
        auto allowed = [weak = QPointer<State>(this), epoch = generation, id] {
            return weak && weak->peer && weak->approved && !weak->paused && weak->generation == epoch && weak->request == id
                && weak->busy && weak->panel && weak->panel->isVisible() && !weak->panel->isMinimized();
        };
        QTimer::singleShot(31000, this, [this, id] {
            if (busy && request == id)
                disconnect_peer();
        });
        dispatch(data, allowed, [weak = QPointer<State>(this), allowed, id](QJsonObject result) {
            if (!weak || weak->request != id || !weak->busy)
                return;
            bool deliver = allowed();
            weak->busy = false;
            if (!deliver)
                return weak->send({ { "state", "unknown_outcome" } });
            weak->send(result);
        });
    }

    void denied()
    {
        send({ { "state", "failed" }, { "error", QJsonObject { { "code", "denied" } } } });
    }

    QString profile;
    QString discovery;
    QStringList capabilities;
    Dispatch dispatch;
    std::function<void()> clear_cursor;
    QLocalServer server;
    QPointer<QLocalSocket> peer;
    QPointer<QDialog> panel;
    QLabel* status {};
    QPushButton* enable {};
    QPushButton* approve {};
    QPushButton* pause {};
    QByteArray token;
    QByteArray nonce;
    QByteArray browser_proof;
    QString current_method;
    bool approved {}, paused {}, busy {}, awaiting_consent {};
    quint64 generation {}, request {};
};

PairingClient::PairingClient(QObject* parent, QString profile, QStringList capabilities, Dispatch dispatch, std::function<void()> clear_cursor)
    : QObject(parent)
    , m_state(new State(this, std::move(profile), std::move(capabilities), std::move(dispatch), std::move(clear_cursor)))
{
}

void PairingClient::show_dialog(QWidget* parent)
{
    m_state->show(parent);
}

}
