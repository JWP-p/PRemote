#include "crypto_win.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <bcrypt.h>

#include <algorithm>
#include <cstdio>
#include <cstring>

namespace premote {

namespace {

struct AlgCloser {
    BCRYPT_ALG_HANDLE h = nullptr;
    ~AlgCloser() { if (h) BCryptCloseAlgorithmProvider(h, 0); }
};

struct KeyCloser {
    BCRYPT_KEY_HANDLE h = nullptr;
    ~KeyCloser() { if (h) BCryptDestroyKey(h); }
};

struct HashCloser {
    BCRYPT_HASH_HANDLE h = nullptr;
    ~HashCloser() { if (h) BCryptDestroyHash(h); }
};

struct SecretCloser {
    BCRYPT_SECRET_HANDLE h = nullptr;
    ~SecretCloser() { if (h) BCryptDestroySecret(h); }
};

std::optional<Bytes> hkdf_expand_single(const Bytes& prk, std::string_view info) {
    Bytes msg = str_bytes(info);
    msg.push_back(0x01);
    return crypto::hmac_sha256(prk, msg);
}

} // namespace

// MARK: - EncryptedChannel (AES-256-GCM)

EncryptedChannel::EncryptedChannel(std::array<uint8_t, 32> write_key, std::array<uint8_t, 32> read_key)
    : write_key_(write_key), read_key_(read_key) {
    BCRYPT_ALG_HANDLE alg = nullptr;
    if (BCRYPT_SUCCESS(BCryptOpenAlgorithmProvider(&alg, BCRYPT_AES_ALGORITHM, nullptr, 0))) {
        const wchar_t mode[] = BCRYPT_CHAIN_MODE_GCM;
        if (BCRYPT_SUCCESS(BCryptSetProperty(alg, BCRYPT_CHAINING_MODE,
                                             reinterpret_cast<PUCHAR>(const_cast<wchar_t*>(mode)),
                                             sizeof(mode), 0))) {
            aes_alg_ = alg;
            BCRYPT_KEY_HANDLE wk = nullptr;
            BCRYPT_KEY_HANDLE rk = nullptr;
            if (BCRYPT_SUCCESS(BCryptGenerateSymmetricKey(alg, &wk, nullptr, 0,
                                                          write_key_.data(), 32, 0)) &&
                BCRYPT_SUCCESS(BCryptGenerateSymmetricKey(alg, &rk, nullptr, 0,
                                                          read_key_.data(), 32, 0))) {
                write_key_handle_ = wk;
                read_key_handle_ = rk;
            } else {
                if (wk) BCryptDestroyKey(wk);
                if (rk) BCryptDestroyKey(rk);
            }
        } else {
            BCryptCloseAlgorithmProvider(alg, 0);
        }
    }
}

EncryptedChannel::~EncryptedChannel() {
    if (write_key_handle_) BCryptDestroyKey(static_cast<BCRYPT_KEY_HANDLE>(write_key_handle_));
    if (read_key_handle_) BCryptDestroyKey(static_cast<BCRYPT_KEY_HANDLE>(read_key_handle_));
    if (aes_alg_) BCryptCloseAlgorithmProvider(static_cast<BCRYPT_ALG_HANDLE>(aes_alg_), 0);
    SecureZeroMemory(write_key_.data(), write_key_.size());
    SecureZeroMemory(read_key_.data(), read_key_.size());
}

std::optional<Bytes> EncryptedChannel::seal(const Bytes& plaintext) {
    if (!write_key_handle_ || sent_ == UINT64_MAX) return std::nullopt;
    uint64_t next_seq = sent_ + 1;
    uint8_t nonce[12] = {};
    for (int i = 0; i < 8; ++i) {
        nonce[4 + i] = static_cast<uint8_t>((next_seq >> (56 - i * 8)) & 0xFF);
    }

    uint8_t tag[16] = {};
    BCRYPT_AUTHENTICATED_CIPHER_MODE_INFO auth{};
    BCRYPT_INIT_AUTH_MODE_INFO(auth);
    auth.pbNonce = nonce;
    auth.cbNonce = sizeof(nonce);
    auth.pbTag = tag;
    auth.cbTag = sizeof(tag);

    Bytes out(8 + plaintext.size() + 16);
    std::memcpy(out.data(), nonce + 4, 8);
    ULONG cb_out = 0;
    NTSTATUS st = BCryptEncrypt(
        static_cast<BCRYPT_KEY_HANDLE>(write_key_handle_),
        const_cast<PUCHAR>(plaintext.data()),
        static_cast<ULONG>(plaintext.size()),
        &auth,
        nullptr, 0,
        out.data() + 8,
        static_cast<ULONG>(plaintext.size()),
        &cb_out,
        0);
    if (!BCRYPT_SUCCESS(st) || cb_out != plaintext.size()) return std::nullopt;
    std::memcpy(out.data() + 8 + plaintext.size(), tag, 16);
    sent_ = next_seq;
    return out;
}

std::optional<Bytes> EncryptedChannel::open(const Bytes& ciphertext) {
    if (!read_key_handle_ || ciphertext.size() < 25 || ciphertext.size() > 1048576 || received_ == UINT64_MAX) {
        return std::nullopt;
    }
    uint64_t seq = 0;
    for (int i = 0; i < 8; ++i) {
        seq = (seq << 8) | ciphertext[static_cast<size_t>(i)];
    }
    if (seq != received_ + 1) return std::nullopt;

    uint8_t nonce[12] = {};
    std::memcpy(nonce + 4, ciphertext.data(), 8);

    size_t ct_len = ciphertext.size() - 24;
    uint8_t tag[16];
    std::memcpy(tag, ciphertext.data() + 8 + ct_len, 16);

    BCRYPT_AUTHENTICATED_CIPHER_MODE_INFO auth{};
    BCRYPT_INIT_AUTH_MODE_INFO(auth);
    auth.pbNonce = nonce;
    auth.cbNonce = sizeof(nonce);
    auth.pbTag = tag;
    auth.cbTag = sizeof(tag);

    Bytes plain(ct_len);
    ULONG cb_out = 0;
    NTSTATUS st = BCryptDecrypt(
        static_cast<BCRYPT_KEY_HANDLE>(read_key_handle_),
        const_cast<PUCHAR>(ciphertext.data() + 8),
        static_cast<ULONG>(ct_len),
        &auth,
        nullptr, 0,
        plain.data(),
        static_cast<ULONG>(ct_len),
        &cb_out,
        0);
    if (!BCRYPT_SUCCESS(st) || cb_out != ct_len) return std::nullopt;
    received_ = seq;
    return plain;
}

// MARK: - CNG Crypto Helpers

namespace crypto {

std::optional<Bytes> random_bytes(size_t count) {
    Bytes out(count);
    if (count == 0) return out;
    if (!BCRYPT_SUCCESS(BCryptGenRandom(nullptr, out.data(), static_cast<ULONG>(count),
                                        BCRYPT_USE_SYSTEM_PREFERRED_RNG))) {
        return std::nullopt;
    }
    return out;
}

std::optional<Bytes> sha256(const Bytes& data) {
    AlgCloser alg;
    if (!BCRYPT_SUCCESS(BCryptOpenAlgorithmProvider(&alg.h, BCRYPT_SHA256_ALGORITHM, nullptr, 0))) {
        return std::nullopt;
    }
    HashCloser hash;
    if (!BCRYPT_SUCCESS(BCryptCreateHash(alg.h, &hash.h, nullptr, 0, nullptr, 0, 0))) {
        return std::nullopt;
    }
    if (!data.empty()) {
        if (!BCRYPT_SUCCESS(BCryptHashData(hash.h, const_cast<PUCHAR>(data.data()),
                                           static_cast<ULONG>(data.size()), 0))) {
            return std::nullopt;
        }
    }
    Bytes digest(32);
    if (!BCRYPT_SUCCESS(BCryptFinishHash(hash.h, digest.data(), 32, 0))) {
        return std::nullopt;
    }
    return digest;
}

std::optional<Bytes> hmac_sha256(const Bytes& key, const Bytes& data) {
    AlgCloser alg;
    if (!BCRYPT_SUCCESS(BCryptOpenAlgorithmProvider(&alg.h, BCRYPT_SHA256_ALGORITHM, nullptr,
                                                    BCRYPT_ALG_HANDLE_HMAC_FLAG))) {
        return std::nullopt;
    }
    HashCloser hash;
    if (!BCRYPT_SUCCESS(BCryptCreateHash(alg.h, &hash.h, nullptr, 0,
                                         const_cast<PUCHAR>(key.data()),
                                         static_cast<ULONG>(key.size()), 0))) {
        return std::nullopt;
    }
    if (!data.empty()) {
        if (!BCRYPT_SUCCESS(BCryptHashData(hash.h, const_cast<PUCHAR>(data.data()),
                                           static_cast<ULONG>(data.size()), 0))) {
            return std::nullopt;
        }
    }
    Bytes mac(32);
    if (!BCRYPT_SUCCESS(BCryptFinishHash(hash.h, mac.data(), 32, 0))) {
        return std::nullopt;
    }
    return mac;
}

bool constant_time_equal(const Bytes& a, const Bytes& b) {
    if (a.size() != b.size()) return false;
    uint8_t diff = 0;
    for (size_t i = 0; i < a.size(); ++i) diff |= (a[i] ^ b[i]);
    return diff == 0;
}

static std::optional<std::pair<Bytes, Bytes>> generate_p256_pair(LPCWSTR alg_id) {
    AlgCloser alg;
    if (!BCRYPT_SUCCESS(BCryptOpenAlgorithmProvider(&alg.h, alg_id, nullptr, 0))) return std::nullopt;
    KeyCloser key;
    if (!BCRYPT_SUCCESS(BCryptGenerateKeyPair(alg.h, &key.h, 256, 0))) return std::nullopt;
    if (!BCRYPT_SUCCESS(BCryptFinalizeKeyPair(key.h, 0))) return std::nullopt;

    ULONG cb = 0;
    if (!BCRYPT_SUCCESS(BCryptExportKey(key.h, nullptr, BCRYPT_ECCPRIVATE_BLOB, nullptr, 0, &cb, 0))) {
        return std::nullopt;
    }
    if (cb != sizeof(BCRYPT_ECCKEY_BLOB) + 96) return std::nullopt;
    Bytes priv(cb);
    if (!BCRYPT_SUCCESS(BCryptExportKey(key.h, nullptr, BCRYPT_ECCPRIVATE_BLOB, priv.data(), cb, &cb, 0))) {
        return std::nullopt;
    }
    Bytes pub(65);
    pub[0] = 0x04;
    std::memcpy(pub.data() + 1, priv.data() + sizeof(BCRYPT_ECCKEY_BLOB), 64);
    return std::make_pair(std::move(priv), std::move(pub));
}

std::optional<HostIdentity> generate_identity() {
    auto pair = generate_p256_pair(BCRYPT_ECDSA_P256_ALGORITHM);
    if (!pair) return std::nullopt;
    return HostIdentity{std::move(pair->first), std::move(pair->second)};
}

std::optional<HostIdentity> identity_from_private_blob(const Bytes& blob) {
    if (blob.size() != sizeof(BCRYPT_ECCKEY_BLOB) + 96) return std::nullopt;
    const auto* hdr = reinterpret_cast<const BCRYPT_ECCKEY_BLOB*>(blob.data());
    if (hdr->dwMagic != BCRYPT_ECDSA_PRIVATE_P256_MAGIC || hdr->cbKey != 32) return std::nullopt;
    // Validate importability with CNG
    AlgCloser alg;
    if (!BCRYPT_SUCCESS(BCryptOpenAlgorithmProvider(&alg.h, BCRYPT_ECDSA_P256_ALGORITHM, nullptr, 0))) {
        return std::nullopt;
    }
    KeyCloser key;
    if (!BCRYPT_SUCCESS(BCryptImportKeyPair(alg.h, nullptr, BCRYPT_ECCPRIVATE_BLOB, &key.h,
                                            const_cast<PUCHAR>(blob.data()), static_cast<ULONG>(blob.size()), 0))) {
        return std::nullopt;
    }
    Bytes pub(65);
    pub[0] = 0x04;
    std::memcpy(pub.data() + 1, blob.data() + sizeof(BCRYPT_ECCKEY_BLOB), 64);
    return HostIdentity{blob, std::move(pub)};
}

std::optional<EphemeralKeyPair> generate_ephemeral() {
    auto pair = generate_p256_pair(BCRYPT_ECDH_P256_ALGORITHM);
    if (!pair) return std::nullopt;
    return EphemeralKeyPair{std::move(pair->first), std::move(pair->second)};
}

std::optional<Bytes> ecdsa_sign_der(const HostIdentity& id, const Bytes& message) {
    if (!id.valid()) return std::nullopt;
    auto digest = sha256(message);
    if (!digest) return std::nullopt;

    AlgCloser alg;
    if (!BCRYPT_SUCCESS(BCryptOpenAlgorithmProvider(&alg.h, BCRYPT_ECDSA_P256_ALGORITHM, nullptr, 0))) {
        return std::nullopt;
    }
    KeyCloser key;
    if (!BCRYPT_SUCCESS(BCryptImportKeyPair(alg.h, nullptr, BCRYPT_ECCPRIVATE_BLOB, &key.h,
                                            const_cast<PUCHAR>(id.private_blob.data()),
                                            static_cast<ULONG>(id.private_blob.size()), 0))) {
        return std::nullopt;
    }
    uint8_t raw64[64] = {};
    ULONG cb = 0;
    if (!BCRYPT_SUCCESS(BCryptSignHash(key.h, nullptr, digest->data(), 32, raw64, 64, &cb, 0)) || cb != 64) {
        return std::nullopt;
    }
    return p1363_to_der(raw64);
}

bool ecdsa_verify_der(const Bytes& pub_x963, const Bytes& message, const Bytes& der_sig) {
    if (pub_x963.size() != 65 || pub_x963[0] != 0x04) return false;
    auto raw = der_to_p1363(der_sig);
    if (!raw) return false;
    auto digest = sha256(message);
    if (!digest) return false;

    Bytes pub_blob(sizeof(BCRYPT_ECCKEY_BLOB) + 64);
    auto* hdr = reinterpret_cast<BCRYPT_ECCKEY_BLOB*>(pub_blob.data());
    hdr->dwMagic = BCRYPT_ECDSA_PUBLIC_P256_MAGIC;
    hdr->cbKey = 32;
    std::memcpy(pub_blob.data() + sizeof(BCRYPT_ECCKEY_BLOB), pub_x963.data() + 1, 64);

    AlgCloser alg;
    if (!BCRYPT_SUCCESS(BCryptOpenAlgorithmProvider(&alg.h, BCRYPT_ECDSA_P256_ALGORITHM, nullptr, 0))) {
        return false;
    }
    KeyCloser key;
    if (!BCRYPT_SUCCESS(BCryptImportKeyPair(alg.h, nullptr, BCRYPT_ECCPUBLIC_BLOB, &key.h,
                                            pub_blob.data(), static_cast<ULONG>(pub_blob.size()), 0))) {
        return false;
    }
    return BCRYPT_SUCCESS(BCryptVerifySignature(key.h, nullptr, digest->data(), 32,
                                                raw->data(), 64, 0));
}

std::optional<WireHello> build_host_hello(const HostIdentity& id,
                                          const EphemeralKeyPair& eph,
                                          const std::string& group) {
    auto nonce_bytes = random_bytes(32);
    if (!nonce_bytes) return std::nullopt;
    WireHello h;
    h.op = "hello";
    h.id = id.public_b64();
    h.ephemeral = b64_encode(eph.public_x963);
    h.nonce = b64_encode(*nonce_bytes);
    Bytes transcript = hello_canonical("mac", group, h.id, h.ephemeral, h.nonce, "");
    auto sig = ecdsa_sign_der(id, transcript);
    if (!sig) return std::nullopt;
    h.signature = b64_encode(*sig);
    return h;
}

std::optional<Bytes> validate_phone_hello(const WireHello& phone,
                                          const std::string& group,
                                          const std::string& host_nonce,
                                          const std::optional<Bytes>& known_phone,
                                          const std::optional<Bytes>& invite_secret) {
    if (phone.op != "hello") return std::nullopt;
    auto pub = b64_decode_strict(phone.id, 65);
    auto nonce = b64_decode_strict(phone.nonce, 32);
    auto eph = b64_decode_strict(phone.ephemeral, 65);
    auto sig = b64_decode_strict(phone.signature);
    if (!pub || !nonce || !eph || !sig) return std::nullopt;
    if ((*pub)[0] != 0x04 || (*eph)[0] != 0x04) return std::nullopt;

    if (known_phone && !constant_time_equal(*known_phone, *pub)) {
        return std::nullopt;
    }

    Bytes transcript = hello_canonical("phone", group, phone.id, phone.ephemeral, phone.nonce, host_nonce);
    if (!ecdsa_verify_der(*pub, transcript, *sig)) {
        return std::nullopt;
    }

    if (!known_phone) {
        if (!phone.proof || !invite_secret) return std::nullopt;
        auto proof_bytes = b64_decode_strict(*phone.proof, 32);
        if (!proof_bytes) return std::nullopt;
        auto expected = hmac_sha256(*invite_secret, transcript);
        if (!expected || !constant_time_equal(*proof_bytes, *expected)) {
            return std::nullopt;
        }
    }
    return *pub;
}

std::optional<DerivedSession> derive_channel(const WireHello& host_hello,
                                             const WireHello& phone_hello,
                                             const std::string& group,
                                             const EphemeralKeyPair& host_eph) {
    auto peer_pub = b64_decode_strict(phone_hello.ephemeral, 65);
    if (!peer_pub || (*peer_pub)[0] != 0x04) return std::nullopt;

    Bytes peer_blob(sizeof(BCRYPT_ECCKEY_BLOB) + 64);
    auto* hdr = reinterpret_cast<BCRYPT_ECCKEY_BLOB*>(peer_blob.data());
    hdr->dwMagic = BCRYPT_ECDH_PUBLIC_P256_MAGIC;
    hdr->cbKey = 32;
    std::memcpy(peer_blob.data() + sizeof(BCRYPT_ECCKEY_BLOB), peer_pub->data() + 1, 64);

    AlgCloser alg;
    if (!BCRYPT_SUCCESS(BCryptOpenAlgorithmProvider(&alg.h, BCRYPT_ECDH_P256_ALGORITHM, nullptr, 0))) {
        return std::nullopt;
    }
    KeyCloser priv_key, pub_key;
    if (!BCRYPT_SUCCESS(BCryptImportKeyPair(alg.h, nullptr, BCRYPT_ECCPRIVATE_BLOB, &priv_key.h,
                                            const_cast<PUCHAR>(host_eph.private_blob.data()),
                                            static_cast<ULONG>(host_eph.private_blob.size()), 0))) {
        return std::nullopt;
    }
    if (!BCRYPT_SUCCESS(BCryptImportKeyPair(alg.h, nullptr, BCRYPT_ECCPUBLIC_BLOB, &pub_key.h,
                                            peer_blob.data(), static_cast<ULONG>(peer_blob.size()), 0))) {
        return std::nullopt;
    }

    SecretCloser secret;
    if (!BCRYPT_SUCCESS(BCryptSecretAgreement(priv_key.h, pub_key.h, &secret.h, 0))) {
        return std::nullopt;
    }

    Bytes shared_raw(32);
    ULONG cb = 0;
    if (!BCRYPT_SUCCESS(BCryptDeriveKey(secret.h, BCRYPT_KDF_RAW_SECRET, nullptr,
                                        shared_raw.data(), 32, &cb, 0)) || cb != 32) {
        return std::nullopt;
    }
    // CRITICAL Windows CNG quirk: BCRYPT_KDF_RAW_SECRET returns the ECDH X-coordinate
    // in LITTLE-ENDIAN order. Reverse to big-endian to match CryptoKit / Java ECDH.
    std::reverse(shared_raw.begin(), shared_raw.end());

    Bytes transcript = hello_canonical("mac", group, host_hello.id, host_hello.ephemeral, host_hello.nonce, "");
    Bytes phone_part = hello_canonical("phone", group, phone_hello.id, phone_hello.ephemeral,
                                       phone_hello.nonce, host_hello.nonce);
    transcript.insert(transcript.end(), phone_part.begin(), phone_part.end());

    auto salt = sha256(transcript);
    if (!salt) return std::nullopt;

    auto prk = hmac_sha256(*salt, shared_raw);
    SecureZeroMemory(shared_raw.data(), shared_raw.size());
    if (!prk) return std::nullopt;

    auto write_k = hkdf_expand_single(*prk, "PRemote/1/mac");
    auto read_k = hkdf_expand_single(*prk, "PRemote/1/phone");
    SecureZeroMemory(prk->data(), prk->size());
    if (!write_k || !read_k || write_k->size() != 32 || read_k->size() != 32) return std::nullopt;

    std::array<uint8_t, 32> wk{}, rk{};
    std::memcpy(wk.data(), write_k->data(), 32);
    std::memcpy(rk.data(), read_k->data(), 32);

    DerivedSession out;
    out.channel = std::make_unique<EncryptedChannel>(wk, rk);
    out.confirmation_code = pairing_code_from_salt(*salt);
    return out;
}

std::optional<std::string> build_invitation(const TailnetProfile& profile,
                                            const std::string& endpoint,
                                            const HostIdentity& id,
                                            const Bytes& secret32,
                                            int64_t expires_unix,
                                            const std::string& enrollment_key) {
    if (!profile.valid() || !valid_tailnet_target(endpoint) || !valid_enrollment_key(enrollment_key) ||
        !id.valid() || secret32.size() != 32) return std::nullopt;

    Json j = Json::object();
    j["url"] = endpoint;
    j["group"] = profile.group;
    j["phoneToken"] = profile.phone_token;
    j["macIdentity"] = id.public_b64();
    j["secret"] = b64_encode(secret32);
    j["expires"] = expires_unix;
    if (!enrollment_key.empty()) j["enrollmentKey"] = enrollment_key;

    constexpr std::string_view prefix = "PRemote2:";
    auto payload = j.dump();
    auto signature = ecdsa_sign_der(id, str_bytes(std::string(prefix) + payload));
    if (!signature) return std::nullopt;
    return std::string(prefix) + b64_encode(payload) + "." + b64_encode(*signature);
}

std::string random_uuid_upper() {
    auto b = random_bytes(16);
    if (!b) return "00000000-0000-4000-8000-000000000000";
    (*b)[6] = static_cast<uint8_t>(((*b)[6] & 0x0F) | 0x40);
    (*b)[8] = static_cast<uint8_t>(((*b)[8] & 0x3F) | 0x80);
    char buf[40];
    std::snprintf(buf, sizeof(buf),
                  "%02X%02X%02X%02X-%02X%02X-%02X%02X-%02X%02X-%02X%02X%02X%02X%02X%02X",
                  (*b)[0], (*b)[1], (*b)[2], (*b)[3],
                  (*b)[4], (*b)[5], (*b)[6], (*b)[7],
                  (*b)[8], (*b)[9], (*b)[10], (*b)[11],
                  (*b)[12], (*b)[13], (*b)[14], (*b)[15]);
    return buf;
}

} // namespace crypto
} // namespace premote
