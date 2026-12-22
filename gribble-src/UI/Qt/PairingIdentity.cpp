/*
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include "PairingIdentity.h"
#include <QCryptographicHash>
#include <openssl/evp.h>
#include <openssl/rand.h>
#include <openssl/x509.h>

#if defined(Q_OS_WIN)
#    include <windows.h>

#    include <wincred.h>
#elif defined(Q_OS_MACOS)
#    include <Security/Security.h>
#elif defined(GRIBBLE_HAS_LIBSECRET)
#    ifdef signals
#        undef signals
#    endif
#    include <libsecret/secret.h>
#endif

namespace Ladybird {

enum class CredentialAction {
    Store,
    Read,
    Forget
};

// Called off the UI thread. A missing or locked credential service must never
// cause a private key to be written to the profile as a fallback.
static bool credential(CredentialAction action, QString const& reference, QByteArray& data)
{
    if (reference.isEmpty())
        return false;
#if defined(Q_OS_WIN)
    auto name = (QStringLiteral("Gribble/OpenClank/") + reference).toStdWString();
    if (action == CredentialAction::Forget)
        return CredDeleteW(name.c_str(), CRED_TYPE_GENERIC, 0);
    if (action == CredentialAction::Store) {
        CREDENTIALW item {};
        item.Type = CRED_TYPE_GENERIC;
        item.TargetName = name.data();
        item.CredentialBlob = reinterpret_cast<LPBYTE>(data.data());
        item.CredentialBlobSize = static_cast<DWORD>(data.size());
        item.Persist = CRED_PERSIST_LOCAL_MACHINE;
        return CredWriteW(&item, 0);
    }
    PCREDENTIALW stored = nullptr;
    if (!CredReadW(name.c_str(), CRED_TYPE_GENERIC, 0, &stored))
        return false;
    data = QByteArray(reinterpret_cast<char const*>(stored->CredentialBlob), stored->CredentialBlobSize);
    CredFree(stored);
    return true;
#elif defined(Q_OS_MACOS)
    auto query = CFDictionaryCreateMutable(nullptr, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    auto account = reference.toCFString();
    CFDictionarySetValue(query, kSecClass, kSecClassGenericPassword);
    CFDictionarySetValue(query, kSecAttrService, CFSTR("org.gribble.OpenClank"));
    CFDictionarySetValue(query, kSecAttrAccount, account);
    CFRelease(account);
    OSStatus status;
    if (action == CredentialAction::Store) {
        auto secret = CFDataCreate(nullptr, reinterpret_cast<UInt8 const*>(data.constData()), data.size());
        CFDictionarySetValue(query, kSecValueData, secret);
        CFRelease(secret);
        status = SecItemAdd(query, nullptr);
    } else if (action == CredentialAction::Forget) {
        status = SecItemDelete(query);
    } else {
        CFDictionarySetValue(query, kSecReturnData, kCFBooleanTrue);
        CFTypeRef result = nullptr;
        status = SecItemCopyMatching(query, &result);
        if (status == errSecSuccess) {
            auto secret = static_cast<CFDataRef>(result);
            data = QByteArray(reinterpret_cast<char const*>(CFDataGetBytePtr(secret)), CFDataGetLength(secret));
            CFRelease(secret);
        }
    }
    CFRelease(query);
    return status == errSecSuccess;
#elif defined(GRIBBLE_HAS_LIBSECRET)
    auto* schema = secret_schema_new("org.gribble.OpenClank", SECRET_SCHEMA_NONE, "binding", SECRET_SCHEMA_ATTRIBUTE_STRING, nullptr);
    auto id = reference.toUtf8();
    bool ok = false;
    if (action == CredentialAction::Store) {
        ok = secret_password_store_sync(schema, SECRET_COLLECTION_DEFAULT, "Gribble Open Clank device", data.constData(), nullptr, nullptr, "binding", id.constData(), nullptr);
    } else if (action == CredentialAction::Forget) {
        ok = secret_password_clear_sync(schema, nullptr, nullptr, "binding", id.constData(), nullptr);
    } else if (auto* secret = secret_password_lookup_sync(schema, nullptr, nullptr, "binding", id.constData(), nullptr)) {
        data = secret;
        secret_password_free(secret);
        ok = true;
    }
    secret_schema_unref(schema);
    return ok;
#else
    Q_UNUSED(action);
    Q_UNUSED(data);
    return false;
#endif
}

static constexpr auto encoding = QByteArray::Base64UrlEncoding | QByteArray::OmitTrailingEquals;

PairingIdentity::~PairingIdentity()
{
    EVP_PKEY_free(m_key);
}

std::unique_ptr<PairingIdentity> PairingIdentity::generate()
{
    auto* key = EVP_PKEY_Q_keygen(nullptr, nullptr, "EC", "prime256v1");
    return std::unique_ptr<PairingIdentity>(key ? new PairingIdentity(key) : nullptr);
}

bool PairingIdentity::save(QString const& reference) const
{
    unsigned char* der = nullptr;
    auto size = i2d_PrivateKey(m_key, &der);
    if (size <= 0)
        return false;
    auto data = QByteArray::fromRawData(reinterpret_cast<char const*>(der), size).toBase64(encoding);
    OPENSSL_clear_free(der, size);
    bool ok = credential(CredentialAction::Store, reference, data);
    OPENSSL_cleanse(data.data(), data.size());
    return ok;
}

bool PairingIdentity::forget(QString const& reference)
{
    QByteArray empty;
    return credential(CredentialAction::Forget, reference, empty);
}

std::unique_ptr<PairingIdentity> PairingIdentity::load(QString const& reference)
{
    QByteArray data;
    if (!credential(CredentialAction::Read, reference, data))
        return {};
    auto der = QByteArray::fromBase64(data, encoding | QByteArray::AbortOnBase64DecodingErrors);
    OPENSSL_cleanse(data.data(), data.size());
    auto* bytes = reinterpret_cast<unsigned char const*>(der.constData());
    auto* key = d2i_AutoPrivateKey(nullptr, &bytes, der.size());
    OPENSSL_cleanse(der.data(), der.size());
    char group[80] {};
    if (!key || !EVP_PKEY_is_a(key, "EC") || EVP_PKEY_get_group_name(key, group, sizeof(group), nullptr) != 1 || QByteArray(group) != "prime256v1") {
        EVP_PKEY_free(key);
        return {};
    }
    return std::unique_ptr<PairingIdentity>(new PairingIdentity(key));
}

QByteArray PairingIdentity::public_key() const
{
    unsigned char* der = nullptr;
    int size = i2d_PUBKEY(m_key, &der);
    if (size <= 0)
        return {};
    auto result = QByteArray::fromRawData(reinterpret_cast<char const*>(der), size).toBase64(encoding);
    OPENSSL_free(der);
    return result;
}

QByteArray PairingIdentity::sign(QByteArray const& message) const
{
    std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> ctx(EVP_MD_CTX_new(), EVP_MD_CTX_free);
    size_t size = 0;
    if (!ctx || EVP_DigestSignInit(ctx.get(), nullptr, EVP_sha256(), nullptr, m_key) != 1
        || EVP_DigestSign(ctx.get(), nullptr, &size, reinterpret_cast<unsigned char const*>(message.constData()), message.size()) != 1)
        return {};
    QByteArray signature(size, Qt::Uninitialized);
    if (EVP_DigestSign(ctx.get(), reinterpret_cast<unsigned char*>(signature.data()), &size, reinterpret_cast<unsigned char const*>(message.constData()), message.size()) != 1)
        return {};
    signature.resize(size);
    return signature.toBase64(encoding);
}

QByteArray PairingIdentity::nonce()
{
    QByteArray bytes(16, Qt::Uninitialized);
    if (RAND_bytes(reinterpret_cast<unsigned char*>(bytes.data()), bytes.size()) != 1)
        return {};
    return bytes.toBase64(encoding);
}

QByteArray PairingIdentity::proof(QByteArray const& origin, QByteArray const& operation, QByteArray const& time, QByteArray const& nonce, QByteArray const& body)
{
    return "gribble-v1\nPOST\n" + origin + "\n/api/devices/v1/" + operation + '\n' + time + '\n' + nonce + '\n'
        + QCryptographicHash::hash(body, QCryptographicHash::Sha256).toHex();
}

}
