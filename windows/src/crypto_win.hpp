#pragma once

#include "wire_format.hpp"

#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>

namespace premote {

struct HostIdentity {
    Bytes private_blob; // 104-byte Windows CNG BCRYPT_ECCPRIVATE_BLOB (P-256)
    Bytes public_x963;  // 65-byte uncompressed 0x04 || X(32) || Y(32)

    bool valid() const { return private_blob.size() == 104 && public_x963.size() == 65 && public_x963[0] == 0x04; }
    std::string public_b64() const { return b64_encode(public_x963); }
};

struct EphemeralKeyPair {
    Bytes private_blob; // 104-byte Windows CNG BCRYPT_ECCPRIVATE_BLOB (ECDH P-256)
    Bytes public_x963;  // 65-byte uncompressed
};

struct WireHello {
    std::string op = "hello";
    std::string id;
    std::string ephemeral;
    std::string nonce;
    std::string signature;
    std::optional<std::string> proof;

    Json to_json() const {
        Json j = Json::object();
        j["op"] = op;
        j["id"] = id;
        j["ephemeral"] = ephemeral;
        j["nonce"] = nonce;
        j["signature"] = signature;
        if (proof) j["proof"] = *proof;
        return j;
    }

    static std::optional<WireHello> from_json(const Json& j) {
        auto op = j.get_string("op");
        auto id = j.get_string("id");
        auto eph = j.get_string("ephemeral");
        auto nonce = j.get_string("nonce");
        auto sig = j.get_string("signature");
        if (!op || !id || !eph || !nonce || !sig) return std::nullopt;
        WireHello h;
        h.op = *op;
        h.id = *id;
        h.ephemeral = *eph;
        h.nonce = *nonce;
        h.signature = *sig;
        h.proof = j.get_string("proof");
        return h;
    }
};

class EncryptedChannel {
public:
    EncryptedChannel(std::array<uint8_t, 32> write_key, std::array<uint8_t, 32> read_key);
    ~EncryptedChannel();

    EncryptedChannel(const EncryptedChannel&) = delete;
    EncryptedChannel& operator=(const EncryptedChannel&) = delete;

    std::optional<Bytes> seal(const Bytes& plaintext);
    std::optional<Bytes> open(const Bytes& ciphertext);

private:
    std::array<uint8_t, 32> write_key_{};
    std::array<uint8_t, 32> read_key_{};
    uint64_t sent_ = 0;
    uint64_t received_ = 0;
    void* aes_alg_ = nullptr;
    void* write_key_handle_ = nullptr;
    void* read_key_handle_ = nullptr;
};

namespace crypto {

std::optional<Bytes> random_bytes(size_t count);
std::optional<Bytes> sha256(const Bytes& data);
std::optional<Bytes> hmac_sha256(const Bytes& key, const Bytes& data);
bool constant_time_equal(const Bytes& a, const Bytes& b);

std::optional<HostIdentity> generate_identity();
std::optional<HostIdentity> identity_from_private_blob(const Bytes& blob);
std::optional<EphemeralKeyPair> generate_ephemeral();

std::optional<Bytes> ecdsa_sign_der(const HostIdentity& id, const Bytes& message);
bool ecdsa_verify_der(const Bytes& pub_x963, const Bytes& message, const Bytes& der_sig);

// Builds signed PRemote/1 host hello message
std::optional<WireHello> build_host_hello(const HostIdentity& id,
                                          const EphemeralKeyPair& eph,
                                          const std::string& group);

// Validates phone hello signature + optional pairing HMAC proof. Returns 65B phone X9.63 public key.
std::optional<Bytes> validate_phone_hello(const WireHello& phone,
                                          const std::string& group,
                                          const std::string& host_nonce,
                                          const std::optional<Bytes>& known_phone,
                                          const std::optional<Bytes>& invite_secret);

struct DerivedSession {
    std::unique_ptr<EncryptedChannel> channel;
    std::string confirmation_code;
};

// Performs P-256 ECDH + HKDF-SHA256 ("PRemote/1/mac" / "PRemote/1/phone") and returns Channel + 6-digit code
std::optional<DerivedSession> derive_channel(const WireHello& host_hello,
                                             const WireHello& phone_hello,
                                             const std::string& group,
                                             const EphemeralKeyPair& host_eph);

// Signed invitation shared by the Mac and Windows hosts.
std::optional<std::string> build_invitation(const TailnetProfile& profile,
                                            const std::string& endpoint,
                                            const HostIdentity& id,
                                            const Bytes& secret32,
                                            int64_t expires_unix,
                                            const std::string& enrollment_key);

std::string random_uuid_upper();

} // namespace crypto
} // namespace premote
