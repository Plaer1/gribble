/*
 * Copyright (c) 2026, the Gribble developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include "TidalProvider.h"
#include "TidalPlayer.h"
#include "TidalSoneCatalog.h"
#include "TidalSoneLibrary.h"
#include "TidalWire.h"
#include <QByteArray>
#include <QCryptographicHash>
#include <QDateTime>
#include <QFileInfo>
#include <QHostAddress>
#include <QJsonArray>
#include <QJsonDocument>
#include <QNetworkReply>
#include <QRandomGenerator>
#include <QRegularExpression>
#include <QSettings>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTimer>
#include <QUrlQuery>
#include <algorithm>
#include <limits>
#include <memory>
#include <utility>

namespace Ladybird {

using namespace Qt::StringLiterals;

static constexpr qsizetype max_response_size = 2 * 1024 * 1024;
static constexpr int response_size_limit_status = -1;
static constexpr qsizetype max_pending_requests = 16;
static constexpr qint64 network_timeout_ms = 12000;
static constexpr qsizetype max_refresh_token_size = 16384;

static bool valid_refresh_token(QByteArray const& token)
{
    if (token.isEmpty() || token.size() > max_refresh_token_size)
        return false;
    for (char byte : token) {
        if (byte < '!' || byte > '~')
            return false;
    }
    return true;
}

static QJsonObject success(QJsonObject data = {})
{
    return { { u"ok"_s, true }, { u"data"_s, data } };
}

static QJsonObject failure(QString const& code, QString const& message)
{
    return { { u"ok"_s, false }, { u"error"_s, QJsonObject { { u"code"_s, code }, { u"message"_s, message } } } };
}

static QString resource_type(QString const& kind)
{
    if (kind == u"track" || kind == u"album" || kind == u"artist" || kind == u"playlist")
        return kind + u's';
    return {};
}

static bool valid_id(QString const& value)
{
    static QRegularExpression const pattern(u"^[A-Za-z0-9_-]{1,128}$"_s);
    return pattern.match(value).hasMatch();
}

static bool valid_redirect(QUrl const& url)
{
    static QRegularExpression const pattern(u"^http://127[.]0[.]0[.]1:[0-9]{4,5}/[A-Za-z0-9_/-]+$"_s);
    return url.isValid() && url.port() >= 1024 && url.port() <= 65535
        && pattern.match(url.toString(QUrl::FullyEncoded)).hasMatch();
}

static QByteArray random_base64url()
{
    QByteArray bytes(32, Qt::Uninitialized);
    for (qsizetype offset = 0; offset < bytes.size(); offset += 4) {
        auto word = QRandomGenerator::system()->generate();
        for (qsizetype byte = 0; byte < 4; ++byte)
            bytes[offset + byte] = static_cast<char>((word >> (8 * byte)) & 0xff);
    }
    return bytes.toBase64(QByteArray::Base64UrlEncoding | QByteArray::OmitTrailingEquals);
}

static QByteArray form_encode(QList<QPair<QString, QString>> const& fields)
{
    QByteArray encoded;
    for (auto const& [key, value] : fields) {
        if (!encoded.isEmpty())
            encoded.append('&');
        encoded += QUrl::toPercentEncoding(key) + '=' + QUrl::toPercentEncoding(value);
    }
    return encoded;
}

static bool state_matches(QByteArray const& candidate, QByteArray const& expected)
{
    if (candidate.size() != expected.size())
        return false;
    unsigned int difference = 0;
    for (qsizetype index = 0; index < expected.size(); ++index)
        difference |= static_cast<unsigned char>(candidate[index] ^ expected[index]);
    return difference == 0;
}

static void reply_to_callback(QTcpSocket& socket, QByteArray const& status, QByteArray const& message)
{
    socket.write("HTTP/1.1 " + status + "\r\nContent-Type: text/plain; charset=utf-8\r\n"
        "Cache-Control: no-store\r\nReferrer-Policy: no-referrer\r\n"
        "Content-Security-Policy: default-src 'none'; frame-ancestors 'none'\r\n"
        "Connection: close\r\nContent-Length: " + QByteArray::number(message.size())
        + "\r\n\r\n" + message);
    socket.disconnectFromHost();
}

TidalProvider::TidalProvider(QObject* parent)
    : QObject(parent)
{
}

TidalProvider::~TidalProvider()
{
    clearSession();
    m_restoreAttempted = true;
    m_canRetryRestore = false;
}

void TidalProvider::configure(Config config)
{
    if (config == m_config)
        return;
    clearSession();
    m_config = std::move(config);
    m_profileKey.clear();
    m_clientKey.clear();
    m_remembered = false;
    m_canRetryRestore = false;
    m_restoreAttempted = false;
    if (!m_config.fixtureMode && !m_config.profileSettingsFile.isEmpty() && !m_config.clientId.isEmpty() && valid_redirect(m_config.redirectUri)) {
        QFileInfo settings(m_config.profileSettingsFile);
        auto profile_path = QFileInfo(settings.absolutePath()).canonicalFilePath();
        if (profile_path.isEmpty())
            profile_path = settings.absolutePath();
        m_profileKey = QCryptographicHash::hash(profile_path.toUtf8(), QCryptographicHash::Sha256).toHex();
        auto client = m_config.clientId.toUtf8() + '\n' + m_config.redirectUri.toEncoded();
        m_clientKey = QCryptographicHash::hash(client, QCryptographicHash::Sha256).toHex();
    }
    m_fixtureFavorites.clear();
    m_fixturePlaylists.clear();
    m_fixtureEntries.clear();
    m_fixtureSerial = 0;
    if (m_config.fixtureMode)
        setState(u"ready"_s);
    else if (m_config.clientId.isEmpty() || !valid_redirect(m_config.redirectUri))
        setState(u"unconfigured"_s);
    else
        setState(u"signedOut"_s);
}

void TidalProvider::setState(QString state, QString message)
{
    m_state = std::move(state);
    m_message = std::move(message);
    Q_EMIT accountChanged(accountStatus());
}

bool TidalProvider::hasScope(QString const& scope) const
{
    return m_config.fixtureMode || m_scopes.contains(scope);
}

QJsonObject TidalProvider::accountStatus() const
{
    bool ready = m_state == u"ready";
    return {
        { u"state"_s, m_state },
        { u"fixture"_s, m_config.fixtureMode },
        { u"message"_s, m_message },
        { u"deviceSignIn"_s, m_deviceAuthorization.has_value() },
        { u"deviceUserCode"_s, m_deviceAuthorization ? m_deviceAuthorization->userCode : QString {} },
        { u"deviceVerificationUrl"_s, m_deviceAuthorization ? m_deviceAuthorization->verificationUrl.toString(QUrl::FullyEncoded) : QString {} },
        { u"remembered"_s, m_remembered },
        { u"canRetryRestore"_s, m_canRetryRestore },
        { u"accountContext"_s, !m_accountId.isEmpty() || m_config.fixtureMode ? u"ready"_s : m_accountLoading ? u"loading"_s : m_accountError.isEmpty() ? u"unknown"_s : u"unavailable"_s },
        { u"accountContextMessage"_s, m_accountError },
        { u"canRetryAccountContext"_s, !m_accountDenied && !m_accountError.isEmpty() },
        { u"capabilities"_s, QJsonObject {
            { u"catalog"_s, ready },
            { u"search"_s, ready },
            { u"library"_s, ready && hasScope(u"collection.read"_s) },
            { u"favorites"_s, ready && hasScope(u"collection.write"_s) },
            { u"playlists"_s, ready && hasScope(u"playlists.write"_s) },
            { u"ownedPlaylists"_s, ready && hasScope(u"playlists.read"_s) },
            { u"playback"_s, ready && (m_config.fixtureMode || (m_config.allowPlayback && hasScope(u"playback"_s))) },
        } },
    };
}

void TidalProvider::clearSession()
{
    ++m_generation;
    m_deviceAuthorization.reset();
    if (m_callbackServer) {
        m_callbackServer->close();
        m_callbackServer->deleteLater();
        m_callbackServer.clear();
    }
    if (m_authReply) {
        auto reply = std::exchange(m_authReply, {});
        reply->abort();
    }
    if (auto reply = std::exchange(m_accountReply, {}))
        reply->abort();
    for (auto id : m_pending.keys())
        cancel(id);
    m_accessToken.clear();
    m_refreshToken.clear();
    m_scopes.clear();
    m_searchIds.clear();
    m_createdPlaylists.clear();
    m_expiry = {};
    m_rateLimit = {};
    m_accountRetryDelay = {};
    m_accountDenied = false;
    m_accountLoading = false;
    m_accountId.clear();
    m_accountCountry.clear();
    m_accountError.clear();
}

void TidalProvider::disconnectAccount()
{
    clearSession();
    m_restoreAttempted = true;
    m_canRetryRestore = false;
    m_remembered = false;
    if (m_config.fixtureMode)
        setState(u"ready"_s);
    else if (m_config.clientId.isEmpty() || !valid_redirect(m_config.redirectUri))
        setState(u"unconfigured"_s);
    else {
        setState(u"signedOut"_s);
        forgetRememberedAccount();
    }
}

void TidalProvider::cancelSignIn(QString message)
{
    if (m_state != u"signingIn")
        return;
    clearSession();
    setState(u"signedOut"_s, std::move(message));
}

QString TidalProvider::disconnectMarker() const
{
    return u"disconnected/"_s + QString::fromLatin1(m_clientKey);
}

bool TidalProvider::setDisconnectMarker(bool disconnected)
{
    QSettings settings(m_config.profileSettingsFile, QSettings::IniFormat);
    if (disconnected)
        settings.setValue(disconnectMarker(), true);
    else
        settings.remove(disconnectMarker());
    settings.sync();
    return settings.status() == QSettings::NoError;
}

void TidalProvider::restoreRememberedAccount(bool retry)
{
    if (m_profileKey.isEmpty() || (m_state != u"signedOut" && m_state != u"error")
        || (retry ? !m_canRetryRestore : m_restoreAttempted))
        return;

    m_restoreAttempted = true;
    m_canRetryRestore = false;
    QSettings settings(m_config.profileSettingsFile, QSettings::IniFormat);
    if (settings.value(disconnectMarker(), false).toBool())
        return;

    setState(u"restoring"_s, u"Restoring your TIDAL sign-in…"_s);
    auto const generation = m_generation;
    m_accountStore.lookup(m_profileKey, m_clientKey, [this, generation](TidalAccountStore::Result result, QByteArray payload) {
        if (m_generation != generation)
            return;
        if (result != TidalAccountStore::Result::Success) {
            if (result == TidalAccountStore::Result::Locked) {
                m_canRetryRestore = true;
                setState(u"error"_s, u"Unlock your desktop wallet, then retry the saved sign-in."_s);
            } else if (result == TidalAccountStore::Result::Unavailable || result == TidalAccountStore::Result::Unsupported) {
                setState(u"signedOut"_s, u"The desktop wallet is unavailable. You can still sign in for this session."_s);
            } else {
                setState(u"signedOut"_s);
            }
            return;
        }
        auto record = QJsonDocument::fromJson(payload).object();
        auto refresh_token = record.value(u"refreshToken"_s).toString().toUtf8();
        if (record.value(u"version"_s).toInteger() != 1 || !valid_refresh_token(refresh_token)) {
            setState(u"signedOut"_s, u"The saved TIDAL sign-in could not be read. Sign in again."_s);
            return;
        }
        QStringList scopes;
        for (auto scope : record.value(u"scopes"_s).toArray())
            scopes.append(scope.toString());
        readGrantedScopes(scopes);
        m_refreshToken = std::move(refresh_token);
        m_remembered = true;
        refreshAccessToken();
    });
}

void TidalProvider::refreshAccessToken()
{
    // SONE refresh_token form (tidal_api.rs:1414): client_id, refresh_token,
    // grant_type=refresh_token, scope, optional client_secret.
    QList<QPair<QString, QString>> fields {
        { u"grant_type"_s, u"refresh_token"_s },
        { u"client_id"_s, m_config.clientId },
        { u"refresh_token"_s, QString::fromUtf8(m_refreshToken) },
        { u"scope"_s, QString::fromUtf8(TidalWire::kAuthScope) },
    };
    if (!m_config.clientSecret.isEmpty())
        fields.append({ u"client_secret"_s, m_config.clientSecret });
    requestTokens(form_encode(fields), true);
}

void TidalProvider::readGrantedScopes(QStringList const& scopes)
{
    m_scopes.clear();
    for (auto const& scope : m_config.scopes) {
        if (scopes.contains(scope))
            m_scopes.insert(scope);
    }
}

void TidalProvider::saveRememberedAccount()
{
    if (m_profileKey.isEmpty() || m_refreshToken.isEmpty())
        return;
    QJsonArray scopes;
    for (auto const& scope : m_config.scopes) {
        if (hasScope(scope))
            scopes.append(scope);
    }
    QJsonObject const record {
        { u"version"_s, 1 },
        { u"refreshToken"_s, QString::fromUtf8(m_refreshToken) },
        { u"scopes"_s, scopes },
    };
    auto const generation = m_generation;
    m_accountStore.save(m_profileKey, m_clientKey, QJsonDocument(record).toJson(QJsonDocument::Compact), [this, generation](TidalAccountStore::Result result, QByteArray) {
        if (m_generation != generation)
            return;
        m_remembered = result == TidalAccountStore::Result::Success && setDisconnectMarker(false);
        setState(u"ready"_s, m_remembered ? QString {} : u"Signed in for this session. Gribble could not save the sign-in in your desktop wallet."_s);
    });
}

void TidalProvider::forgetRememberedAccount()
{
    if (m_profileKey.isEmpty())
        return;
    auto const saved_marker = setDisconnectMarker(true);
    auto const generation = m_generation;
    m_accountStore.remove(m_profileKey, m_clientKey, [this, generation, saved_marker](TidalAccountStore::Result result, QByteArray) {
        if (m_generation != generation)
            return;
        if (result == TidalAccountStore::Result::Success || result == TidalAccountStore::Result::Unsupported)
            return;
        if (saved_marker)
            setState(m_state, u"Signed out. Gribble could not remove the saved sign-in from your desktop wallet."_s);
        else
            setState(m_state, u"Signed out for this session. Gribble could not clear the saved sign-in. Remove the Gribble Music entry from your desktop wallet."_s);
    });
}

bool TidalProvider::beginSignIn()
{
    if (m_config.fixtureMode || m_state == u"signingIn" || m_state == u"restoring" || m_state == u"ready" || m_state == u"refreshing")
        return false;
    if (m_config.clientId.isEmpty() || !valid_redirect(m_config.redirectUri) || m_config.scopes.isEmpty()) {
        setState(u"unconfigured"_s, u"Configure Gribble’s registered TIDAL app first."_s);
        return false;
    }

    clearSession();
    return true;
}

void TidalProvider::signIn()
{
    if (!beginSignIn())
        return;

    auto* server = new QTcpServer(this);
    server->setMaxPendingConnections(8);
    if (!server->listen(QHostAddress::LocalHost, static_cast<quint16>(m_config.redirectUri.port()))) {
        server->deleteLater();
        setState(u"error"_s, u"The registered sign-in port is unavailable."_s);
        return;
    }

    m_callbackServer = server;
    auto const generation = m_generation;
    auto const state = random_base64url();
    auto const verifier = random_base64url();
    auto const callback_deadline = QDeadlineTimer(180000);
    auto const challenge = QCryptographicHash::hash(verifier, QCryptographicHash::Sha256)
                               .toBase64(QByteArray::Base64UrlEncoding | QByteArray::OmitTrailingEquals);

    connect(server, &QTcpServer::newConnection, this, [this, server, generation, state, verifier, callback_deadline] {
        while (server->hasPendingConnections()) {
            auto* socket = server->nextPendingConnection();
            if (server->findChildren<QTcpSocket*>(Qt::FindDirectChildrenOnly).size() > 8) {
                socket->abort();
                socket->deleteLater();
                continue;
            }
            socket->setReadBufferSize(8193);
            QTimer::singleShot(3000, socket, &QTcpSocket::abort);
            connect(socket, &QTcpSocket::disconnected, socket, &QObject::deleteLater);
            connect(socket, &QTcpSocket::readyRead, this, [this, socket, generation, state, verifier, callback_deadline] {
                auto const header = socket->peek(8193);
                if (header.size() > 8192) {
                    reply_to_callback(*socket, "400 Bad Request", "Invalid sign-in callback.");
                    return;
                }
                if (!header.contains("\r\n\r\n"))
                    return;
                socket->readAll();
                auto const lines = header.split('\n');
                auto const request = lines.first().trimmed().split(' ');
                if (request.size() != 3 || request.first() != "GET" || m_generation != generation
                    || !m_callbackServer || callback_deadline.hasExpired()) {
                    reply_to_callback(*socket, "400 Bad Request", "Invalid sign-in callback.");
                    return;
                }
                auto const incoming = QUrl::fromEncoded(request[1], QUrl::StrictMode);
                auto const expectedHost = "127.0.0.1:" + QByteArray::number(m_config.redirectUri.port());
                QList<QByteArray> hosts;
                for (qsizetype i = 1; i < lines.size() && !lines[i].trimmed().isEmpty(); ++i) {
                    auto const colon = lines[i].indexOf(':');
                    if (colon >= 0 && lines[i].left(colon).toLower() == "host")
                        hosts.append(lines[i].mid(colon + 1).trimmed());
                }
                QUrlQuery const query(incoming);
                auto const states = query.allQueryItemValues(u"state"_s, QUrl::FullyDecoded);
                if (hosts != QList<QByteArray> { expectedHost } || !incoming.isValid()
                    || !incoming.scheme().isEmpty() || !incoming.authority().isEmpty()
                    || incoming.hasFragment() || incoming.path() != m_config.redirectUri.path()
                    || states.size() != 1 || !state_matches(states.first().toUtf8(), state)) {
                    reply_to_callback(*socket, "400 Bad Request", "This callback does not match the pending sign-in.");
                    return;
                }
                auto const codes = query.allQueryItemValues(u"code"_s, QUrl::FullyDecoded);
                auto const errors = query.allQueryItemValues(u"error"_s, QUrl::FullyDecoded);
                bool declined = errors.size() == 1 && !errors.first().isEmpty() && codes.isEmpty();
                if (!declined && (codes.size() != 1 || codes.first().isEmpty() || !errors.isEmpty())) {
                    reply_to_callback(*socket, "400 Bad Request", "This callback has no valid authorization response.");
                    return;
                }
                reply_to_callback(*socket, "200 OK", "TIDAL sign-in response received. You can close this tab.");
                m_callbackServer->close();
                QTimer::singleShot(1000, m_callbackServer, &QObject::deleteLater);
                m_callbackServer.clear();
                if (declined) {
                    setState(u"signedOut"_s, u"Sign-in was canceled or declined."_s);
                    return;
                }
                // SONE exchange_pkce_code form (tidal_api.rs:1700): code, client_id,
                // grant_type=authorization_code, redirect_uri, scope, code_verifier,
                // optional client_secret.
                QList<QPair<QString, QString>> fields {
                    { u"grant_type"_s, u"authorization_code"_s },
                    { u"client_id"_s, m_config.clientId },
                    { u"redirect_uri"_s, m_config.redirectUri.toString(QUrl::FullyEncoded) },
                    { u"code"_s, codes.first() },
                    { u"code_verifier"_s, QString::fromLatin1(verifier) },
                    { u"scope"_s, QString::fromUtf8(TidalWire::kAuthScope) },
                };
                if (!m_config.clientSecret.isEmpty())
                    fields.append({ u"client_secret"_s, m_config.clientSecret });
                requestTokens(form_encode(fields), false);
            });
        }
    });

    QTimer::singleShot(180000, server, [this, generation] {
        if (generation != m_generation || !m_callbackServer)
            return;
        clearSession();
        setState(u"signedOut"_s, u"TIDAL sign-in timed out."_s);
    });

    QUrl url(u"https://login.tidal.com/authorize"_s);
    url.setQuery(QString::fromLatin1(form_encode({
        { u"response_type"_s, u"code"_s },
        { u"client_id"_s, m_config.clientId },
        { u"redirect_uri"_s, m_config.redirectUri.toString(QUrl::FullyEncoded) },
        { u"scope"_s, m_config.scopes.join(u' ') },
        { u"state"_s, QString::fromLatin1(state) },
        { u"code_challenge_method"_s, u"S256"_s },
        { u"code_challenge"_s, QString::fromLatin1(challenge) },
    })), QUrl::StrictMode);
    setState(u"signingIn"_s);
    Q_EMIT authorizationRequested(url);
}

static QUrl parse_device_verification_url(QString const& value)
{
    if (value.isEmpty() || value.size() > 512)
        return {};
    QUrl url(value.startsWith(u"link.tidal.com") ? u"https://"_s + value : value, QUrl::StrictMode);
    if (!url.isValid() || url.scheme() != u"https" || url.host() != u"link.tidal.com"
        || !url.userInfo().isEmpty() || url.port() != -1 || url.hasFragment())
        return {};
    if (url.path().isEmpty())
        url.setPath(u"/"_s);
    return url;
}

static QUrl device_verification_url(QJsonObject const& response, QString const& user_code)
{
    auto base = parse_device_verification_url(response.value(u"verification_uri"_s).toString());
    if (base.isEmpty() || base.hasQuery() || base.path() != u"/")
        base = QUrl(u"https://link.tidal.com/"_s);

    auto complete = parse_device_verification_url(response.value(u"verification_uri_complete"_s).toString());
    if (!complete.isEmpty()) {
        auto const query = QUrlQuery(complete).queryItems(QUrl::FullyDecoded);
        if (complete.path() == base.path() && query.size() == 1 && query.first().second == user_code
            && (query.first().first == u"code" || query.first().first == u"user_code"))
            return complete;
        if (!complete.hasQuery() && complete.path() == base.path() + user_code)
            return complete;
    }
    return base;
}

void TidalProvider::signInWithCode()
{
    if (!beginSignIn())
        return;

    auto const generation = m_generation;
    m_deviceAuthorization.emplace();
    setState(u"signingIn"_s);
    QList<QPair<QString, QString>> fields {
        { u"client_id"_s, m_config.clientId },
        { u"scope"_s, m_config.scopes.join(u' ') },
    };
    if (!m_config.clientSecret.isEmpty())
        fields.append({ u"client_secret"_s, m_config.clientSecret });

    m_authReply = send(QUrl(u"https://auth.tidal.com/v1/oauth2/device_authorization"_s), "POST", form_encode(fields), false,
        [this, generation](int status, QByteArray bytes) {
            if (m_generation != generation || !m_deviceAuthorization)
                return;
            m_authReply.clear();
            if (status != 200) {
                auto message = status == 400 || status == 401 || status == 403
                    ? u"TIDAL did not issue a login code to this app registration. Try browser sign-in."_s
                    : u"Gribble could not request a TIDAL login code."_s;
                cancelSignIn(std::move(message));
                return;
            }

            auto const json = QJsonDocument::fromJson(bytes).object();
            auto const device_code = json.value(u"device_code"_s).toString();
            auto const user_code = json.value(u"user_code"_s).toString();
            auto const expires = json.value(u"expires_in"_s).toInt();
            auto const interval_value = json.value(u"interval"_s);
            auto const interval = interval_value.isUndefined() ? 5 : interval_value.toInt();
            static QRegularExpression const user_code_pattern(u"\\A[A-Za-z0-9-]{1,32}\\z"_s);
            if (!valid_refresh_token(device_code.toUtf8()) || !user_code_pattern.match(user_code).hasMatch()
                || expires <= 0 || expires > 3600 || interval <= 0 || interval > 3600) {
                cancelSignIn(u"TIDAL returned an invalid login code response."_s);
                return;
            }

            *m_deviceAuthorization = DeviceAuthorization {
                .code = device_code,
                .userCode = user_code,
                .verificationUrl = device_verification_url(json, user_code),
                .expiry = QDeadlineTimer(expires * 1000, Qt::PreciseTimer),
                .intervalSeconds = interval,
            };
            Q_EMIT accountChanged(accountStatus());
            scheduleDeviceTokenPoll();
        });
}

void TidalProvider::scheduleDeviceTokenPoll()
{
    if (!m_deviceAuthorization)
        return;
    auto const generation = m_generation;
    auto const remaining = m_deviceAuthorization->expiry.remainingTime();
    if (remaining <= 0) {
        cancelSignIn(u"The TIDAL login code expired."_s);
        return;
    }

    auto const until_next_poll = qMax(static_cast<qint64>(m_deviceAuthorization->intervalSeconds) * 1000, m_rateLimit.remainingTime());
    QTimer::singleShot(static_cast<int>(qMin(remaining, until_next_poll)), Qt::PreciseTimer, this, [this, generation] {
        if (m_generation == generation && m_deviceAuthorization)
            pollDeviceToken();
    });
}

void TidalProvider::pollDeviceToken()
{
    if (!m_deviceAuthorization)
        return;
    if (m_deviceAuthorization->expiry.hasExpired()) {
        cancelSignIn(u"The TIDAL login code expired."_s);
        return;
    }
    auto const generation = m_generation;
    QList<QPair<QString, QString>> fields {
        { u"grant_type"_s, u"urn:ietf:params:oauth:grant-type:device_code"_s },
        { u"client_id"_s, m_config.clientId },
        { u"device_code"_s, m_deviceAuthorization->code },
        { u"scope"_s, m_config.scopes.join(u' ') },
    };
    if (!m_config.clientSecret.isEmpty())
        fields.append({ u"client_secret"_s, m_config.clientSecret });
    m_authReply = send(QUrl(u"https://auth.tidal.com/v1/oauth2/token"_s), "POST", form_encode(fields), false,
        [this, generation](int status, QByteArray bytes) {
            if (m_generation != generation || !m_deviceAuthorization)
                return;
            m_authReply.clear();
            if (m_deviceAuthorization->expiry.hasExpired()) {
                cancelSignIn(u"The TIDAL login code expired."_s);
                return;
            }
            if (status == 200) {
                m_deviceAuthorization.reset();
                finishTokenRequest(status, bytes, false, false);
                return;
            }

            auto const error = QJsonDocument::fromJson(bytes).object().value(u"error"_s).toString();
            if (status == 400 && error == u"slow_down")
                m_deviceAuthorization->intervalSeconds += 5;
            else if (status == 0)
                m_deviceAuthorization->intervalSeconds = qMin(3600, m_deviceAuthorization->intervalSeconds * 2);
            else if (status != 429 && (status != 400 || error != u"authorization_pending")) {
                if (error == u"expired_token")
                    cancelSignIn(u"The TIDAL login code expired."_s);
                else if (error == u"access_denied")
                    cancelSignIn(u"TIDAL sign-in was declined."_s);
                else
                    cancelSignIn(u"TIDAL could not complete login-code sign-in. Try browser sign-in."_s);
                return;
            }
            scheduleDeviceTokenPoll();
        });
}

QNetworkReply* TidalProvider::send(QUrl const& url, QByteArray const& method, QByteArray const& body, bool authenticated, NetworkResult done)
{
    // This wrapper is for the existing OAuth token exchange and shared OpenAPI writes.
    auto accept = authenticated ? "application/vnd.api+json" : "application/json";
    auto content_type = authenticated ? "application/vnd.api+json" : "application/x-www-form-urlencoded";
    return sendWire(url, method, body, authenticated, accept, content_type, {}, [done = std::move(done)](int status, QByteArray bytes, QByteArray) {
        done(status, std::move(bytes));
    });
}

QNetworkReply* TidalProvider::sendApi(ApiHost host, QString const& path, QUrlQuery const& query, QByteArray const& method,
    QByteArray const& body, QByteArray const& version, QByteArray const& content_type, ApiResult done)
{
    static QRegularExpression const safe_path(u"\\A/v[12]/[A-Za-z0-9_/-]+\\z"_s);
    if (!path.startsWith(host == ApiHost::LegacyV1 ? u"/v1/" : u"/v2/") || !safe_path.match(path).hasMatch()
        || path.size() > 512 || version.size() > 256
        || std::any_of(version.cbegin(), version.cend(), [](unsigned char byte) { return byte <= ' ' || byte >= 127 || byte == '*' || byte == ','; })) {
        QTimer::singleShot(0, this, [done = std::move(done)] { done(400, {}, {}); });
        return nullptr;
    }
    auto const open_api = host == ApiHost::OpenApiV2;
    QUrl url(open_api ? u"https://openapi.tidal.com"_s : u"https://api.tidal.com"_s);
    url.setPath(path);
    url.setQuery(QString::fromLatin1(form_encode(query.queryItems(QUrl::FullyDecoded))), QUrl::StrictMode);
    // SONE sends no Accept on api.tidal.com catalog GETs (reqwest default); the
    // openapi playback route keeps its JSON:API accept.
    auto accept = open_api ? QByteArray("application/vnd.api+json") : QByteArray();
    return sendWire(url, method, body, true, accept, content_type, version, std::move(done));
}

QNetworkReply* TidalProvider::sendWire(QUrl const& url, QByteArray const& method, QByteArray const& body, bool authenticated,
    QByteArray const& accept, QByteArray const& content_type, QByteArray const& version, ApiResult done)
{
    QNetworkRequest request(url);
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
    request.setAttribute(QNetworkRequest::CookieLoadControlAttribute, QNetworkRequest::Manual);
    request.setAttribute(QNetworkRequest::CookieSaveControlAttribute, QNetworkRequest::Manual);
    request.setAttribute(QNetworkRequest::CacheLoadControlAttribute, QNetworkRequest::AlwaysNetwork);
    request.setAttribute(QNetworkRequest::CacheSaveControlAttribute, false);
    request.setTransferTimeout(network_timeout_ms);
    // SONE wire headers: Authorization Bearer + x-tidal-client-version on /v2/.
    auto const v2 = TidalWire::isV2Path(url.path(QUrl::FullyEncoded).toUtf8());
    for (auto const& [name, value] : TidalWire::requestHeaders(v2, authenticated, m_accessToken, accept))
        request.setRawHeader(name, value);
    if (!body.isEmpty() && !content_type.isEmpty())
        request.setHeader(QNetworkRequest::ContentTypeHeader, content_type);
    if (!version.isEmpty())
        request.setRawHeader("If-None-Match", version);
    auto* reply = m_network.sendCustomRequest(request, method, body);
    auto buffer = std::make_shared<QByteArray>();
    auto collect = [reply, buffer] {
        buffer->append(reply->read(max_response_size - buffer->size() + 1));
        if (buffer->size() > max_response_size)
            reply->abort();
    };
    connect(reply, &QNetworkReply::readyRead, this, collect);
    connect(reply, &QNetworkReply::finished, this, [this, reply, buffer, collect, done = std::move(done)]() mutable {
        if (reply->isReadable() && buffer->size() <= max_response_size)
            collect();
        int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        if (buffer->size() > max_response_size)
            status = response_size_limit_status;
        else if (reply->error() != QNetworkReply::NoError && status < 400)
            status = 0;
        if (status == 429) {
            bool ok = false;
            auto seconds = reply->rawHeader("Retry-After").toInt(&ok);
            m_rateLimit = QDeadlineTimer((ok ? qBound(1, seconds, 3600) : 30) * 1000);
        }
        auto version = reply->rawHeader("ETag");
        reply->deleteLater();
        done(status, status ? std::move(*buffer) : QByteArray {}, std::move(version));
    });
    QTimer::singleShot(network_timeout_ms, reply, &QNetworkReply::abort);
    return reply;
}

void TidalProvider::requestTokens(QByteArray const& body, bool refresh)
{
    auto generation = m_generation;
    bool restoring = m_state == u"restoring";
    m_authReply = send(QUrl(u"https://auth.tidal.com/v1/oauth2/token"_s), "POST", body, false, [this, generation, refresh, restoring](int status, QByteArray bytes) {
        if (m_generation != generation)
            return;
        m_authReply.clear();
        finishTokenRequest(status, bytes, refresh, restoring);
    });
}

void TidalProvider::finishTokenRequest(int status, QByteArray const& bytes, bool refresh, bool restoring)
{
    auto json = QJsonDocument::fromJson(bytes).object();
    auto token = json.value(u"access_token"_s).toString().toLatin1();
    auto type = json.value(u"token_type"_s).toString();
    int expires = json.value(u"expires_in"_s).toInt();
    auto new_refresh = json.value(u"refresh_token"_s).toString().toUtf8();
    static QRegularExpression const bearer(u"^[A-Za-z0-9._~+/-]+=*$"_s);
    if (status != 200 || expires <= 0 || type.compare(u"Bearer"_s, Qt::CaseInsensitive)
        || token.size() > 16384 || !bearer.match(QString::fromLatin1(token)).hasMatch()) {
        bool invalid_grant = refresh && (status == 400 || status == 401) && json.value(u"error"_s).toString() == u"invalid_grant";
        auto pending = m_pending.keys();
        clearSession();
        if (invalid_grant) {
            m_remembered = false;
            setState(u"error"_s, u"The saved TIDAL sign-in expired. Sign in again."_s);
            forgetRememberedAccount();
        } else if (refresh && (restoring || m_remembered)) {
            m_canRetryRestore = m_remembered;
            setState(u"error"_s, u"TIDAL could not renew your saved sign-in. Try again."_s);
        } else {
            setState(u"error"_s, u"TIDAL did not complete authorization. Sign in again."_s);
        }
        for (auto id : pending)
            Q_EMIT requestFinished(id, failure(u"authRequired"_s, m_message));
        return;
    }
    auto const old_scopes = m_scopes;
    bool rotated = valid_refresh_token(new_refresh) && new_refresh != m_refreshToken;
    m_accessToken = std::move(token);
    if (rotated)
        m_refreshToken = std::move(new_refresh);
    if (json.value(u"scope"_s).isString())
        readGrantedScopes(json.value(u"scope"_s).toString().split(u' ', Qt::SkipEmptyParts));
    else if (!refresh && !json.contains(u"scope"_s))
        readGrantedScopes(m_config.scopes);
    m_expiry = QDeadlineTimer(static_cast<qint64>(expires) * 1000);
    m_canRetryRestore = false;
    if (!refresh || rotated)
        m_remembered = false;
    setState(u"ready"_s, m_refreshToken.isEmpty() ? u"Signed in for this session. TIDAL did not issue a reusable sign-in."_s : QString {});
    if (rotated || old_scopes != m_scopes || !m_remembered)
        saveRememberedAccount();
    for (auto id : m_pending.keys()) {
        auto it = m_pending.find(id);
        if (it != m_pending.end() && it->waitingForRefresh) {
            it->waitingForRefresh = false;
            issue(id);
        }
    }
}

static QString account_id(QJsonValue const& value)
{
    auto id = value.toString();
    if (id.isEmpty() && value.isDouble() && value.toInteger() > 0)
        id = QString::number(value.toInteger());
    static QRegularExpression const pattern(u"\\A[1-9][0-9]{0,18}\\z"_s);
    return pattern.match(id).hasMatch() ? id : QString {};
}

static QString account_country(QJsonValue const& value)
{
    auto country = value.toString();
    static QRegularExpression const pattern(u"\\A[A-Z]{2}\\z"_s);
    return country != u"ZZ" && pattern.match(country).hasMatch() ? country : QString {};
}

bool TidalProvider::ensureAccount(quint64 request_id, bool needs_self_id)
{
    if (!m_accountId.isEmpty())
        return true;
    if (m_accountDenied || !m_accountRetryDelay.hasExpired() || !m_rateLimit.hasExpired()) {
        if (!needs_self_id)
            return true;
        auto const message = m_accountError.isEmpty() ? u"TIDAL account information is temporarily unavailable."_s : m_accountError;
        finish(request_id, failure(u"accountContextUnavailable"_s, message));
        return false;
    }
    m_pending[request_id].waitingForAccount = true;
    if (!m_accountLoading) {
        m_accountLoading = true;
        m_accountError.clear();
        requestAccount(false);
        Q_EMIT accountChanged(accountStatus());
    }
    return false;
}

void TidalProvider::retryAccountContext()
{
    if (m_state != u"ready" || m_accountDenied || m_accountLoading || !m_rateLimit.hasExpired()
        || !m_accountId.isEmpty() || m_config.fixtureMode)
        return;
    // A read with a current OAuth grant starts the next account lookup.
    // Retrying account details never forces consent or a token refresh.
    m_accountRetryDelay = {};
    if (m_expiry.remainingTime() > 15'000) {
        m_accountLoading = true;
        m_accountError.clear();
        requestAccount(false);
        Q_EMIT accountChanged(accountStatus());
    }
}

void TidalProvider::requestAccount(bool use_open_api)
{
    auto const generation = m_generation;
    auto const host = use_open_api ? ApiHost::OpenApiV2 : ApiHost::LegacyV1;
    auto const path = use_open_api ? u"/v2/users/me"_s : u"/v1/sessions"_s;
    m_accountReply = sendApi(host, path, {}, "GET", {}, {}, {}, [this, generation, use_open_api](int status, QByteArray bytes, QByteArray) {
        if (generation != m_generation)
            return;
        m_accountReply.clear();
        auto const document = QJsonDocument::fromJson(bytes).object();
        auto const user = document.value(u"data"_s).toObject();
        auto id = account_id(use_open_api ? user.value(u"id"_s) : document.value(u"userId"_s));
        auto country = account_country(use_open_api ? user.value(u"attributes"_s).toObject().value(u"country"_s) : document.value(u"countryCode"_s));
        if (status == 200 && !id.isEmpty() && !country.isEmpty()) {
            finishAccount(std::move(id), std::move(country), {}, false);
            return;
        }
        if (!use_open_api && hasScope(u"user.read"_s) && (status == 200 || status == 401 || status == 403 || status == 404 || status == 405)) {
            requestAccount(true);
            return;
        }
        bool const denied = status == 401 || status == 403;
        auto message = denied ? u"TIDAL did not authorize Gribble to read this account’s session."_s
            : status == 200  ? u"TIDAL did not provide a valid account ID and playback market."_s
                             : u"TIDAL account information is temporarily unavailable."_s;
        finishAccount({}, {}, std::move(message), denied);
    });
}

void TidalProvider::finishAccount(QString id, QString country, QString error, int status)
{
    m_accountLoading = false;
    m_accountId = std::move(id);
    m_accountCountry = std::move(country);
    m_accountError = std::move(error);
    m_accountDenied = status == 401 || status == 403;
    if (!m_accountError.isEmpty())
        m_accountRetryDelay = QDeadlineTimer(30'000);
    Q_EMIT accountChanged(accountStatus());
    for (auto request_id : m_pending.keys()) {
        auto request = m_pending.find(request_id);
        if (request == m_pending.end() || !request->waitingForAccount)
            continue;
        request->waitingForAccount = false;
        if (m_accountId.isEmpty())
            finish(request_id, failure(u"accountContextUnavailable"_s, m_accountError));
        else
            issue(request_id);
    }
}

void TidalProvider::cancel(quint64 id)
{
    auto it = m_pending.find(id);
    if (it == m_pending.end())
        return;
    auto reply = it->reply;
    m_pending.erase(it);
    if (reply)
        reply->abort();
}

void TidalProvider::finish(quint64 id, QJsonObject result)
{
    if (m_pending.remove(id))
        Q_EMIT requestFinished(id, result);
}

void TidalProvider::request(quint64 id, QString const& operation, QJsonObject const& args)
{
    if (m_pending.contains(id))
        return;
    if (m_pending.size() >= max_pending_requests) {
        Q_EMIT requestFinished(id, failure(u"busy"_s, u"Too many TIDAL requests are active."_s));
        return;
    }
    // Credential test is a diagnostic that runs before/without sign-in; it never
    // touches the live session tokens.
    if (operation == u"testCredentials") {
        auto const serial = ++m_requestSerial;
        m_pending.insert(id, Pending { .operation = operation, .args = args, .serial = serial });
        testCredentials(id);
        return;
    }
    if (m_state != u"ready") {
        Q_EMIT requestFinished(id, failure(u"authRequired"_s, u"Sign in to TIDAL first."_s));
        return;
    }
    if (!m_config.fixtureMode && !m_rateLimit.hasExpired()) {
        Q_EMIT requestFinished(id, failure(u"rateLimited"_s, u"TIDAL asked Gribble to wait before retrying."_s));
        return;
    }
    if (args.size() > 12) {
        Q_EMIT requestFinished(id, failure(u"invalid"_s, u"Invalid TIDAL request."_s));
        return;
    }

    auto serial = ++m_requestSerial;
    m_pending.insert(id, Pending { .operation = operation, .args = args, .serial = serial });
    if (m_config.fixtureMode) {
        QTimer::singleShot(0, this, [this, id, serial] {
            if (m_pending.value(id).serial == serial)
                fixtureRequest(id);
        });
        return;
    }
    if (m_expiry.remainingTime() > 15000) {
        issue(id);
        return;
    }
    if (m_refreshToken.isEmpty()) {
        finish(id, failure(u"authRequired"_s, u"TIDAL authorization expired. Sign in again."_s));
        if (m_expiry.hasExpired()) {
            clearSession();
            setState(u"signedOut"_s, u"TIDAL authorization expired. Sign in again."_s);
        }
        return;
    }
    m_pending[id].waitingForRefresh = true;
    if (!m_authReply)
        refreshAccessToken();
}

static QString id_of(QJsonObject const& resource)
{
    auto id = resource.value(u"id"_s).toString();
    return valid_id(id) ? id : QString {};
}

static int duration_of(QString const& duration)
{
    static QRegularExpression const pattern(u"^PT(?:(\\d{1,3})H)?(?:(\\d{1,3})M)?(?:(\\d{1,3})(?:\\.\\d+)?S)?$"_s);
    auto parts = pattern.match(duration);
    if (!parts.hasMatch())
        return 0;
    return parts.captured(1).toInt() * 3600 + parts.captured(2).toInt() * 60 + parts.captured(3).toInt();
}

static QJsonArray linkage(QJsonObject const& resource, QString const& relation)
{
    return resource.value(u"relationships"_s).toObject().value(relation).toObject().value(u"data"_s).toArray();
}

static QUrl safe_artwork(QString const& candidate)
{
    if (candidate.size() > 2048)
        return {};
    QUrl url(candidate, QUrl::StrictMode);
    auto const path = url.path(QUrl::FullyEncoded);
    static QRegularExpression const image_path(u"^/images/[A-Za-z0-9_./-]+$"_s);
    if (url.isValid() && url.scheme() == u"https" && url.host() == u"resources.tidal.com"
        && url.userInfo().isEmpty() && !url.authority().contains(u'@')
        && !url.hasFragment() && (url.port() == -1 || url.port() == 443)
        && image_path.match(path).hasMatch() && url.adjusted(QUrl::NormalizePathSegments).path(QUrl::FullyEncoded) == path)
        return url;
    return {};
}

struct ArtworkVariant {
    QUrl url;
    int width { 0 };
    int height { 0 };

    qint64 pixels() const { return static_cast<qint64>(width) * height; }
};

struct ArtworkSelection {
    ArtworkVariant thumbnail;
    ArtworkVariant fullSize;
};

static ArtworkSelection select_artwork(QJsonObject const& artwork)
{
    static QStringList const supported_types { u"image/jpeg"_s, u"image/png"_s, u"image/webp"_s, u"image/avif"_s, u"image/gif"_s };
    static QRegularExpression const named_dimensions(u"^([1-9][0-9]{0,4})x([1-9][0-9]{0,4})\\.(?:jpe?g|png|webp|avif|gif)$"_s, QRegularExpression::CaseInsensitiveOption);
    ArtworkSelection result;
    if (artwork.contains(u"mediaType"_s) && artwork.value(u"mediaType"_s).toString() != u"IMAGE")
        return result;

    auto const files = artwork.value(u"files"_s).toArray();
    ArtworkVariant unknown_size;
    for (auto const& value : files) {
        auto const file = value.toObject();
        auto const type_hint = file.value(u"type"_s);
        auto type = type_hint.toString().toLower();
        auto url = safe_artwork(file.value(u"href"_s).toString());
        if (url.isEmpty() || (!type_hint.isUndefined() && !type_hint.isString())
            || (!type.isEmpty() && !supported_types.contains(type)))
            continue;
        ArtworkVariant current { url };
        if (file.contains(u"meta"_s)) {
            auto const metadata = file.value(u"meta"_s).toObject();
            current.width = metadata.value(u"width"_s).toInt();
            current.height = metadata.value(u"height"_s).toInt();
            if (current.width <= 0 || current.height <= 0)
                continue;
        } else {
            // Older artwork records sometimes omit the dimensions, but the
            // rendition URL can still identify the advertised pixel size.
            auto const match = named_dimensions.match(url.fileName());
            if (!match.hasMatch()) {
                if (unknown_size.url.isEmpty())
                    unknown_size = current;
                continue;
            }
            current.width = match.captured(1).toInt();
            current.height = match.captured(2).toInt();
        }

        auto edge = qMax(current.width, current.height);
        if (edge > 8192 || current.pixels() > 32 * 1024 * 1024)
            continue;
        if (current.pixels() > result.fullSize.pixels())
            result.fullSize = current;
        if (edge > 640)
            continue;
        auto previous_edge = qMax(result.thumbnail.width, result.thumbnail.height);
        bool fits_target = edge <= 320;
        bool previous_fits = previous_edge > 0 && previous_edge <= 320;
        if (result.thumbnail.url.isEmpty() || (fits_target && !previous_fits)
            || (fits_target && previous_fits && current.pixels() > result.thumbnail.pixels())
            || (!fits_target && !previous_fits && current.pixels() < result.thumbnail.pixels()))
            result.thumbnail = current;
    }
    if (result.fullSize.url.isEmpty())
        result.fullSize = unknown_size;
    return result;
}

using IncludedResources = QHash<QString, QJsonObject>;

static IncludedResources included_resources(QJsonObject const& response)
{
    IncludedResources index;
    auto included = response.value(u"included"_s).toArray();
    for (auto const& value : included) {
        auto resource = value.toObject();
        auto id = id_of(resource);
        if (!id.isEmpty())
            index.insert(resource.value(u"type"_s).toString() + u'/' + id, resource);
    }
    return index;
}

static ArtworkSelection artwork_for_entity(QJsonObject const& resource, IncludedResources const& included)
{
    auto const type = resource.value(u"type"_s).toString();
    if (type == u"tracks") {
        for (auto const& value : linkage(resource, u"albums"_s)) {
            auto const id = id_of(value.toObject());
            if (id.isEmpty())
                continue;
            auto selection = artwork_for_entity(included.value(u"albums/"_s + id), included);
            if (!selection.fullSize.url.isEmpty())
                return selection;
        }
        return {};
    }
    if (type != u"albums" && type != u"artists" && type != u"playlists")
        return {};
    auto relation = type == u"artists" ? u"profileArt"_s : u"coverArt"_s;
    for (auto const& value : linkage(resource, relation)) {
        auto const id = id_of(value.toObject());
        if (id.isEmpty() || value.toObject().value(u"type"_s).toString() != u"artworks")
            continue;
        auto const artwork = included.value(u"artworks/"_s + id).value(u"attributes"_s).toObject();
        auto selection = select_artwork(artwork);
        if (!selection.fullSize.url.isEmpty())
            return selection;
    }
    return {};
}

static QString collection_added_at(QJsonObject const& meta)
{
    auto date = meta.value(u"addedAt"_s).toString();
    static QRegularExpression const iso_date(u"^[0-9]{4}-[0-9]{2}-[0-9]{2}T[0-9]{2}:[0-9]{2}:[0-9]{2}(?:\\.[0-9]{1,9})?(?:Z|[+-][0-9]{2}:[0-9]{2})$"_s);
    if (date.size() > 35 || !iso_date.match(date).hasMatch() || !QDateTime::fromString(date, Qt::ISODateWithMs).isValid())
        return {};
    return date;
}

static QJsonObject entity(QJsonObject const& representation, IncludedResources const& included)
{
    auto id = id_of(representation);
    auto type = representation.value(u"type"_s).toString();
    auto kind = type.chopped(1);
    if (id.isEmpty() || type.isEmpty() || resource_type(kind) != type)
        return {};
    auto resource = representation;
    if (!resource.contains(u"attributes"_s))
        resource = included.value(type + u'/' + id, representation);
    auto attributes = resource.value(u"attributes"_s).toObject();
    auto title = attributes.value(u"title"_s).toString().left(250);
    if (title.isEmpty())
        title = attributes.value(u"name"_s).toString().left(250);
    if (title.isEmpty())
        return {};

    QJsonObject result {
        { u"id"_s, id },
        { u"kind"_s, kind },
        { u"title"_s, title },
        { u"durationSeconds"_s, duration_of(attributes.value(u"duration"_s).toString()) },
    };
    auto artists = linkage(resource, u"artists"_s);
    if (!artists.isEmpty()) {
        auto artist_id = id_of(artists.first().toObject());
        if (!artist_id.isEmpty()) {
            auto artist = included.value(u"artists/"_s + artist_id);
            result.insert(u"trackArtistId"_s, artist_id);
            result.insert(u"subtitle"_s, artist.value(u"attributes"_s).toObject().value(u"name"_s).toString().left(250));
        }
    }
    auto albums = linkage(resource, u"albums"_s);
    if (!albums.isEmpty()) {
        auto album_id = id_of(albums.first().toObject());
        if (!album_id.isEmpty()) {
            result.insert(u"albumId"_s, album_id);
            auto album = included.value(u"albums/"_s + album_id);
            auto album_title = album.value(u"attributes"_s).toObject().value(u"title"_s).toString().left(250);
            if (!album_title.isEmpty())
                result.insert(u"albumTitle"_s, album_title);
        }
    }
    auto const artwork = artwork_for_entity(resource, included);
    if (!artwork.thumbnail.url.isEmpty())
        result.insert(u"artwork"_s, artwork.thumbnail.url.toString(QUrl::FullyEncoded));
    if (!artwork.fullSize.url.isEmpty())
        result.insert(u"hasArtwork"_s, true);
    if (kind == u"playlist") {
        auto item_count = attributes.value(u"numberOfItems"_s).toInteger(-1);
        if (item_count >= 0 && item_count <= std::numeric_limits<int>::max())
            result.insert(u"itemCount"_s, item_count);
    }
    auto const meta = representation.value(u"meta"_s).toObject();
    auto const added_at = collection_added_at(meta);
    if (!added_at.isEmpty())
        result.insert(u"addedAt"_s, added_at);
    auto entry_id = meta.value(u"itemId"_s).toString();
    if (valid_id(entry_id) && entry_id.size() <= 36)
        result.insert(u"entryId"_s, entry_id);
    return result;
}

static QJsonArray entities(QJsonArray const& source, IncludedResources const& included, QString const& kind = {})
{
    QJsonArray result;
    for (auto const& value : source) {
        auto item = entity(value.toObject(), included);
        if (!item.isEmpty() && (kind.isEmpty() || item.value(u"kind"_s).toString() == kind))
            result.append(item);
    }
    return result;
}

static QString next_cursor(QJsonObject const& links)
{
    auto link = links.value(u"next"_s);
    auto raw_url = link.isObject() ? link.toObject().value(u"href"_s).toString() : link.toString();
    auto const url = QUrl(raw_url, QUrl::StrictMode);
    for (auto const& [key, cursor] : QUrlQuery(url).queryItems(QUrl::FullyDecoded)) {
        if (key == u"page[cursor]")
            return cursor.size() <= 1024 ? cursor : QString {};
    }
    return {};
}

static QJsonObject list_result(QJsonArray items, QString const& cursor = {})
{
    QJsonObject data { { u"items"_s, items } };
    if (!cursor.isEmpty())
        data.insert(u"nextCursor"_s, cursor);
    return data;
}

// A short, token-redacted view of a response body so the panel can name the bad
// parameter (or show a test result) instead of only "HTTP 400". Caps length;
// strips JSON credential fields, bearer tokens and JWT-shaped strings.
static QString redacted_body(QByteArray const& bytes, int cap = 240)
{
    if (bytes.isEmpty())
        return {};
    auto text = QString::fromUtf8(bytes.left(cap));
    static QRegularExpression const fields(u"\"(access_token|refresh_token|id_token|client_secret|code)\"\\s*:\\s*\"[^\"]*\""_s);
    text.replace(fields, u"\"\\1\":\"[redacted]\""_s);
    static QRegularExpression const bearer(u"(?i)bearer\\s+[A-Za-z0-9._~+/-]+=*"_s);
    text.replace(bearer, u"Bearer [redacted]"_s);
    static QRegularExpression const jwt(u"[A-Za-z0-9_-]{12,}\\.[A-Za-z0-9_-]{12,}\\.[A-Za-z0-9_-]{12,}"_s);
    text.replace(jwt, u"[redacted]"_s);
    return text.left(cap);
}

static QJsonObject network_failure(int status, bool mutation, QByteArray const& body = {})
{
    if (mutation && (status == response_size_limit_status || status == 0 || status >= 500))
        return failure(u"mutationUnconfirmed"_s, u"The change could not be confirmed. Refresh the list before retrying."_s);
    QJsonObject result;
    switch (status) {
    case response_size_limit_status:
    case 413:
        result = failure(u"responseTooLarge"_s, u"TIDAL returned more data than Gribble can safely load at once. Try again or open the item on TIDAL."_s);
        break;
    case 0:
        result = failure(u"network"_s, u"Gribble could not complete the connection to TIDAL. Check your connection and retry."_s);
        break;
    case 400:
    case 405:
    case 406:
    case 415:
    case 422:
        result = failure(u"invalidRequest"_s, u"TIDAL rejected the catalog request (HTTP "_s + QString::number(status) + u"). Try again or open the item on TIDAL."_s);
        break;
    case 401:
        result = failure(u"authRequired"_s, u"TIDAL no longer accepts this session. Reconnect if the next request still fails."_s);
        break;
    case 403:
        result = failure(u"denied"_s, u"TIDAL denied this operation for the current app or account."_s);
        break;
    case 404:
        result = failure(u"unavailable"_s, u"This item is unavailable on TIDAL for this account."_s);
        break;
    case 429:
        result = failure(u"rateLimited"_s, u"TIDAL asked Gribble to wait before retrying."_s);
        break;
    default:
        if (status >= 500 && status < 600)
            result = failure(u"serviceUnavailable"_s, u"TIDAL could not complete the request (HTTP "_s + QString::number(status) + u"). Try again in a moment."_s);
        else
            result = failure(u"requestFailed"_s, u"TIDAL returned an unexpected response (HTTP "_s + QString::number(status) + u"). Try again."_s);
        break;
    }
    auto excerpt = redacted_body(body);
    if (!excerpt.isEmpty()) {
        auto error = result.value(u"error"_s).toObject();
        error.insert(u"message"_s, error.value(u"message"_s).toString() + u" · "_s + excerpt);
        error.insert(u"detail"_s, excerpt);
        result.insert(u"error"_s, error);
    }
    return result;
}
void TidalProvider::issue(quint64 request_id)
{
    auto pending = m_pending.value(request_id);
    auto const& operation = pending.operation;
    auto const& args = pending.args;
    auto const id = args.value(u"id"_s).toString();
    auto const kind = args.value(u"kind"_s).toString();
    auto const type = resource_type(kind);
    auto const cursor = args.value(u"cursor"_s).toString();
    auto const title = args.value(u"title"_s).toString().trimmed();
    auto const track_id = args.value(u"trackId"_s).toString();
    auto const entry_id = args.value(u"entryId"_s).toString();
    auto const invalid = [this, request_id] {
        finish(request_id, failure(u"invalid"_s, u"Invalid TIDAL request."_s));
    };
    auto const need_scope = [this, request_id](QString const& scope) {
        if (hasScope(scope))
            return true;
        finish(request_id, failure(u"scopeRequired"_s, u"This operation requires an approved TIDAL scope."_s));
        return false;
    };
    if (cursor.size() > 1024) {
        invalid();
        return;
    }

    // Catalog and library reads speak the SONE wire shapes through the Sone
    // planners. Playback keeps its existing OpenAPI manifest path below.
    bool const catalog_op = operation == u"section" || operation == u"search" || operation == u"detail"
        || operation == u"items" || operation == u"artwork";
    bool const library_op = TidalSoneLibrary::handles(operation);
    bool const write_op = operation == u"playlistCreate" || operation == u"playlistRename";
    if (catalog_op || library_op || write_op) {
        // The account's numeric id and market come from the native session.
        // Requests that address /v1/users/{id} need the id; the rest only need
        // the market, but waiting keeps the catalog consistent for the account.
        bool const needs_id = write_op
            || (library_op && operation != u"playlistFolders" && operation != u"playlistItems")
            || (operation == u"section" && args.value(u"section"_s).toString() == u"feed");
        if (!ensureAccount(request_id, needs_id))
            return;
    }
    if (catalog_op) {
        requestCatalog(request_id, TidalSoneCatalog::Stage::Primary);
        return;
    }
    if (write_op) {
        requestPlaylistMetadataWrite(request_id, operation == u"playlistCreate");
        return;
    }
    if (library_op) {
        auto account = TidalSoneLibrary::AccountContext { m_accountId, accountMarket(), m_ownedPlaylists.contains(id) };
        auto plan = TidalSoneLibrary::plan(operation, args, account);
        if (!plan) {
            invalid();
            return;
        }
        requestLibrary(request_id, *plan);
        return;
    }

    QString path;
    QByteArray method = "GET";
    QUrlQuery query;
    QJsonObject body;
    QString relation;
    QString mutation_key;
    if (operation == u"search") {
        auto search = args.value(u"query"_s).toString().trimmed();
        if (search.isEmpty() || search.size() > 200 || (!kind.isEmpty() && type.isEmpty())) {
            invalid();
            return;
        }
        relation = type.isEmpty() ? u"topHits"_s : type;
        if (cursor.isEmpty()) {
            path = u"/searchResults"_s;
            query.addQueryItem(u"filter[query]"_s, search);
            query.addQueryItem(u"include"_s, relation);
        } else {
            auto search_id = m_searchIds.value(search);
            if (search_id.isEmpty()) {
                finish(request_id, failure(u"expiredCursor"_s, u"Start this search again to refresh its results."_s));
                return;
            }
            path = u"/searchResults/"_s + search_id + u"/relationships/"_s + relation;
            query.addQueryItem(u"include"_s, relation);
        }
    } else if (operation == u"detail") {
        if (type.isEmpty() || !valid_id(id)) {
            invalid();
            return;
        }
        path = u'/' + type + u'/' + id;
        if (kind == u"album" || kind == u"playlist")
            relation = u"items"_s;
        else if (kind == u"artist")
            relation = u"tracks"_s;
        if (!cursor.isEmpty()) {
            if (relation.isEmpty()) {
                invalid();
                return;
            }
            path += u"/relationships/"_s + relation;
            query.addQueryItem(u"include"_s, relation);
            if (kind == u"artist")
                query.addQueryItem(u"collapseBy"_s, u"NONE"_s);
        } else {
            if (kind == u"track")
                query.addQueryItem(u"include"_s, u"artists,albums"_s);
            else if (kind == u"album")
                query.addQueryItem(u"include"_s, u"artists,items,coverArt"_s);
            else if (!relation.isEmpty())
                query.addQueryItem(u"include"_s, relation);
        }
    } else if (operation == u"ownedPlaylists") {
        if (!need_scope(u"playlists.read"_s))
            return;
        path = u"/playlists"_s;
        query.addQueryItem(u"filter[owners.id]"_s, u"me"_s);
        query.addQueryItem(u"include"_s, u"coverArt"_s);
    } else if (operation == u"library" || operation == u"favorite") {
        if (type.isEmpty() || (operation == u"favorite" && (!valid_id(id) || !args.value(u"enabled"_s).isBool()))) {
            invalid();
            return;
        }
        path = u"/userCollection"_s + type.first(1).toUpper() + type.sliced(1) + u"/me/relationships/items"_s;
        if (operation == u"library") {
            if (!need_scope(u"collection.read"_s))
                return;
            if (kind == u"track")
                query.addQueryItem(u"include"_s, u"items.artists,items.albums.coverArt"_s);
            else if (kind == u"album")
                query.addQueryItem(u"include"_s, u"items.artists,items.coverArt"_s);
            else if (kind == u"artist")
                query.addQueryItem(u"include"_s, u"items.profileArt"_s);
            else if (kind == u"playlist")
                query.addQueryItem(u"include"_s, u"items.coverArt"_s);
        } else {
            if (!need_scope(u"collection.write"_s))
                return;
            method = args.value(u"enabled"_s).toBool() ? "POST" : "DELETE";
            body.insert(u"data"_s, QJsonArray { QJsonObject { { u"id"_s, id }, { u"type"_s, type } } });
            mutation_key = path + u'/' + id;
        }
    } else if (operation == u"playlistCreate" || operation == u"playlistRename" || operation == u"playlistDelete"
        || operation == u"playlistAdd" || operation == u"playlistRemove") {
        if (!need_scope(u"playlists.write"_s))
            return;
        if ((operation != u"playlistCreate" && !valid_id(id))
            || ((operation == u"playlistCreate" || operation == u"playlistRename") && (title.isEmpty() || title.size() > 250))
            || ((operation == u"playlistAdd" || operation == u"playlistRemove") && !valid_id(track_id))
            || (operation == u"playlistRemove" && (!valid_id(entry_id) || entry_id.size() > 36))) {
            invalid();
            return;
        }
        path = u"/playlists"_s;
        if (operation != u"playlistCreate")
            path += u'/' + id;
        mutation_key = path;
        if (operation == u"playlistDelete") {
            method = "DELETE";
        } else if (operation == u"playlistAdd" || operation == u"playlistRemove") {
            path += u"/relationships/items"_s;
            bool remove = operation == u"playlistRemove";
            method = remove ? "DELETE" : "POST";
            QJsonObject item { { u"type"_s, u"tracks"_s }, { u"id"_s, track_id } };
            if (remove)
                item.insert(u"meta"_s, QJsonObject { { u"itemId"_s, entry_id } });
            body.insert(u"data"_s, QJsonArray { item });
        } else {
            bool create = operation == u"playlistCreate";
            method = create ? "POST" : "PATCH";
            QJsonObject attributes { { u"name"_s, title } };
            if (create)
                attributes.insert(u"accessType"_s, u"UNLISTED"_s);
            QJsonObject item { { u"type"_s, u"playlists"_s }, { u"attributes"_s, attributes } };
            if (!create)
                item.insert(u"id"_s, id);
            body.insert(u"data"_s, item);
        }
    } else if (operation == u"playback") {
        if (!valid_id(id)) {
            invalid();
            return;
        }
        if (!m_config.allowPlayback) {
            finish(request_id, failure(u"providerNotApproved"_s, u"Playback needs provider-approved Gribble access."_s));
            return;
        }
        if (!need_scope(u"playback"_s))
            return;
        path = u"/trackManifests/"_s + id;
        query.addQueryItem(u"adaptive"_s, u"false"_s);
        query.addQueryItem(u"formats"_s, u"AACLC"_s);
        query.addQueryItem(u"manifestType"_s, u"MPEG_DASH"_s);
        query.addQueryItem(u"uriScheme"_s, u"DATA"_s);
        query.addQueryItem(u"usage"_s, u"PLAYBACK"_s);
    } else {
        invalid();
        return;
    }
    if (!cursor.isEmpty() && method == "GET" && operation != u"playback")
        query.addQueryItem(u"page[cursor]"_s, cursor);
    if (!mutation_key.isEmpty()) {
        for (auto const& other : std::as_const(m_pending)) {
            if (other.mutationKey == mutation_key) {
                finish(request_id, failure(u"busy"_s, u"A change to this TIDAL item is already in progress."_s));
                return;
            }
        }
        m_pending[request_id].mutationKey = mutation_key;
    }

    QUrl url(u"https://openapi.tidal.com"_s);
    url.setPath(u"/v2"_s + path);
    // QUrlQuery preserves literal plus characters, which form-style servers may treat as spaces.
    url.setQuery(QString::fromLatin1(form_encode(query.queryItems(QUrl::FullyDecoded))), QUrl::StrictMode);
    auto bytes = body.isEmpty() ? QByteArray {} : QJsonDocument(body).toJson(QJsonDocument::Compact);
    auto generation = m_generation;
    auto serial = pending.serial;
    auto* reply = send(url, method, bytes, true, [this, request_id, generation, serial, operation, kind, cursor, relation, args, mutation = method != "GET"](int status, QByteArray bytes) {
        if (generation != m_generation || m_pending.value(request_id).serial != serial)
            return;
        if (status < 200 || status >= 300) {
            if (status == 401)
                m_expiry = {};
            finish(request_id, network_failure(status, mutation, bytes));
            return;
        }
        auto response = QJsonDocument::fromJson(bytes).object();
        if (operation == u"playback") {
            auto attributes = response.value(u"data"_s).toObject().value(u"attributes"_s).toObject();
            if (attributes.value(u"trackPresentation"_s).toString() != u"FULL") {
                finish(request_id, failure(u"fullTrackUnavailable"_s, u"TIDAL did not return a full track."_s));
                return;
            }
            auto drm = attributes.value(u"drmData"_s);
            if (!drm.isUndefined() && !drm.isNull()) {
                finish(request_id, failure(u"drmRequired"_s, u"This track needs TIDAL’s protected playback support."_s));
                return;
            }
            auto raw = attributes.value(u"uri"_s).toString();
            if (!raw.startsWith(u"data:application/dash+xml;base64,"_s) || raw.size() > 512 * 1024) {
                finish(request_id, failure(u"unsupportedFormat"_s, u"TIDAL returned a stream Gribble cannot open."_s));
                return;
            }
            QUrl url(raw, QUrl::StrictMode);
            if (!url.isValid()) {
                finish(request_id, failure(u"unsupportedFormat"_s, u"TIDAL returned an invalid stream."_s));
                return;
            }
            Q_EMIT playbackResolved(request_id, url, u"dash"_s, {});
            finish(request_id, success());
            return;
        }
        if (mutation && operation != u"playlistCreate") {
            if (operation == u"playlistDelete")
                m_createdPlaylists.remove(args.value(u"id"_s).toString());
            finish(request_id, success());
            return;
        }
        if (response.isEmpty()) {
            finish(request_id, failure(u"invalidResponse"_s, u"TIDAL returned an invalid catalog response."_s));
            return;
        }

        auto included = included_resources(response);
        auto main = response.value(u"data"_s);
        auto links = response.value(u"links"_s).toObject();
        if (operation == u"playlistCreate" || (operation == u"detail" && cursor.isEmpty())) {
            auto item = entity(main.toObject(), included);
            if (item.isEmpty()) {
                finish(request_id, failure(u"invalidResponse"_s, u"TIDAL returned an invalid catalog item."_s));
                return;
            }
            if (operation == u"playlistCreate")
                m_createdPlaylists.insert(item.value(u"id"_s).toString());
            if (item.value(u"kind"_s).toString() == u"playlist")
                item.insert(u"canEdit"_s, m_createdPlaylists.contains(item.value(u"id"_s).toString()) && hasScope(u"playlists.write"_s));
            QJsonObject result { { u"item"_s, item } };
            if (!relation.isEmpty()) {
                auto rows = entities(linkage(main.toObject(), relation), included);
                auto relation_links = main.toObject().value(u"relationships"_s).toObject().value(relation).toObject().value(u"links"_s).toObject();
                result.insert(u"items"_s, rows);
                auto next = next_cursor(relation_links);
                if (!next.isEmpty())
                    result.insert(u"nextCursor"_s, next);
            }
            finish(request_id, success(result));
            return;
        }

        auto source = main.toArray();
        if (operation == u"search" && cursor.isEmpty()) {
            for (auto const& row : source) {
                auto search_result = row.toObject();
                auto search_id = id_of(search_result);
                if (!search_id.isEmpty()) {
                    if (m_searchIds.size() >= 16)
                        m_searchIds.clear();
                    m_searchIds.insert(args.value(u"query"_s).toString().trimmed(), search_id);
                }
                auto section = search_result.value(u"relationships"_s).toObject().value(relation).toObject();
                auto items = entities(section.value(u"data"_s).toArray(), included, kind);
                if (!items.isEmpty() || !search_id.isEmpty()) {
                    finish(request_id, success(list_result(items, next_cursor(section.value(u"links"_s).toObject()))));
                    return;
                }
            }
        }
        auto rows = entities(source, included, operation == u"ownedPlaylists" ? u"playlist"_s : operation == u"detail" ? QString {} : kind);
        if (operation == u"library" || operation == u"ownedPlaylists") {
            for (qsizetype index = 0; index < rows.size(); ++index) {
                auto row = rows[index].toObject();
                if (operation == u"library")
                    row.insert(u"favorited"_s, true);
                if (row.value(u"kind"_s).toString() == u"playlist")
                    row.insert(u"canEdit"_s, m_createdPlaylists.contains(row.value(u"id"_s).toString()) && hasScope(u"playlists.write"_s));
                rows[index] = row;
            }
        }
        finish(request_id, success(list_result(rows, next_cursor(links))));
    });
    m_pending[request_id].reply = reply;
}

QString TidalProvider::accountMarket() const
{
    return m_accountCountry.isEmpty() ? u"US"_s : m_accountCountry;
}

void TidalProvider::requestCatalog(quint64 request_id, TidalSoneCatalog::Stage stage)
{
    auto pending = m_pending.value(request_id);
    auto const& operation = pending.operation;
    auto const& args = pending.args;
    TidalSoneCatalog::AccountContext const account { m_accountId, accountMarket() };
    auto plan = TidalSoneCatalog::plan(operation, args, account, stage);
    if (!plan) {
        finish(request_id, failure(u"invalid"_s, u"Invalid TIDAL request."_s));
        return;
    }
    auto const host = plan->host == TidalSoneCatalog::Host::OpenApiV2 ? ApiHost::OpenApiV2
        : plan->host == TidalSoneCatalog::Host::ApiV2          ? ApiHost::LegacyV2
                                                               : ApiHost::LegacyV1;
    auto const generation = m_generation;
    auto const serial = pending.serial;
    auto const section = plan->section;
    auto const try_legacy = section == u"home" && stage == TidalSoneCatalog::Stage::Primary;
    auto* reply = sendApi(host, plan->path, plan->query, "GET", {}, {}, {},
        [this, request_id, generation, serial, plan = std::move(*plan), stage, section, try_legacy](int status, QByteArray bytes, QByteArray) {
            if (generation != m_generation || m_pending.value(request_id).serial != serial)
                return;
            if (status < 200 || status >= 300) {
                if (status == 401)
                    m_expiry = {};
                if (try_legacy && (status == 0 || status == 404 || status >= 500)) {
                    requestCatalog(request_id, TidalSoneCatalog::Stage::Legacy);
                    return;
                }
                finish(request_id, network_failure(status, false, bytes));
                return;
            }
            auto result = TidalSoneCatalog::decode(plan, QJsonDocument::fromJson(bytes).object());
            if (result) {
                if (try_legacy && result->value(u"rawEmpty"_s).toBool()) {
                    requestCatalog(request_id, TidalSoneCatalog::Stage::Legacy);
                    return;
                }
                finish(request_id, success(std::move(*result)));
                return;
            }
            if (try_legacy) {
                requestCatalog(request_id, TidalSoneCatalog::Stage::Legacy);
                return;
            }
            finish(request_id, failure(u"invalidResponse"_s, u"TIDAL returned an invalid catalog response."_s));
        });
    if (auto it = m_pending.find(request_id); it != m_pending.end() && it->serial == serial)
        it->reply = reply;
}

void TidalProvider::requestLibrary(quint64 request_id, TidalSoneLibrary::RequestPlan plan)
{
    bool const mutation = plan.method != "GET";
    if (mutation && !plan.mutationKey.isEmpty()) {
        for (auto const& other : std::as_const(m_pending)) {
            if (other.mutationKey == plan.mutationKey) {
                finish(request_id, failure(u"busy"_s, u"A change to this TIDAL item is already in progress."_s));
                return;
            }
        }
        m_pending[request_id].mutationKey = plan.mutationKey;
    }
    auto const host = plan.host == TidalSoneLibrary::Host::OpenApiV2 ? ApiHost::OpenApiV2
        : plan.host == TidalSoneLibrary::Host::ApiV2                ? ApiHost::LegacyV2
                                                                    : ApiHost::LegacyV1;
    auto const generation = m_generation;
    auto const serial = m_pending.value(request_id).serial;
    auto const content_type = plan.body.isEmpty() ? QByteArrayLiteral("application/json") : QByteArrayLiteral("application/x-www-form-urlencoded");
    auto* reply = sendApi(host, plan.path, plan.query, plan.method, plan.body, plan.ifNoneMatch, content_type,
        [this, request_id, generation, serial, plan, mutation](int status, QByteArray bytes, QByteArray etag) {
            if (generation != m_generation || m_pending.value(request_id).serial != serial)
                return;
            if (status < 200 || status >= 300) {
                if (status == 401)
                    m_expiry = {};
                finish(request_id, network_failure(status, mutation, bytes));
                return;
            }
            auto result = TidalSoneLibrary::decode(plan, QJsonDocument::fromJson(bytes).object(), etag);
            if (!result.errorCode.isEmpty()) {
                finish(request_id, failure(result.errorCode, result.errorMessage));
                return;
            }
            if (result.next) {
                requestLibrary(request_id, std::move(*result.next));
                return;
            }
            if (plan.operation == u"ownedPlaylists" || plan.operation == u"library") {
                for (auto const& value : result.data.value(u"items"_s).toArray()) {
                    auto const item = value.toObject();
                    if (item.value(u"owned"_s).toBool())
                        m_ownedPlaylists.insert(item.value(u"id"_s).toString());
                }
            }
            finish(request_id, success(std::move(result.data)));
        });
    if (auto it = m_pending.find(request_id); it != m_pending.end() && it->serial == serial)
        it->reply = reply;
}

void TidalProvider::requestPlaylistMetadataWrite(quint64 request_id, bool create)
{
    auto pending = m_pending.value(request_id);
    auto const& args = pending.args;
    auto const id = args.value(u"id"_s).toString();
    auto const title = args.value(u"title"_s).toString().trimmed();
    if (title.isEmpty() || title.size() > 250 || (!create && !valid_id(id)) || (create && m_accountId.isEmpty())) {
        finish(request_id, failure(u"invalid"_s, u"Invalid TIDAL request."_s));
        return;
    }
    auto const mutation_key = create ? u"playlistCreate"_s : id;
    for (auto const& other : std::as_const(m_pending)) {
        if (other.mutationKey == mutation_key) {
            finish(request_id, failure(u"busy"_s, u"A change to this TIDAL item is already in progress."_s));
            return;
        }
    }
    m_pending[request_id].mutationKey = mutation_key;
    auto const generation = m_generation;
    auto const serial = pending.serial;
    auto const path = create ? u"/v1/users/"_s + m_accountId + u"/playlists"_s : u"/v1/playlists/"_s + id;
    auto const method = create ? QByteArrayLiteral("POST") : QByteArrayLiteral("PUT");
    QUrlQuery query;
    query.addQueryItem(u"countryCode"_s, accountMarket());
    auto const body = QByteArrayLiteral("title=") + QUrl::toPercentEncoding(title);
    auto* reply = sendApi(ApiHost::LegacyV1, path, query, method, body, {}, QByteArrayLiteral("application/x-www-form-urlencoded"),
        [this, request_id, generation, serial, create, id](int status, QByteArray bytes, QByteArray) {
            if (generation != m_generation || m_pending.value(request_id).serial != serial)
                return;
            if (status < 200 || status >= 300) {
                if (status == 401)
                    m_expiry = {};
                finish(request_id, network_failure(status, true, bytes));
                return;
            }
            auto item = QJsonDocument::fromJson(bytes).object();
            if (create) {
                auto const new_id = item.value(u"uuid"_s).toString();
                if (!new_id.isEmpty())
                    m_ownedPlaylists.insert(new_id);
            } else if (!id.isEmpty()) {
                m_ownedPlaylists.insert(id);
            }
            finish(request_id, success({ { u"item"_s, item } }));
        });
    if (auto it = m_pending.find(request_id); it != m_pending.end() && it->serial == serial)
        it->reply = reply;
}

void TidalProvider::testCredentials(quint64 request_id)
{
    if (m_config.clientId.isEmpty()) {
        finish(request_id, failure(u"settings"_s, u"Enter your developer.tidal.com client ID first."_s));
        return;
    }
    // Validate the registration with a real token request (client_credentials).
    // Response tokens are redacted; the raw body tells the user whether the
    // client id/secret is accepted. The live session tokens are untouched.
    QList<QPair<QString, QString>> fields {
        { u"grant_type"_s, u"client_credentials"_s },
        { u"client_id"_s, m_config.clientId },
        { u"scope"_s, QString::fromUtf8(TidalWire::kAuthScope) },
    };
    if (!m_config.clientSecret.isEmpty())
        fields.append({ u"client_secret"_s, m_config.clientSecret });
    auto const generation = m_generation;
    auto const serial = m_pending.value(request_id).serial;
    send(QUrl(u"https://auth.tidal.com/v1/oauth2/token"_s), "POST", form_encode(fields), false,
        [this, request_id, generation, serial](int status, QByteArray bytes) {
            if (generation != m_generation || m_pending.value(request_id).serial != serial)
                return;
            finish(request_id, success({
                { u"status"_s, status },
                { u"body"_s, redacted_body(bytes, 2000) },
            }));
        });
}

static QJsonObject fixture_item(QString const& id, QString const& kind, QString const& title, QString const& subtitle = {})
{
    return {
        { u"id"_s, id }, { u"kind"_s, kind }, { u"title"_s, title }, { u"subtitle"_s, subtitle },
        { u"artwork"_s, u"resource://ladybird/about-pages/tidal/fixture-cover-96.svg"_s },
        { u"hasArtwork"_s, true },
    };
}

void TidalProvider::fixtureRequest(quint64 request_id)
{
    auto pending = m_pending.value(request_id);
    auto const& operation = pending.operation;
    auto const& args = pending.args;
    auto const id = args.value(u"id"_s).toString();
    auto const kind = args.value(u"kind"_s).toString();
    auto const title = args.value(u"title"_s).toString().trimmed();
    auto const track_id = args.value(u"trackId"_s).toString();
    auto const entry_id = args.value(u"entryId"_s).toString();

    auto const now = QDateTime::currentDateTimeUtc();
    auto fixture_date = [&](int days_ago) { return now.addDays(-days_ago).toString(Qt::ISODate); };
    if (m_fixtureSerial == 0) {
        auto seed_playlist = [&](QString const& playlist_id, QString const& name, QStringList const& track_ids, int days_ago) {
            auto playlist = fixture_item(playlist_id, u"playlist"_s, name, u"Gribble Audio Lab"_s);
            playlist.insert(u"canEdit"_s, true);
            playlist.insert(u"addedAt"_s, fixture_date(days_ago));
            m_fixturePlaylists.insert(playlist_id, playlist);
            auto& entries = m_fixtureEntries[playlist_id];
            for (auto const& track : track_ids)
                entries.append(QJsonObject { { u"id"_s, track }, { u"entryId"_s, QString::number(++m_fixtureSerial) }, { u"addedAt"_s, fixture_date(days_ago) } });
        };
        seed_playlist(u"fixture-playlist-night"_s, u"Night Signals"_s, { u"fixture-track-1"_s, u"fixture-track-2"_s }, 1);
        seed_playlist(u"fixture-playlist-focus"_s, u"Focus Studies"_s, { u"fixture-track-1"_s }, 4);
        m_fixtureFavorites = { u"artist/fixture-artist"_s, u"album/fixture-album"_s, u"track/fixture-track-1"_s, u"track/fixture-track-2"_s };
    }

    QJsonObject artist = fixture_item(u"fixture-artist"_s, u"artist"_s, u"Gribble Audio Lab"_s, u"Synthetic catalog"_s);
    QJsonObject album = fixture_item(u"fixture-album"_s, u"album"_s, u"Signal Studies"_s, u"Gribble Audio Lab"_s);
    artist.insert(u"addedAt"_s, fixture_date(6));
    album.insert(u"addedAt"_s, fixture_date(3));
    auto make_track = [&](QString const& track, QString const& name, int days_ago) {
        auto item = fixture_item(track, u"track"_s, name, u"Gribble Audio Lab"_s);
        item.insert(u"trackArtistId"_s, artist.value(u"id"_s));
        item.insert(u"albumId"_s, album.value(u"id"_s));
        item.insert(u"albumTitle"_s, album.value(u"title"_s));
        item.insert(u"durationSeconds"_s, track == u"fixture-track-2" ? 3 : 5);
        item.insert(u"addedAt"_s, fixture_date(days_ago));
        item.insert(u"favorited"_s, m_fixtureFavorites.contains(u"track/"_s + track));
        return item;
    };
    QJsonArray tracks { make_track(u"fixture-track-1"_s, u"Opening Signal"_s, 0), make_track(u"fixture-track-2"_s, u"Evening Pulse"_s, 2) };
    QJsonArray catalog { artist, album, tracks[0], tracks[1] };
    for (auto const& playlist : m_fixturePlaylists) {
        auto item = playlist;
        item.insert(u"itemCount"_s, m_fixtureEntries.value(playlist.value(u"id"_s).toString()).size());
        catalog.append(item);
    }
    auto find_item = [&](QString const& item_id, QString const& item_kind = {}) {
        for (auto const& value : catalog) {
            auto item = value.toObject();
            auto type = item.value(u"kind"_s).toString();
            if (item.value(u"id"_s).toString() == item_id && (item_kind.isEmpty() || type == item_kind)) {
                item.insert(u"favorited"_s, m_fixtureFavorites.contains(type + u'/' + item_id));
                return item;
            }
        }
        return QJsonObject {};
    };

    if (operation == u"search" || operation == u"library" || operation == u"ownedPlaylists") {
        bool const owned_playlists = operation == u"ownedPlaylists";
        bool const library = operation == u"library" || owned_playlists;
        auto const search = args.value(u"query"_s).toString().trimmed();
        static QHash<QString, QStringList> const fixture_tags {
            { u"fixture-track-1"_s, { u"ambient"_s, u"electronic"_s, u"focus"_s, u"chill"_s, u"2020s"_s } },
            { u"fixture-track-2"_s, { u"electronic"_s, u"workout"_s, u"party"_s, u"2020s"_s } },
            { u"fixture-album"_s, { u"ambient"_s, u"electronic"_s, u"focus"_s, u"chill"_s, u"2020s"_s } },
            { u"fixture-artist"_s, { u"ambient"_s, u"electronic"_s, u"2020s"_s } },
            { u"fixture-playlist-night"_s, { u"ambient"_s, u"electronic"_s, u"chill"_s, u"2020s"_s } },
            { u"fixture-playlist-focus"_s, { u"ambient"_s, u"focus"_s, u"2020s"_s } },
        };
        auto const normalized_query = search.toLower();
        QJsonArray matches;
        if (search.size() <= 200) {
            for (auto const& value : catalog) {
                auto item = value.toObject();
                auto item_kind = item.value(u"kind"_s).toString();
                auto item_id = item.value(u"id"_s).toString();
                bool favorited = m_fixtureFavorites.contains(item_kind + u'/' + item_id);
                item.insert(u"favorited"_s, favorited);
                if ((owned_playlists && item_kind != u"playlist") || (!kind.isEmpty() && kind != item_kind)
                    || (library && !favorited && item_kind != u"playlist")
                    || (!library && !item.value(u"title"_s).toString().contains(search, Qt::CaseInsensitive)
                        && !item.value(u"subtitle"_s).toString().contains(search, Qt::CaseInsensitive)
                        && !fixture_tags.value(item_id).contains(normalized_query)))
                    continue;
                matches.append(item);
            }
        }
        finish(request_id, success(list_result(matches)));
        return;
    }
    auto const cursor = args.value(u"cursor"_s).toString();
    if ((operation == u"playlistItems" || (operation == u"detail" && kind == u"playlist" && !cursor.isEmpty()))
        && !find_item(id, u"playlist"_s).isEmpty()) {
        QJsonArray entries;
        if (cursor.isEmpty()) {
            for (auto const& value : m_fixtureEntries.value(id)) {
                auto link = value.toObject();
                auto entry = find_item(link.value(u"id"_s).toString(), u"track"_s);
                entry.insert(u"entryId"_s, link.value(u"entryId"_s));
                entry.insert(u"addedAt"_s, link.value(u"addedAt"_s));
                entries.append(entry);
            }
        }
        finish(request_id, success(list_result(entries)));
        return;
    }
    if (operation == u"artwork" && !resource_type(kind).isEmpty()
        && args.value(u"cursor"_s).toString().isEmpty() && !find_item(id, kind).isEmpty()) {
        finish(request_id, success({
            { u"artwork"_s, u"resource://ladybird/about-pages/tidal/fixture-cover-640.svg"_s },
            { u"width"_s, 640 },
            { u"height"_s, 640 },
        }));
        return;
    }
    if (operation == u"detail") {
        auto item = find_item(id, kind);
        if (!item.isEmpty()) {
            QJsonObject result { { u"item"_s, item } };
            if (kind == u"album" || kind == u"artist")
                result.insert(u"items"_s, tracks);
            finish(request_id, success(result));
            return;
        }
    }
    if (operation == u"playback" && !find_item(id, u"track"_s).isEmpty()) {
        auto const preview = id == u"fixture-track-2";
        Q_EMIT playbackResolved(request_id, QUrl(u"gribble-tidal-fixture:/tone.wav"_s), preview ? u"preview-wav"_s : u"wav"_s,
            { { u"isPreview"_s, preview }, { u"quality"_s, u"WAV"_s } });
        finish(request_id, success({ { u"isPreview"_s, preview } }));
        return;
    }
    if (operation == u"favorite" && args.value(u"enabled"_s).isBool() && !find_item(id, kind).isEmpty()) {
        auto key = kind + u'/' + id;
        if (args.value(u"enabled"_s).toBool())
            m_fixtureFavorites.insert(key);
        else
            m_fixtureFavorites.remove(key);
        finish(request_id, success());
        return;
    }
    if (operation == u"playlistCreate" && !title.isEmpty() && title.size() <= 250 && m_fixturePlaylists.size() < 64) {
        auto new_id = u"fixture-playlist-"_s + QString::number(++m_fixtureSerial);
        auto playlist = fixture_item(new_id, u"playlist"_s, title, u"Gribble Audio Lab"_s);
        playlist.insert(u"canEdit"_s, true);
        playlist.insert(u"addedAt"_s, fixture_date(0));
        playlist.insert(u"itemCount"_s, 0);
        m_fixturePlaylists.insert(new_id, playlist);
        finish(request_id, success({ { u"item"_s, playlist } }));
        return;
    }
    if (m_fixturePlaylists.contains(id)) {
        if (operation == u"playlistRename" && !title.isEmpty() && title.size() <= 250) {
            m_fixturePlaylists[id].insert(u"title"_s, title);
            finish(request_id, success());
            return;
        }
        if (operation == u"playlistDelete") {
            m_fixturePlaylists.remove(id);
            m_fixtureEntries.remove(id);
            m_fixtureFavorites.remove(u"playlist/"_s + id);
            finish(request_id, success());
            return;
        }
        if (operation == u"playlistAdd" && !find_item(track_id, u"track"_s).isEmpty()) {
            auto& entries = m_fixtureEntries[id];
            if (entries.size() < 256) {
                entries.append(QJsonObject { { u"id"_s, track_id }, { u"entryId"_s, QString::number(++m_fixtureSerial) }, { u"addedAt"_s, fixture_date(0) } });
                finish(request_id, success());
                return;
            }
        }
        if (operation == u"playlistRemove") {
            auto& entries = m_fixtureEntries[id];
            for (qsizetype index = 0; index < entries.size(); ++index) {
                auto entry = entries.at(index).toObject();
                if (entry.value(u"entryId"_s).toString() == entry_id && entry.value(u"id"_s).toString() == track_id) {
                    entries.removeAt(index);
                    finish(request_id, success());
                    return;
                }
            }
        }
    }

    finish(request_id, failure(u"unavailable"_s, u"This fixture operation or item is unavailable."_s));
}

}