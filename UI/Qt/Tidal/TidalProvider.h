/*
 * Copyright (c) 2026, the Gribble developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <QDeadlineTimer>
#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QPointer>
#include <QSet>
#include <QStringList>
#include <QUrl>
#include <UI/Qt/Tidal/TidalAccountStore.h>
#include <functional>
#include <optional>

class QNetworkReply;
class QTcpServer;
class QUrlQuery;

namespace Ladybird {

namespace TidalSoneCatalog {
enum class Stage;
}
namespace TidalSoneLibrary {
struct RequestPlan;
}

class TidalProvider final : public QObject {
    Q_OBJECT

public:
    struct Config {
        QString clientId;
        QString clientSecret;
        QUrl redirectUri { QStringLiteral("http://127.0.0.1:18476/tidal/callback") };
        QStringList scopes { QStringLiteral("user.read") };
        QString profileSettingsFile;
        bool fixtureMode { false };
        bool allowPlayback { false };
        bool operator==(Config const&) const = default;
    };

    explicit TidalProvider(QObject* parent = nullptr);
    ~TidalProvider() override;

    void configure(Config);
    void restoreRememberedAccount(bool retry = false);
    void retryAccountContext();
    void signIn();
    void signInWithCode();
    void cancelSignIn(QString message = {});
    void disconnectAccount();
    QJsonObject accountStatus() const;
    void request(quint64 id, QString const& operation, QJsonObject const& args);
    void cancel(quint64 id);

Q_SIGNALS:
    void authorizationRequested(QUrl url);
    void accountChanged(QJsonObject status);
    void requestFinished(quint64 id, QJsonObject reply);
    void playbackResolved(quint64 id, QUrl url, QString format, QJsonObject details);

private:
    using NetworkResult = std::function<void(int, QByteArray)>;
    using ApiResult = std::function<void(int, QByteArray, QByteArray)>;
    enum class ApiHost { LegacyV1, LegacyV2, OpenApiV2 };
    struct Pending {
        QString operation;
        QJsonObject args;
        QPointer<QNetworkReply> reply {};
        quint64 serial { 0 };
        bool waitingForRefresh { false };
        bool waitingForAccount { false };
        bool retriedAfterUnauthorized { false };
        QString mutationKey {};
        bool basicPlaylistItems { false };
    };

    QNetworkReply* send(QUrl const&, QByteArray const& method, QByteArray const& body, bool authenticated, NetworkResult);
    QNetworkReply* sendApi(ApiHost, QString const& path, QUrlQuery const&, QByteArray const& method, QByteArray const& body, QByteArray const& version, QByteArray const& contentType, ApiResult);
    QNetworkReply* sendWire(QUrl const&, QByteArray const& method, QByteArray const& body, bool authenticated, QByteArray const& accept, QByteArray const& contentType, QByteArray const& version, ApiResult);
    bool beginSignIn();
    void scheduleDeviceTokenPoll();
    void pollDeviceToken();
    void requestTokens(QByteArray const&, bool refresh);
    void finishTokenRequest(int status, QByteArray const&, bool refresh, bool restoring);
    void refreshAccessToken();
    void startUnauthorizedRefresh();
    bool canRetryUnauthorized(int status, QJsonObject const&, quint64 tokenRevision) const;
    bool retryExpiredRead(quint64 requestId, int status, QJsonObject const&, quint64 tokenRevision);
    void saveRememberedAccount();
    void forgetRememberedAccount();
    void readGrantedScopes(QStringList const&);
    QString disconnectMarker() const;
    bool setDisconnectMarker(bool);
    void issue(quint64 id);
    bool ensureAccount(quint64 requestId, bool needsSelfId);
    QString accountMarket() const;
    void requestAccount(bool useOpenApi);
    void finishAccount(QString id, QString country, QString error, int status);
    void requestCatalog(quint64 requestId, TidalSoneCatalog::Stage);
    void requestLibrary(quint64 requestId, TidalSoneLibrary::RequestPlan);
    void requestPlaylistMetadataWrite(quint64 requestId, bool create);
    void testCredentials(quint64 requestId);
    void requestPlayback(quint64 requestId, QString const& trackId, bool preferLossless);
    void finishPlayback(quint64 requestId, QUrl const&, QString const& format, QJsonObject details);
    void fixtureRequest(quint64 id);
    void finish(quint64 id, QJsonObject);
    void setState(QString state, QString message = {});
    void clearSession();
    bool hasScope(QString const&) const;

    Config m_config;
    TidalAccountStore m_accountStore;
    QNetworkAccessManager m_network;
    QHash<quint64, Pending> m_pending;
    QSet<QString> m_ownedPlaylists;
    // State retained by the superseded Qt TIDAL sources; not part of the current provider design.
    QHash<QString, QString> m_searchIds;
    QSet<QString> m_createdPlaylists;
    struct DeviceAuthorization {
        QString code;
        QString userCode;
        QUrl verificationUrl;
        QDeadlineTimer expiry;
        int intervalSeconds { 5 };
    };

    std::optional<DeviceAuthorization> m_deviceAuthorization;
    QPointer<QTcpServer> m_callbackServer;
    QPointer<QNetworkReply> m_authReply;
    QPointer<QNetworkReply> m_accountReply;
    QDeadlineTimer m_expiry;
    QDeadlineTimer m_rateLimit;
    QDeadlineTimer m_accountRetryDelay;
    QDeadlineTimer m_unauthorizedRefreshDelay;
    QByteArray m_accessToken;
    QByteArray m_refreshToken;
    QSet<QString> m_scopes;
    QByteArray m_profileKey;
    QByteArray m_clientKey;
    bool m_restoreAttempted { false };
    bool m_remembered { false };
    bool m_canRetryRestore { false };
    bool m_accountDenied { false };
    bool m_accountLoading { false };
    bool m_accountWaitingForRefresh { false };
    bool m_accountRetriedAfterUnauthorized { false };
    bool m_refreshInProgress { false };
    QHash<QString, QString> m_playbackDenials;
    QString m_accountId;
    QString m_accountCountry;
    QString m_accountError;
    QString m_state { QStringLiteral("unconfigured") };
    QString m_message;
    QSet<QString> m_fixtureFavorites;
    QHash<QString, QJsonObject> m_fixturePlaylists;
    QHash<QString, QJsonArray> m_fixtureEntries;
    quint64 m_fixtureSerial { 0 };
    quint64 m_requestSerial { 0 };
    quint64 m_generation { 0 };
    quint64 m_tokenRevision { 0 };
};

}