/*
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <QByteArray>
#include <QString>
#include <memory>

struct evp_pkey_st;

namespace Ladybird {

// One device key per binding. The profile stores only its opaque reference.
class PairingIdentity {
public:
    static std::unique_ptr<PairingIdentity> generate();
    static std::unique_ptr<PairingIdentity> load(QString const& reference);
    static bool forget(QString const& reference);
    bool save(QString const& reference) const;
    ~PairingIdentity();
    PairingIdentity(PairingIdentity const&) = delete;
    PairingIdentity& operator=(PairingIdentity const&) = delete;

    QByteArray public_key() const;
    QByteArray sign(QByteArray const&) const;
    static QByteArray proof(QByteArray const& origin, QByteArray const& operation, QByteArray const& time, QByteArray const& nonce, QByteArray const& body);
    static QByteArray nonce();

private:
    explicit PairingIdentity(evp_pkey_st* key)
        : m_key(key)
    {
    }
    evp_pkey_st* m_key;
};

}
