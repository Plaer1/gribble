/*
 * Copyright (c) 2026-present, the Gribble developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/JsonObject.h>
#include <LibURL/Parser.h>
#include <LibWebView/BrowsingSession.h>
#include <QApplication>
#include <QCoreApplication>
#include <QDesktopServices>
#include <QJsonArray>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QSettings>
#include <QTimer>
#include <UI/Qt/BrowserWindow.h>
#include <UI/Qt/RemoteView.h>
#include <UI/Qt/Tab.h>
#include <UI/Qt/Tidal/TidalPage.h>
#include <UI/Qt/Tidal/TidalPlayer.h>
#include <UI/Qt/Tidal/TidalProvider.h>
#include <UI/Qt/Tidal/TidalRoute.h>
#include <UI/Qt/Tidal/TidalSecret.h>
#include <cmath>
#include <utility>

namespace Ladybird {

using namespace Qt::StringLiterals;

// BYO developer registration only. No client id or secret is bundled; the user
// supplies their own developer.tidal.com credentials through the Settings panel.
static constexpr auto default_redirect = "http://127.0.0.1:18476/tidal/callback";
static constexpr int visualization_protocol_version = 1;
static constexpr int visualization_visibility_interval_ms = 250;

static QJsonObject success(QJsonObject data = {})
{
    return { { u"ok"_s, true }, { u"data"_s, move(data) } };
}

static QJsonObject failure(QString code, QString message)
{
    return { { u"ok"_s, false }, { u"error"_s, QJsonObject { { u"code"_s, move(code) }, { u"message"_s, move(message) } } } };
}

static QString to_qstring(StringView value)
{
    return QString::fromUtf8(value.characters_without_null_termination(), value.length());
}

static StringView byte_view(QByteArray const& value)
{
    return { value.constData(), static_cast<size_t>(value.size()) };
}

static Optional<URL::URL> from_qurl(QUrl const& url)
{
    auto bytes = url.toEncoded();
    return URL::Parser::basic_parse(byte_view(bytes));
}

static bool valid_client_id(QString const& client_id)
{
    static QRegularExpression const id_pattern(u"^[A-Za-z0-9._-]{1,128}$"_s);
    return id_pattern.match(client_id).hasMatch();
}

static bool valid_redirect(QString const& redirect, QUrl const& redirect_url)
{
    static QRegularExpression const redirect_pattern(u"^http://127\\.0\\.0\\.1:[1-9][0-9]{0,4}/[A-Za-z0-9_/-]+$"_s);
    return redirect_pattern.match(redirect).hasMatch()
        && redirect_url.isValid() && redirect_url.port() >= 1024 && redirect_url.port() <= 65535;
}

class TidalService final : public QObject {
public:
    explicit TidalService(QObject* parent)
        : QObject(parent)
    {
        m_config.fixtureMode = TidalRoute::fixture_mode();
        m_config.allowPlayback = true;
        m_config.scopes = { u"playback"_s, u"user.read"_s, u"search.read"_s, u"collection.read"_s, u"collection.write"_s, u"playlists.read"_s, u"playlists.write"_s, u"recommendations.read"_s };
        if (!m_config.fixtureMode) {
            auto& settings = TidalRoute::settings();
            m_config.profileSettingsFile = settings.fileName();
            auto client_id = settings.value(u"clientId"_s).toString().trimmed();
            auto secret_stored = settings.value(u"clientSecret"_s).toString();
            auto redirect = settings.value(u"redirectUri"_s).toString().trimmed();
            QUrl redirect_url(redirect, QUrl::StrictMode);
            // BYO developer registration: only a stored, well-formed client id is
            // used. Empty is a valid state (no credentials bundled). The secret is
            // stored for token requests and never echoed back to the UI. It may be
            // lightly obfuscated (obf1:) at rest; decode it to plaintext in memory.
            if (valid_client_id(client_id))
                m_config.clientId = client_id;
            m_secret_protected = TidalSecret::is_obfuscated(secret_stored);
            m_config.clientSecret = TidalSecret::decode(secret_stored);
            m_protect_secret = settings.value(u"protectClientSecret"_s, true).toBool();
            if (valid_redirect(redirect, redirect_url))
                m_config.redirectUri = redirect_url;
            else
                m_config.redirectUri = QUrl(QString::fromLatin1(default_redirect));
            m_visualization_enabled = settings.value(u"visualizationEnabled"_s, false).toBool();
        }
        m_provider.configure(m_config);

        connect(&m_provider, &TidalProvider::accountChanged, this, [this](QJsonObject status) {
            auto const state = status.value(u"state"_s).toString();
            if (state != u"signingIn")
                m_sign_in_owner.clear();
            if (state != u"ready" && state != u"refreshing") {
                stop();
                cancel_requests();
            }
            broadcast_account();
        });
        connect(&m_provider, &TidalProvider::authorizationRequested, this, [this](QUrl const& url) {
            if (url.scheme() != u"https" || url.host() != u"login.tidal.com" || !url.userInfo().isEmpty()
                || url.port(443) != 443 || url.path() != u"/authorize")
                return;
            if (m_sign_in_in_default_browser) {
                if (!QDesktopServices::openUrl(url))
                    m_provider.cancelSignIn(u"Could not open the default browser. Try signing in inside Gribble."_s);
                return;
            }
            if (auto destination = from_qurl(url); destination.has_value() && m_sign_in_owner) {
                if (auto* view = m_sign_in_owner->owner_view())
                    view->open_url_in_new_tab(*destination, Web::HTML::ActivateTab::Yes);
            }
        });
        connect(&m_provider, &TidalProvider::requestFinished, this, [this](quint64 id, QJsonObject reply) {
            auto found = m_requests.take(id);
            if (!found.page)
                return;
            if (found.resolver) {
                if (m_play_request != id)
                    return;
                m_play_request = 0;
                if (!reply.value(u"ok"_s).toBool()) {
                    auto error = reply.value(u"error"_s).toObject();
                    m_playback_error = error.value(u"message"_s).toString();
                    m_playback_details.insert(u"errorCode"_s, error.value(u"code"_s).toString());
                } else if (!m_started_player) {
                    auto message = m_player.status().value(u"error"_s).toString();
                    if (message.isEmpty())
                        message = u"Gribble could not open this audio stream."_s;
                    reply = failure(u"playbackFailed"_s, move(message));
                }
                broadcast_playback();
            }
            found.page->respond(found.id, reply);
        });
        connect(&m_provider, &TidalProvider::playbackResolved, this, [this](quint64 id, QUrl const& url, QString const& format, QJsonObject const& details) {
            if (m_play_request == id && m_owner && m_owner->owner_view()) {
                m_playback_details = details;
                m_started_player = m_player.play(url, m_config.fixtureMode, details.value(u"isPreview"_s).toBool(), format == u"bts");
            }
        });
        connect(&m_player, &TidalPlayer::status_changed, this, [this](QJsonObject const&) {
            if (!update_visualization_subscription())
                broadcast_playback();
        });
        connect(&m_player, &TidalPlayer::visualization_frame, this, &TidalService::send_visualization_frame);
        m_visualization_visibility_timer.setInterval(visualization_visibility_interval_ms);
        connect(&m_visualization_visibility_timer, &QTimer::timeout, this, [this] { update_visualization_subscription(); });
        connect(qApp, &QApplication::focusChanged, this, [this] { update_visualization_subscription(); });
        connect(qApp, &QGuiApplication::applicationStateChanged, this, [this] { update_visualization_subscription(); });
    }

    void attach(TidalPage& page) { m_pages.insert(&page); }

    void detach(TidalPage& page)
    {
        m_pages.remove(&page);
        if (m_owner == &page)
            stop();
        if (m_sign_in_owner == &page) {
            m_sign_in_owner.clear();
            if (m_provider.accountStatus().value(u"state"_s).toString() == u"signingIn")
                m_provider.cancelSignIn();
        }
        auto requests = m_requests.keys();
        for (auto id : requests) {
            if (m_requests.value(id).page == &page) {
                m_requests.remove(id);
                m_provider.cancel(id);
            }
        }
    }

    QJsonObject account() const
    {
        auto account = m_provider.accountStatus();
        auto const state = account.value(u"state"_s).toString();
        account.insert(u"available"_s, true);
        account.insert(u"enabled"_s, TidalRoute::enabled());
        account.insert(u"authenticated"_s, state == u"ready" || state == u"refreshing");
        account.insert(u"busy"_s, state == u"signingIn" || state == u"refreshing" || state == u"restoring");
        if (state == u"signingIn")
            account.insert(u"signInInDefaultBrowser"_s, m_sign_in_in_default_browser);
        account.insert(u"visualizationEnabled"_s, m_visualization_enabled);
        account.insert(u"clientId"_s, m_config.clientId);
        account.insert(u"redirectUri"_s, m_config.redirectUri.toString());
        // Never echo the secret back; only storage state (for the write-only
        // field's placeholder and the storage-status line).
        account.insert(u"hasClientSecret"_s, !m_config.clientSecret.isEmpty());
        account.insert(u"clientSecretProtected"_s, m_secret_protected);
        account.insert(u"protectClientSecret"_s, m_protect_secret);
        return account;
    }

    QJsonObject playback(TidalPage const& page) const
    {
        auto state = m_player.status();
        if (!m_playback_error.isEmpty()) {
            state.insert(u"state"_s, u"error"_s);
            state.insert(u"message"_s, m_playback_error);
        } else if (m_play_request && !m_started_player) {
            state.insert(u"state"_s, u"loading"_s);
        } else {
            state.insert(u"message"_s, state.take(u"error"_s));
        }
        state.insert(u"position"_s, state.take(u"positionMs"_s).toDouble() / 1000.0);
        state.insert(u"duration"_s, state.take(u"durationMs"_s).toDouble() / 1000.0);
        state.insert(u"trackId"_s, m_track_id);
        state.insert(u"generation"_s, static_cast<qint64>(m_generation));
        state.insert(u"isOwner"_s, m_owner == &page);
        if (m_owner == &page) {
            state.insert(u"isPreview"_s, m_playback_details.value(u"isPreview"_s).toBool());
            for (auto const& key : { u"quality"_s, u"errorCode"_s })
                state.insert(key, m_playback_details.value(key).toString());
        }
        state.insert(u"visualizationActive"_s, m_owner == &page && m_visualization_active);
        return state;
    }

    void receive(TidalPage& page, qint64 id, QString const& action, QJsonObject const& args)
    {
        auto reject = [&](QString code, QString message) { page.respond(id, failure(move(code), move(message))); };
        if (action == u"init") {
            m_provider.restoreRememberedAccount();
            auto info = account();
            if (auto target = TidalRoute::from_page_url(page.owner_view()->url()); target.has_value()) {
                info.insert(u"route"_s, QJsonObject {
                    { u"kind"_s, to_qstring(target->kind) },
                    { u"id"_s, to_qstring(target->id) },
                    { u"originalUrl"_s, to_qstring(target->original_url.serialize()) },
                });
            }
            info.insert(u"playback"_s, playback(page));
            page.respond(id, success(info));
            return;
        }
        if (action == u"retryAccountContext") {
            if (!page.consume_user_activation()) {
                reject(u"activationRequired"_s, u"Retry account information directly from the Music page."_s);
                return;
            }
            m_provider.retryAccountContext();
            page.respond(id, success(account()));
            return;
        }

        if (action == u"setVisualization") {
            auto value = args.value(u"enabled"_s);
            if (!value.isBool() || !page.consume_user_activation()) {
                reject(u"activationRequired"_s, u"Change the visualizer setting directly on the Music page."_s);
                return;
            }
            if (!m_config.fixtureMode) {
                auto& settings = TidalRoute::settings();
                settings.setValue(u"visualizationEnabled"_s, value.toBool());
                settings.sync();
                if (settings.status() != QSettings::NoError) {
                    reject(u"settings"_s, u"Gribble could not save the visualizer setting."_s);
                    return;
                }
            }
            m_visualization_enabled = value.toBool();
            update_visualization_subscription();
            broadcast_account();
            page.respond(id, success(account()));
            return;
        }

        if (action == u"openOriginal") {
            if (!page.consume_user_activation()) {
                reject(u"activationRequired"_s, u"Click Open original site to continue."_s);
                return;
            }
            auto kind = args.value(u"kind"_s).toString().toUtf8();
            auto item = args.value(u"id"_s).toString().toUtf8();
            auto target = kind.isEmpty() ? TidalRoute::from_page_url(page.owner_view()->url()) : TidalRoute::from_item(byte_view(kind), byte_view(item));
            if (!target.has_value()) {
                reject(u"invalidRoute"_s, u"This TIDAL page has no original address."_s);
                return;
            }
            page.respond(id, success());
            // Bypass the address-bar rewrite for this explicit escape.
            page.owner_view()->load(target->original_url);
            return;
        }

        if (action == u"enable") {
            auto value = args.value(u"enabled"_s);
            if (!value.isBool() || !page.consume_user_activation()) {
                reject(u"activationRequired"_s, u"Change this preference directly on the TIDAL page."_s);
                return;
            }
            if (!TidalRoute::set_enabled(value.toBool())) {
                reject(u"settings"_s, u"Gribble could not save this preference."_s);
                return;
            }
            broadcast_account();
            page.respond(id, success(account()));
            return;
        }

        if (action == u"configure") {
            if (!page.consume_user_activation()) {
                reject(u"activationRequired"_s, u"Save the Gribble app settings directly."_s);
                return;
            }
            auto client_id = args.value(u"clientId"_s).toString().trimmed();
            auto client_secret = args.value(u"clientSecret"_s).toString();
            auto clear_secret = args.value(u"clearSecret"_s).toBool();
            auto protect_secret = args.value(u"protectSecret"_s).toBool(true);
            auto redirect = args.value(u"redirectUri"_s).toString().trimmed();
            if (!configure(client_id, client_secret, redirect, clear_secret, protect_secret)) {
                reject(u"settings"_s, u"Enter the public client ID and the registered 127.0.0.1 HTTP callback with a port and path."_s);
                return;
            }
            page.respond(id, success(account()));
            return;
        }

        if (action == u"signIn" || action == u"signInWithCode" || action == u"cancelSignIn" || action == u"disconnect" || action == u"retryRestore") {
            if (!page.consume_user_activation()) {
                reject(u"activationRequired"_s, u"Start account changes directly on the TIDAL page."_s);
                return;
            }
            if (action == u"signIn" || action == u"signInWithCode") {
                if (m_provider.accountStatus().value(u"state"_s).toString() != u"signingIn") {
                    m_sign_in_owner = &page;
                    m_sign_in_in_default_browser = action == u"signIn" && args.value(u"defaultBrowser"_s).toBool();
                    if (action == u"signInWithCode")
                        m_provider.signInWithCode();
                    else
                        m_provider.signIn();
                }
            } else if (action == u"cancelSignIn") {
                m_provider.cancelSignIn();
            } else if (action == u"retryRestore") {
                m_provider.restoreRememberedAccount(true);
            } else {
                stop();
                cancel_requests();
                m_provider.disconnectAccount();
                m_sign_in_owner.clear();
            }
            page.respond(id, success(account()));
            return;
        }

        if (action == u"play") {
            auto id_value = args.value(u"id"_s).toString();
            static QRegularExpression const valid_track(u"\\A[1-9][0-9]{0,18}\\z"_s);
            auto const fixture_track = m_config.fixtureMode && (id_value == u"fixture-track-1" || id_value == u"fixture-track-2");
            auto const queue_advance = m_owner == &page && !m_play_request && m_player.status().value(u"state"_s).toString() == u"ended";
            if ((!fixture_track && !valid_track.match(id_value).hasMatch()) || (!queue_advance && !page.consume_user_activation())) {
                reject(u"activationRequired"_s, u"Select a track directly to start playback."_s);
                return;
            }
            stop();
            m_owner = &page;
            m_track_id = id_value;
            auto native_id = next_request(page, id, true);
            m_play_request = native_id;
            broadcast_playback();
            m_provider.request(native_id, u"playback"_s, args);
            return;
        }

        if (action == u"pause" || action == u"resume" || action == u"stop" || action == u"seek" || action == u"volume") {
            if (m_owner != &page) {
                reject(u"notOwner"_s, u"Playback controls belong to the tab playing this track."_s);
                return;
            }
            if (action == u"pause") {
                m_player.pause();
            } else if (action == u"resume") {
                m_player.resume();
            } else if (action == u"stop") {
                stop();
            } else {
                auto const key = action == u"seek" ? u"position"_s : u"volume"_s;
                auto value = args.value(key).toDouble(-1);
                if (!std::isfinite(value) || value < 0 || value > (action == u"seek" ? 24 * 3600 : 1)) {
                    reject(u"invalid"_s, u"Invalid playback setting."_s);
                    return;
                }
                if (action == u"seek")
                    m_player.seek(static_cast<qint64>(value * 1000));
                else
                    m_player.set_volume(value);
            }
            page.respond(id, success(playback(page)));
            return;
        }

        if (action == u"testCredentials") {
            if (!page.consume_user_activation()) {
                reject(u"activationRequired"_s, u"Test your app settings directly."_s);
                return;
            }
            m_provider.request(next_request(page, id, false), action, args);
            return;
        }

        auto const artwork = action == u"artwork";
        auto const read = action == u"search" || action == u"detail" || action == u"items" || action == u"playlistItems"
            || action == u"library" || action == u"ownedPlaylists" || action == u"playlistFolders" || action == u"section" || artwork;
        auto const write = action == u"favorite" || action == u"playlistCreate" || action == u"playlistRename"
            || action == u"playlistDelete" || action == u"playlistAdd" || action == u"playlistRemove";
        if (!read && !write) {
            reject(u"invalid"_s, u"Unsupported TIDAL action."_s);
            return;
        }
        if (write && !page.consume_user_activation()) {
            reject(u"activationRequired"_s, u"Make library changes directly on the TIDAL page."_s);
            return;
        }
        if (artwork && !page.consume_user_activation()) {
            reject(u"activationRequired"_s, u"Open the artwork directly on the Music page."_s);
            return;
        }
        m_provider.request(next_request(page, id, false), action, args);
    }

private:
    struct Request {
        QPointer<TidalPage> page;
        qint64 id { 0 };
        bool resolver { false };
    };

    bool configure(QString const& client_id, QString const& client_secret, QString const& redirect, bool clear_secret, bool protect_secret)
    {
        if (m_config.fixtureMode)
            return true;
        // Empty id is a valid (cleared) state. Non-empty values must be
        // well-formed. The secret is write-only: blank keeps the stored value,
        // a value replaces it, and clear_secret removes it.
        auto const id = client_id.trimmed();
        if (!id.isEmpty() && !valid_client_id(id))
            return false;
        auto const redirect_text = redirect.trimmed();
        QUrl redirect_url(redirect_text, QUrl::StrictMode);
        if (!redirect_text.isEmpty() && !valid_redirect(redirect_text, redirect_url))
            return false;
        if (redirect_text.isEmpty())
            redirect_url = QUrl(QString::fromLatin1(default_redirect));
        QString secret = m_config.clientSecret;
        if (clear_secret)
            secret = {};
        else if (!client_secret.isEmpty())
            secret = client_secret;
        // Store the secret lightly obfuscated when protection is on. Keeping a
        // legacy plaintext secret with protection on migrates it to obf1 here.
        auto const stored_secret = protect_secret ? TidalSecret::encode(secret) : secret;
        auto& settings = TidalRoute::settings();
        settings.setValue(u"clientId"_s, id);
        settings.setValue(u"clientSecret"_s, stored_secret);
        settings.setValue(u"redirectUri"_s, redirect_url.toString());
        settings.setValue(u"protectClientSecret"_s, protect_secret);
        settings.sync();
        if (settings.status() != QSettings::NoError)
            return false;
        stop();
        m_config.clientId = id;
        m_config.clientSecret = secret;
        m_secret_protected = protect_secret && !secret.isEmpty();
        m_protect_secret = protect_secret;
        m_config.redirectUri = redirect_url;
        m_provider.configure(m_config);
        m_provider.restoreRememberedAccount();
        return true;
    }

    quint64 next_request(TidalPage& page, qint64 id, bool resolver)
    {
        auto native_id = ++m_next_request;
        m_requests.insert(native_id, { &page, id, resolver });
        return native_id;
    }

    void stop()
    {
        if (m_play_request) {
            auto request = m_requests.take(m_play_request);
            m_provider.cancel(m_play_request);
            m_play_request = 0;
            if (request.page)
                request.page->respond(request.id, failure(u"canceled"_s, u"Playback was canceled."_s));
        }
        ++m_generation;
        m_owner.clear();
        m_track_id.clear();
        m_playback_error.clear();
        m_started_player = false;
        m_playback_details = {};
        m_player.stop();
    }

    void cancel_requests()
    {
        auto requests = std::exchange(m_requests, {});
        for (auto it = requests.cbegin(); it != requests.cend(); ++it) {
            m_provider.cancel(it.key());
            if (it->page)
                it->page->respond(it->id, failure(u"canceled"_s, u"The TIDAL account session changed."_s));
        }
    }

    void broadcast_account()
    {
        auto data = account();
        for (auto* page : m_pages)
            page->publish("tidalAccount"_string, data);
    }

    void broadcast_playback()
    {
        for (auto* page : m_pages)
            page->publish("tidalPlayback"_string, playback(*page));
    }

    bool owner_is_foreground() const
    {
        if (!m_owner || QApplication::applicationState() != Qt::ApplicationActive)
            return false;
        auto* view = m_owner->owner_view();
        if (!view)
            return false;
        auto const url = view->url();
        if (url.scheme() != "about"sv || url.serialize_path() != "tidal"sv)
            return false;
        auto* window = as_if<BrowserWindow>(QApplication::activeWindow());
        auto* tab = window && window->isVisible() && !window->isMinimized() ? window->current_tab() : nullptr;
        return tab && tab->is_loaded() && &tab->view() == view;
    }

    // Poll tab visibility only while analysis is opted into and audio is playing. Focus signals usually
    // update first, and every frame is also gated so a tab switch cannot forward a stale frame.
    bool update_visualization_subscription()
    {
        auto const can_subscribe = m_visualization_enabled && m_owner
            && m_player.status().value(u"state"_s).toString() == u"playing";
        if (can_subscribe && !m_visualization_visibility_timer.isActive())
            m_visualization_visibility_timer.start();
        else if (!can_subscribe)
            m_visualization_visibility_timer.stop();

        auto const active = can_subscribe && owner_is_foreground();
        if (active == m_visualization_active)
            return false;
        m_visualization_active = active;
        m_player.set_visualization_enabled(active);
        broadcast_playback();
        return true;
    }

    void send_visualization_frame(QJsonObject const& frame)
    {
        if (!m_visualization_active || !owner_is_foreground()) {
            update_visualization_subscription();
            return;
        }
        auto const waveform = frame.value(u"waveform"_s).toArray();
        auto const spectrum = frame.value(u"spectrum"_s).toArray();
        auto const sample_rate = frame.value(u"sampleRate"_s).toInteger(0);
        auto const timestamp = frame.value(u"timestampMs"_s).toInteger(-1);
        if (waveform.size() != 128 || spectrum.size() != 64 || sample_rate < 8'000 || sample_rate > 384'000 || timestamp < 0)
            return;
        m_owner->publish("tidalVisualization"_string, {
                                                           { u"version"_s, visualization_protocol_version },
                                                           { u"generation"_s, static_cast<qint64>(m_generation) },
                                                           { u"sampleRate"_s, sample_rate },
                                                           { u"timestampMs"_s, timestamp },
                                                           { u"waveform"_s, waveform },
                                                           { u"spectrum"_s, spectrum },
                                                       });
    }

    TidalProvider m_provider;
    TidalPlayer m_player;
    TidalProvider::Config m_config;
    QTimer m_visualization_visibility_timer;
    QSet<TidalPage*> m_pages;
    QHash<quint64, Request> m_requests;
    QPointer<TidalPage> m_owner;
    QPointer<TidalPage> m_sign_in_owner;
    bool m_sign_in_in_default_browser { false };
    QString m_track_id;
    QString m_playback_error;
    quint64 m_next_request { 0 };
    quint64 m_play_request { 0 };
    u64 m_generation { 0 };
    bool m_started_player { false };
    QJsonObject m_playback_details;
    bool m_visualization_enabled { false };
    bool m_visualization_active { false };
    bool m_secret_protected { false };
    bool m_protect_secret { true };
};

static TidalService& tidal_service()
{
    static QPointer<TidalService> instance;
    if (!instance)
        instance = new TidalService(QCoreApplication::instance());
    return *instance;
}

TidalPage::TidalPage(u64 web_ui_id, WebView::IsPrivate is_private, Optional<u64> owner_view_id)
    : WebUIPage(web_ui_id)
    , m_is_private(is_private)
    , m_owner_view_id(owner_view_id)
{
    if (m_is_private == WebView::IsPrivate::No && m_owner_view_id.has_value()) {
        m_service = &tidal_service();
        m_service->attach(*this);
    }
}

TidalPage::~TidalPage()
{
    if (m_service)
        m_service->detach(*this);
}

RemoteView* TidalPage::owner_view() const
{
    if (!m_owner_view_id.has_value())
        return nullptr;
    auto* view = RemoteView::find(*m_owner_view_id);
    if (!view || view->is_private() != m_is_private)
        return nullptr;
    return view;
}

void TidalPage::publish(String name, QJsonObject const& data)
{
    auto bytes = QJsonDocument(data).toJson(QJsonDocument::Compact);
    auto json = JsonValue::from_string(StringView { bytes.constData(), static_cast<size_t>(bytes.size()) });
    if (!json.is_error())
        send_message(move(name), json.release_value());
}

void TidalPage::respond(qint64 request_id, QJsonObject const& body)
{
    auto reply = body;
    reply.insert(u"id"_s, request_id);
    publish("tidalResponse"_string, reply);
}

void TidalPage::received_message(String const& name, JsonValue const& data)
{
    if (name != "tidalRequest"sv || !data.is_object())
        return;
    auto serialized = data.serialized();
    auto bytes = serialized.bytes_as_string_view();
    if (bytes.length() > 16 * 1024)
        return;
    auto request = QJsonDocument::fromJson(QByteArray::fromRawData(bytes.characters_without_null_termination(), bytes.length())).object();
    auto const id_value = request.value(u"id"_s);
    auto id = id_value.toInteger(-1);
    auto action = request.value(u"action"_s).toString();
    if (id < 0 || id > 9007199254740991LL || action.isEmpty())
        return;
    if (!m_service || !owner_view()) {
        if (action == u"init")
            respond(id, success({ { u"available"_s, false }, { u"enabled"_s, false }, { u"message"_s, u"TIDAL is available in regular Gribble tabs."_s } }));
        else
            respond(id, failure(u"unavailable"_s, u"TIDAL is available in regular Gribble tabs."_s));
        return;
    }
    m_service->receive(*this, id, action, request.value(u"args"_s).toObject());
}

}
