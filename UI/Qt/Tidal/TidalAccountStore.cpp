/*
 * Copyright (c) 2026-present, the Gribble developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#ifdef GRIBBLE_HAVE_TIDAL_SECRET_SERVICE
#    include <libsecret/secret.h>
#endif
#include <QThread>
#include <QTimer>
#include <UI/Qt/Tidal/TidalAccountStore.h>
#include <utility>

namespace Ladybird {

struct TidalAccountStore::Worker {
#ifdef GRIBBLE_HAVE_TIDAL_SECRET_SERVICE
    Worker()
    {
        target->moveToThread(&thread);
        QObject::connect(&thread, &QThread::finished, target, &QObject::deleteLater);
        thread.start();
    }

    ~Worker()
    {
        g_cancellable_cancel(cancellation);
        thread.quit();
        thread.wait();
        g_object_unref(cancellation);
    }

    QThread thread;
    QObject* target { new QObject };
    GCancellable* cancellation { g_cancellable_new() };
#endif
};

TidalAccountStore::TidalAccountStore() = default;
TidalAccountStore::~TidalAccountStore() = default;

void TidalAccountStore::lookup(QByteArray const& profile, QByteArray const& client, Completion completion)
{
    submit(Operation::Lookup, profile, client, {}, std::move(completion));
}

void TidalAccountStore::save(QByteArray const& profile, QByteArray const& client, QByteArray payload, Completion completion)
{
    submit(Operation::Save, profile, client, std::move(payload), std::move(completion));
}

void TidalAccountStore::remove(QByteArray const& profile, QByteArray const& client, Completion completion)
{
    submit(Operation::Remove, profile, client, {}, std::move(completion));
}

void TidalAccountStore::submit(Operation operation, QByteArray profile, QByteArray client, QByteArray payload, Completion completion)
{
#ifdef GRIBBLE_HAVE_TIDAL_SECRET_SERVICE
    if (!m_worker)
        m_worker = std::make_unique<Worker>();
    auto* cancellation = m_worker->cancellation;
    QMetaObject::invokeMethod(m_worker->target, [this, operation, profile = std::move(profile), client = std::move(client), payload = std::move(payload), completion = std::move(completion), cancellation]() mutable {
        static SecretSchema const schema = [] {
            SecretSchema schema {};
            schema.name = "org.gribble.Music.TidalAccount";
            schema.attributes[0] = { "profile", SECRET_SCHEMA_ATTRIBUTE_STRING };
            schema.attributes[1] = { "client", SECRET_SCHEMA_ATTRIBUTE_STRING };
            return schema;
        }();
        GError* error = nullptr;
        Result result = Result::Unavailable;
        QByteArray value;
        auto* service = secret_service_get_sync(SECRET_SERVICE_NONE, cancellation, &error);
        auto* attributes = secret_attributes_build(&schema, "profile", profile.constData(), "client", client.constData(), nullptr);
        if (service && operation == Operation::Save) {
            auto* secret = secret_value_new(payload.constData(), payload.size(), "application/json");
            if (secret_service_store_sync(service, &schema, attributes, SECRET_COLLECTION_DEFAULT, "Gribble Music – TIDAL", secret, cancellation, &error))
                result = Result::Success;
            secret_value_unref(secret);
        } else if (service) {
            // Do not request unlock on startup. A locked entry is different from a missing entry,
            // and can't be restored until the user unlocks their desktop wallet.
            auto* items = secret_service_search_sync(service, &schema, attributes, SECRET_SEARCH_ALL, cancellation, &error);
            if (!error) {
                result = operation == Operation::Lookup ? Result::Missing : Result::Success;
                for (auto* node = items; node; node = node->next) {
                    auto* item = SECRET_ITEM(node->data);
                    if (secret_item_get_locked(item)) {
                        result = Result::Locked;
                        continue;
                    }
                    if (operation == Operation::Remove) {
                        if (!secret_item_delete_sync(item, cancellation, &error)) {
                            result = Result::Unavailable;
                            break;
                        }
                        continue;
                    }
                    if (!secret_item_load_secret_sync(item, cancellation, &error)) {
                        result = Result::Unavailable;
                        break;
                    }
                    auto* secret = secret_item_get_secret(item);
                    if (!secret) {
                        result = Result::Unavailable;
                        continue;
                    }
                    gsize length = 0;
                    auto* bytes = secret_value_get(secret, &length);
                    if (length <= 24 * 1024) {
                        value = QByteArray(bytes, static_cast<qsizetype>(length));
                        result = Result::Success;
                    } else {
                        result = Result::Unavailable;
                    }
                    secret_value_unref(secret);
                    break;
                }
            }
            g_list_free_full(items, g_object_unref);
        }
        g_hash_table_unref(attributes);
        if (service)
            g_object_unref(service);
        if (error)
            g_error_free(error);
        QMetaObject::invokeMethod(this, [completion = std::move(completion), result, value = std::move(value)]() mutable {
            completion(result, std::move(value));
        }, Qt::QueuedConnection);
    }, Qt::QueuedConnection);
#else
    (void)operation;
    (void)profile;
    (void)client;
    (void)payload;
    QTimer::singleShot(0, this, [completion = std::move(completion)] { completion(Result::Unsupported, {}); });
#endif
}

}
