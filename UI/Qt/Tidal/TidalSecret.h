/*
 * Copyright (c) 2026, the Gribble developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Light obfuscation for the user's stored TIDAL client secret at rest. This is
 * NOT encryption: it is a fixed-key repeating XOR so a casual grep of the profile
 * settings file does not print the secret. The standalone settings tool uses the
 * identical scheme — keep the key, XOR, and 'obf1:' + standard base64 layout
 * exactly. clientId and redirectUri stay plaintext (not sensitive the same way).
 */

#pragma once

#include <QByteArray>
#include <QString>

namespace Ladybird::TidalSecret {

// Fixed 32-byte ASCII key (repeating XOR). Not a secret; obscurity only.
inline constexpr char kKey[] = "gribble-tidal-light-obf-key-32B!";
inline constexpr char kPrefix[] = "obf1:";

[[nodiscard]] inline QByteArray xor_bytes(QByteArray const& input)
{
    QByteArray out = input;
    auto const key_len = static_cast<int>(sizeof(kKey) - 1);
    for (int i = 0; i < out.size(); ++i)
        out[i] = static_cast<char>(static_cast<unsigned char>(out[i]) ^ static_cast<unsigned char>(kKey[i % key_len]));
    return out;
}

// plaintext secret -> "obf1:" + standard base64(XOR(utf8(secret))).
[[nodiscard]] inline QString encode(QString const& secret)
{
    if (secret.isEmpty())
        return {};
    return QString::fromLatin1(kPrefix) + QString::fromLatin1(xor_bytes(secret.toUtf8()).toBase64());
}

// stored value -> plaintext. "obf1:" -> base64-decode + XOR back; anything else
// is treated as legacy plaintext and returned unchanged.
[[nodiscard]] inline QString decode(QString const& stored)
{
    if (!stored.startsWith(QLatin1String(kPrefix)))
        return stored;
    auto raw = QByteArray::fromBase64(stored.mid(static_cast<int>(sizeof(kPrefix) - 1)).toLatin1());
    return QString::fromUtf8(xor_bytes(raw));
}

[[nodiscard]] inline bool is_obfuscated(QString const& stored)
{
    return stored.startsWith(QLatin1String(kPrefix));
}

}
