/*
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalSocket>
#include <QMessageAuthenticationCode>
#include <QRandomGenerator>
#ifdef Q_OS_UNIX
#    include <unistd.h>
#endif
#ifdef Q_OS_LINUX
#    include <sys/socket.h>
#endif
#include <QRegularExpression>
#include <QStandardPaths>
#include <QTimer>
#include <cstdio>
#include <thread>

namespace {

constexpr int max_line = 256 * 1024;

struct Tool {
    QString name;
    QString description;
    QStringList fields;

    QJsonObject schema() const
    {
        QJsonObject properties;
        QJsonArray required;
        for (auto const& field : fields) {
            if (field != "cursor")
                required.append(field);
            if (field == "x" || field == "y")
                properties[field] = QJsonObject { { "type", "integer" }, { "minimum", -100000 }, { "maximum", 100000 } };
            else if (field == "text")
                properties[field] = QJsonObject { { "type", "string" }, { "maxLength", 32768 } };
            else if (field == "url")
                properties[field] = QJsonObject { { "type", "string" }, { "minLength", 1 }, { "maxLength", 8192 } };
            else
                properties[field] = QJsonObject { { "type", "string" }, { "minLength", 1 }, { "maxLength", 256 }, { "not", QJsonObject { { "pattern", "[^a-zA-Z0-9_-]" } } } };
        }
        return { { "type", "object" }, { "additionalProperties", false }, { "properties", properties }, { "required", required } };
    }

    bool accepts(QJsonObject const& args) const
    {
        for (auto const& key : args.keys()) {
            if (!fields.contains(key))
                return false;
        }
        for (auto const& field : fields) {
            auto value = args.value(field);
            if (field == "cursor" && value.isUndefined())
                continue;
            if (field == "x" || field == "y") {
                auto delta = value.toInteger(100001);
                if (delta < -100000 || delta > 100000)
                    return false;
                continue;
            }
            if (!value.isString())
                return false;
            auto text = value.toString();
            if (field == "text" || field == "url") {
                if ((field == "url" && text.isEmpty()) || text.toUcs4().size() > (field == "url" ? 8192 : 32768))
                    return false;
            } else {
                static QRegularExpression const handle("\\A[A-Za-z0-9_-]{1,256}\\z");
                if (!handle.match(text).hasMatch())
                    return false;
            }
        }
        return true;
    }
};

Tool const tools[] = {
    { "tabs.list", "List accessible tabs in the approved browser profile.", {} },
    { "tabs.create", "Open a new HTTP or HTTPS tab.", { "url" } },
    { "tabs.activate", "Bring a tab to the foreground.", { "tab" } },
    { "tabs.close", "Close a tab.", { "tab" } },
    { "page.navigate", "Navigate a tab to an HTTP or HTTPS URL.", { "tab", "url" } },
    { "page.inspect", "Read document text and available element handles.", { "tab", "document", "cursor" } },
    { "page.click", "Click a previously inspected element.", { "tab", "document", "element" } },
    { "page.type", "Enter text into a previously inspected editable element.", { "tab", "document", "element", "text" } },
    { "page.scroll", "Scroll by x and y CSS pixels.", { "tab", "document", "x", "y" } },
    { "downloads.start", "Start a download through the browser.", { "tab", "document", "url" } },
    { "downloads.status", "Check a download started in this session.", { "download" } },
    { "downloads.cancel", "Cancel a download started in this session.", { "download" } },
};

QByteArray encode(QJsonObject const& value)
{
    return QJsonDocument(value).toJson(QJsonDocument::Compact);
}

void reply(QJsonValue id, QJsonObject const& data, bool error = false)
{
    QJsonObject envelope { { "jsonrpc", "2.0" }, { "id", id }, { error ? "error" : "result", data } };
    auto line = encode(envelope) + '\n';
    fwrite(line.constData(), 1, static_cast<size_t>(line.size()), stdout);
    fflush(stdout);
}

void tool_error(QJsonValue id, QString code)
{
    QJsonObject text { { "type", "text" }, { "text", code } };
    reply(id, { { "isError", true }, { "content", QJsonArray { text } } });
}

class Server {
public:
    explicit Server(QString profile)
        : m_profile(std::move(profile))
    {
        m_socket.setReadBufferSize(max_line + 1);
        m_timeout.setSingleShot(true);
        QObject::connect(&m_timeout, &QTimer::timeout, [&] { stop(); });
        QObject::connect(&m_socket, &QLocalSocket::readyRead, [&] { read_response(); });
        QObject::connect(&m_socket, &QLocalSocket::disconnected, [&] { stop(); });
        QObject::connect(&m_socket, &QLocalSocket::errorOccurred, [&] { stop(); });
    }

    ~Server()
    {
        // EOF can arrive while the socket is still open. Disconnect callbacks
        // before destroying any of the state captured by them.
        m_socket.disconnect();
        m_socket.abort();
    }

    void receive(QByteArray const& line)
    {
        QJsonParseError error;
        auto doc = QJsonDocument::fromJson(line, &error);
        if (error.error != QJsonParseError::NoError)
            return reply({}, { { "code", -32700 }, { "message", "Parse error" } }, true);
        auto request = doc.object();
        auto method = request.value("method").toString();
        auto id = request.value("id");
        if (request.value("jsonrpc") != "2.0" || method.isEmpty() || (!id.isUndefined() && !id.isString() && !id.isDouble()))
            return reply({}, { { "code", -32600 }, { "message", "Invalid request" } }, true);
        auto params = request.value("params").toObject();
        if (id.isUndefined()) {
            if (method == "notifications/initialized" && m_initialized)
                m_ready = true;
            if (method == "notifications/cancelled" && !m_pending.isUndefined() && params.value("requestId") == m_pending) {
                m_pending = QJsonValue::Undefined;
                stop();
            }
            return;
        }
        auto fail = [&](int code, QString message) { reply(id, { { "code", code }, { "message", message } }, true); };
        if (request.contains("params") && !request.value("params").isObject())
            return fail(-32602, "Invalid parameters");
        if (method == "ping")
            return reply(id, {});
        if (method == "initialize" && !m_initialized) {
            QStringList versions { "2025-11-25", "2025-06-18", "2025-03-26", "2024-11-05" };
            auto version = params.value("protocolVersion").toString();
            m_initialized = true;
            return reply(id, { { "protocolVersion", versions.contains(version) ? version : versions.first() }, { "capabilities", QJsonObject { { "tools", QJsonObject {} } } }, { "serverInfo", QJsonObject { { "name", "gribble-mcp" }, { "version", "1.0" } } } });
        }
        if (!m_ready)
            return fail(-32002, "Not initialized");
        if (method == "tools/list") {
            QJsonArray list;
            for (auto const& tool : tools)
                list.append(QJsonObject { { "name", tool.name }, { "description", tool.description }, { "inputSchema", tool.schema() } });
            return reply(id, { { "tools", list } });
        }
        if (method != "tools/call")
            return fail(-32601, "Method not found");
        if (!m_pending.isUndefined())
            return fail(-32001, "Another tool call is pending");
        auto arguments = params.value("arguments");
        for (auto const& tool : tools) {
            if (tool.name != params.value("name").toString())
                continue;
            if ((!arguments.isUndefined() && !arguments.isObject()) || !tool.accepts(arguments.toObject()))
                return fail(-32602, "Invalid tool arguments");
            if (m_stopped)
                return tool_error(id, "disconnected");
            m_pending = id;
            m_command = encode({ { "method", tool.name }, { "params", arguments.toObject() } }) + '\n';
            m_timeout.start(90000);
            if (m_authenticated)
                send_command();
            else
                connect_to_browser();
            return;
        }
        fail(-32602, "Unknown tool");
    }

private:
    void stop()
    {
        if (m_stopped)
            return;
        m_stopped = true;
        m_timeout.stop();
        m_socket.abort();
        if (!m_pending.isUndefined())
            tool_error(m_pending, m_authenticated ? "unknown_outcome" : "denied");
        m_pending = QJsonValue::Undefined;
    }

    void send_command()
    {
        if (m_socket.write(m_command) != m_command.size())
            stop();
        m_command.clear();
    }

    void connect_to_browser()
    {
        if (m_profile.isEmpty()) {
            QFile discovery(QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation) + "/gribble/mcp-profile");
            if (!discovery.open(QIODevice::ReadOnly) || discovery.size() > 8192)
                return stop();
            m_profile = QString::fromUtf8(discovery.read(8192)).trimmed();
        }
        m_profile = QDir::cleanPath(m_profile);
        if (!QDir::isAbsolutePath(m_profile) || m_profile.startsWith("//") || m_profile.startsWith(':') || m_profile.contains(QChar::Null))
            return stop();
#ifdef Q_OS_UNIX
        QFileInfo directory(m_profile);
        if (!directory.isDir() || directory.ownerId() != geteuid() || (directory.permissions() & (QFile::WriteGroup | QFile::WriteOther)))
            return stop();
        QString address = m_profile + "/mcp.sock";
#else
        QString address = "gribble-mcp-" + QString::fromLatin1(QCryptographicHash::hash(m_profile.toUtf8(), QCryptographicHash::Sha256).toHex().left(24));
#endif
        m_socket.connectToServer(address);
    }

    void authenticate(QString const& nonce)
    {
#ifdef Q_OS_LINUX
        ucred peer {};
        socklen_t length = sizeof(peer);
        if (getsockopt(static_cast<int>(m_socket.socketDescriptor()), SOL_SOCKET, SO_PEERCRED, &peer, &length) != 0 || peer.uid != geteuid())
            return stop();
#endif
        static QRegularExpression const hex("\\A[0-9a-fA-F]{64}\\z");
        QFile secret(m_profile + "/mcp-token");
        if (!hex.match(nonce).hasMatch() || !secret.open(QIODevice::ReadOnly))
            return stop();
        auto token = secret.read(65);
        if (!hex.match(QString::fromLatin1(token)).hasMatch())
            return stop();
        quint32 random[8];
        QRandomGenerator::system()->fillRange(random);
        auto ours = QByteArray(reinterpret_cast<char const*>(random), sizeof(random)).toHex();
        auto proof = [&](QByteArray const& role) {
            return QMessageAuthenticationCode::hash(role + ':' + nonce.toLatin1() + ':' + ours, token, QCryptographicHash::Sha256).toHex();
        };
        m_expected = proof("browser");
        auto handshake = encode({ { "nonce", QString::fromLatin1(ours) }, { "proof", QString::fromLatin1(proof("helper")) } }) + '\n';
        if (m_socket.write(handshake) != handshake.size())
            stop();
    }

    void read_response()
    {
        if (m_pending.isUndefined() || m_socket.bytesAvailable() > max_line)
            return stop();
        if (!m_socket.canReadLine())
            return;
        auto response = QJsonDocument::fromJson(m_socket.readLine()).object();
        if (response.isEmpty() || m_socket.bytesAvailable() != 0)
            return stop();
        if (!m_authenticated) {
            if (m_expected.isEmpty())
                return authenticate(response.value("nonce").toString());
            if (!response.value("ok").toBool() || response.value("proof").toString().toLatin1() != m_expected)
                return stop();
            m_authenticated = true;
            m_expected.clear();
            return send_command();
        }
        m_timeout.stop();
        auto id = m_pending;
        m_pending = QJsonValue::Undefined;
        auto state = response.value("state").toString();
        if (state == "failed")
            return tool_error(id, response.value("error").toObject().value("code").toString("failed"));
        auto result = response.value("result");
        if (state != "succeeded" || !result.isObject() || encode(result.toObject()).size() > 65536)
            return tool_error(id, "unknown_outcome");
        QJsonObject text { { "type", "text" }, { "text", QString::fromUtf8(encode(result.toObject())) } };
        reply(id, { { "content", QJsonArray { text } }, { "structuredContent", result } });
    }

    QString m_profile;
    QLocalSocket m_socket;
    QTimer m_timeout;
    QJsonValue m_pending { QJsonValue::Undefined };
    QByteArray m_expected;
    QByteArray m_command;
    bool m_initialized { false };
    bool m_ready { false };
    bool m_authenticated { false };
    bool m_stopped { false };
};

}

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    auto args = app.arguments();
    if (args.size() != 1 && (args.size() != 3 || args.at(1) != "--profile" || !QDir::isAbsolutePath(args.at(2))))
        return 2;
    Server server(args.value(2));
    // Preserve cancellation and EOF while the browser is awaiting native consent.
    // Blocking delivery bounds the queue even if the caller floods stdin.
    std::thread reader([&] {
        QByteArray line;
        for (int c; (c = std::getc(stdin)) != EOF;) {
            if (c == '\n') {
                QMetaObject::invokeMethod(&app, [&] { server.receive(line); }, Qt::BlockingQueuedConnection);
                line.clear();
            } else if (line.size() == max_line) {
                break;
            } else {
                line.append(static_cast<char>(c));
            }
        }
        QMetaObject::invokeMethod(&app, &QCoreApplication::quit, Qt::QueuedConnection);
    });
    int result = app.exec();
    reader.join();
    return result;
}
