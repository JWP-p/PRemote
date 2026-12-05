#include "../windows/src/json.hpp"
#include "../windows/src/qr.hpp"
#include "../windows/src/wire_format.hpp"
#ifdef _WIN32
#include "../windows/src/crypto_win.hpp"
#endif

#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

using namespace premote;

static void write_qr_bmp(const QrCode& qr, const std::string& path, int scale = 6, int quiet = 4) {
    int img_w = (qr.size + quiet * 2) * scale;
    int img_h = img_w;
    int row_stride = (img_w * 3 + 3) & ~3;
    uint32_t pix_size = static_cast<uint32_t>(row_stride * img_h);
    uint32_t file_size = 54 + pix_size;

    std::vector<uint8_t> bmp(file_size, 255);
    std::fill_n(bmp.begin(), 54, 0);
    bmp[0] = 'B'; bmp[1] = 'M';
    std::memcpy(bmp.data() + 2, &file_size, 4);
    uint32_t off = 54;
    std::memcpy(bmp.data() + 10, &off, 4);
    uint32_t dib = 40;
    std::memcpy(bmp.data() + 14, &dib, 4);
    int32_t w = img_w, h = -img_h; // top-down
    std::memcpy(bmp.data() + 18, &w, 4);
    std::memcpy(bmp.data() + 22, &h, 4);
    uint16_t planes = 1, bpp = 24;
    std::memcpy(bmp.data() + 26, &planes, 2);
    std::memcpy(bmp.data() + 28, &bpp, 2);
    std::memcpy(bmp.data() + 34, &pix_size, 4);

    for (int r = 0; r < qr.size; ++r) {
        for (int c = 0; c < qr.size; ++c) {
            if (!qr.get(c, r)) continue;
            for (int dy = 0; dy < scale; ++dy) {
                int py = (r + quiet) * scale + dy;
                for (int dx = 0; dx < scale; ++dx) {
                    int px = (c + quiet) * scale + dx;
                    size_t idx = 54 + static_cast<size_t>(py * row_stride + px * 3);
                    bmp[idx + 0] = 0;
                    bmp[idx + 1] = 0;
                    bmp[idx + 2] = 0;
                }
            }
        }
    }
    std::ofstream ofs(path, std::ios::binary);
    ofs.write(reinterpret_cast<const char*>(bmp.data()), static_cast<std::streamsize>(bmp.size()));
}

static uint16_t rd_u16(const Bytes& b, size_t off) {
    return static_cast<uint16_t>((static_cast<uint16_t>(b[off]) << 8) | b[off + 1]);
}
static uint32_t rd_u32(const Bytes& b, size_t off) {
    return (static_cast<uint32_t>(b[off]) << 24) | (static_cast<uint32_t>(b[off + 1]) << 16) |
           (static_cast<uint32_t>(b[off + 2]) << 8) | b[off + 3];
}
static uint64_t rd_u64(const Bytes& b, size_t off) {
    uint64_t v = 0;
    for (int i = 0; i < 8; ++i) v = (v << 8) | b[off + static_cast<size_t>(i)];
    return v;
}

int main(int argc, char** argv) {
    // Captured output must rotate with the HWND while retaining H.264 alignment.
    {
        auto portrait = WindowVideoGeometry::dimensions(480, 1000);
        auto landscape = WindowVideoGeometry::dimensions(1000, 480);
        assert(portrait.first == landscape.second && portrait.second == landscape.first);
        assert(portrait.first % 2 == 0 && portrait.second % 2 == 0);
        assert(portrait.second <= 854 && landscape.first <= 854);
        assert(std::fabs((double(portrait.first) / portrait.second) / 0.48 - 1) < 0.01);
        assert(WindowVideoGeometry::dimensions(0, 100).first == 4);
    }
    // 1. JSON roundtrip + UTF-8 + strict error rejection
    {
        Json obj = Json::object();
        obj["op"] = "pair-check";
        obj["text"] = "核对 6 位配对码 \"PRemote\"\nOK";
        obj["index"] = static_cast<uint64_t>(42);
        obj["flag"] = true;
        std::string dumped = obj.dump();
        auto parsed = Json::parse(dumped);
        assert(parsed.has_value());
        assert(parsed->get_string("op") == "pair-check");
        assert(parsed->get_string("text") == "核对 6 位配对码 \"PRemote\"\nOK");
        assert(parsed->get_uint64("index") == 42);
        assert(parsed->get_bool("flag") == true);
        assert(!Json::parse("{bad}").has_value());
        assert(!Json::parse("[1,2,]").has_value());
        assert(!Json::parse("\"unterminated").has_value());
    }

    // 2. Strict Base64
    {
        Bytes sample = {0x00, 0x04, 0x7F, 0x80, 0xFE, 0xFF, 0x42};
        std::string enc = b64_encode(sample);
        auto dec = b64_decode_strict(enc, sample.size());
        assert(dec.has_value() && *dec == sample);
        assert(!b64_decode_strict(enc, sample.size() + 1).has_value());
        // Non-canonical trailing bits must be rejected
        assert(!b64_decode_strict("AB==").has_value());
        assert(b64_decode_strict("AA==").has_value());
    }

    // 3. Private-network pairing fields
    const std::string endpoint = "premote-tailnet:" + std::string(64, 'a') + "@[fd7a:115c:a1e0::1]:47653";
    TailnetProfile profile{"11111111-2222-4333-8444-555555555555", b64_encode(Bytes(32, 42))};
    assert(profile.valid() && valid_tailnet_target(endpoint));
    assert(!valid_tailnet_target("wss://example.invalid"));
    assert(!valid_tailnet_target("premote-tailnet:" + std::string(64, 'a') + "@[2001:db8::1]:47653"));
    assert(!valid_tailnet_target(endpoint + "/"));
    assert(!valid_enrollment_key("tskey-api-synthetic-key"));
    auto key = "tskey-auth-" + std::string(220, 'x');
    assert(valid_enrollment_key(key));
    // 4. Transcript & 6-digit code formatting
    {
        Bytes h = hello_canonical("mac", "g1", "id1", "eph1", "n1", "");
        assert(std::string(h.begin(), h.end()) == "PRemote/1/mac/g1/id1/eph1/n1/");
        Bytes salt = {0x00, 0x04, 0x87, 0xD8}; // 296920
        assert(pairing_code_from_salt(salt) == "296920");
    }

    // 5. ECDSA P-256 P1363 <-> DER conversion edge cases
    {
        // Case A: high bits set in both R and S (must add 0x00 sign padding)
        uint8_t raw_hi[64];
        std::memset(raw_hi, 0xAA, 64);
        Bytes der_hi = p1363_to_der(raw_hi);
        assert(der_hi.size() == 72);
        assert(der_hi[0] == 0x30 && der_hi[1] == 70);
        assert(der_hi[2] == 0x02 && der_hi[3] == 33 && der_hi[4] == 0x00);
        auto back_hi = der_to_p1363(der_hi);
        assert(back_hi && std::memcmp(back_hi->data(), raw_hi, 64) == 0);

        // Case B: leading zeros in R and S (must strip and restore to 32 bytes)
        uint8_t raw_lo[64] = {};
        raw_lo[30] = 0x12; raw_lo[31] = 0x34;
        raw_lo[61] = 0x80; raw_lo[62] = 0x01; raw_lo[63] = 0x02;
        Bytes der_lo = p1363_to_der(raw_lo);
        assert(der_lo[2] == 0x02 && der_lo[3] == 2 && der_lo[4] == 0x12 && der_lo[5] == 0x34);
        assert(der_lo[6] == 0x02 && der_lo[7] == 4 && der_lo[8] == 0x00 && der_lo[9] == 0x80);
        auto back_lo = der_to_p1363(der_lo);
        assert(back_lo && std::memcmp(back_lo->data(), raw_lo, 64) == 0);

        // Case C: reject non-minimal leading zero & negative integer
        Bytes bad_der = {0x30, 0x06, 0x02, 0x02, 0x00, 0x12, 0x02, 0x01, 0x01};
        assert(!der_to_p1363(bad_der).has_value());
        Bytes neg_der = {0x30, 0x05, 0x02, 0x01, 0x80, 0x02, 0x01, 0x01};
        assert(!der_to_p1363(neg_der).has_value());
    }

    // 6. Annex-B -> PRemote/1 AVCC Video Packetizer
    {
        VideoPacketizer vp;
        Bytes annex_key = {
            0x00, 0x00, 0x00, 0x01, 0x67, 0x42, 0x00, 0x1E, // SPS (type 7, 4B)
            0x00, 0x00, 0x01,       0x68, 0xCE, 0x3C,       // PPS (type 8, 3B)
            0x00, 0x00, 0x00, 0x01, 0x09, 0x10,             // AUD (type 9, skipped)
            0x00, 0x00, 0x00, 0x01, 0x65, 0x88, 0x84, 0x21, 0x99 // IDR (type 5, 5B)
        };
        auto p1 = vp.pack_annex_b(1, 480, 854, VideoRegion{0.0f, 0.0f, 1.0f, 1.0f},
                                  annex_key.data(), annex_key.size(), false);
        assert(p1.has_value());
        assert(p1->is_keyframe);
        const Bytes& b = p1->bytes;
        assert(b[0] == 0x01);
        assert(rd_u64(b, 1) == 1);
        assert(rd_u16(b, 9) == 480);
        assert(rd_u16(b, 11) == 854);
        assert(b[29] == 2); // 2 param sets (SPS + PPS)
        assert(rd_u16(b, 30) == 4 && b[32] == 0x67);
        assert(rd_u16(b, 36) == 3 && b[38] == 0x68);
        // AVCC slice starts at offset 41: 4B length (5) + 5B IDR
        assert(rd_u32(b, 41) == 5 && b[45] == 0x65 && b.size() == 50);

        // P-frame should carry paramCount = 0
        Bytes annex_p = {0x00, 0x00, 0x00, 0x01, 0x41, 0x9A, 0x01};
        auto p2 = vp.pack_annex_b(2, 480, 854, VideoRegion{0.0f, 0.0f, 1.0f, 1.0f},
                                  annex_p.data(), annex_p.size(), false);
        assert(p2.has_value() && !p2->is_keyframe);
        assert(p2->bytes[29] == 0);
        assert(rd_u32(p2->bytes, 30) == 3 && p2->bytes[34] == 0x41);

        // Second IDR without inline SPS/PPS must reattach cached SPS/PPS
        Bytes annex_idr2 = {0x00, 0x00, 0x00, 0x01, 0x65, 0xAA, 0xBB};
        auto p3 = vp.pack_annex_b(3, 480, 854, VideoRegion{0.0f, 0.0f, 1.0f, 1.0f},
                                  annex_idr2.data(), annex_idr2.size(), false);
        assert(p3.has_value() && p3->is_keyframe && p3->bytes[29] == 2);
    }

    // 7. WindowRecoveryPolicy (exact mirror of macOS build 7 WindowRecoveryCheck.swift)
    {
        RectF preview{20, 200, 55, 140};
        RectF phone{350, 33, 480, 980};
        assert(!WindowRecoveryPolicy::can_capture(preview));
        assert(WindowRecoveryPolicy::can_capture(phone));

        assert(!WindowRecoveryPolicy::new_window_allowed(true, false, false));
        assert(!WindowRecoveryPolicy::new_window_allowed(false, true, false));
        assert(!WindowRecoveryPolicy::new_window_allowed(false, false, true));
        assert(!WindowRecoveryPolicy::new_window_allowed(false, std::nullopt, false));
        assert(WindowRecoveryPolicy::new_window_allowed(false, false, false));

        WindowMarker m;
        m.hwnd_id = 731; m.pid = 26; m.creation_time_100ns = 123456789;
        auto m2 = WindowMarker::from_json(*Json::parse(m.to_json().dump()));
        assert(m2 && m2->hwnd_id == 731 && m2->pid == 26 && !m2->phone_size && !m2->desktop);

        std::string legacy = R"({"id":41,"process":26,"launched":0,"phoneSize":[480,980],"desktop":[[350,33],[1294,970]]})";
        auto old = WindowMarker::from_json(*Json::parse(legacy));
        assert(old && old->hwnd_id == 41 && old->phone_size->first == 480 && old->desktop->w == 1294);

        RectF target = WindowRecoveryPolicy::compute_target_rect({0, 0, 1920, 1040}, {100, 100, 1200, 800}, 1179, 2556, false, 1.0);
        assert(target.w >= 240 && target.h >= 180 && target.h <= 1032 && target.w < target.h);
    }

    // 8. QR Code generation with a signed invitation that includes enrollment (valid NIST P-256 generator point G)
    {
        Bytes tok_bytes(32, 0x2A);
        Bytes sec_bytes(32, 0x5C);
        // Official NIST P-256 generator point G (0x04 || Gx || Gy)
        Bytes p256_g = {
            0x04,
            0x6B, 0x17, 0xD1, 0xF2, 0xE1, 0x2C, 0x42, 0x47,
            0xF8, 0xBC, 0xE6, 0xE5, 0x63, 0xA4, 0x40, 0xF2,
            0x77, 0x03, 0x7D, 0x81, 0x2D, 0xEB, 0x33, 0xA0,
            0xF4, 0xA1, 0x39, 0x45, 0xD8, 0x98, 0xC2, 0x96,
            0x4F, 0xE3, 0x42, 0xE2, 0xFE, 0x1A, 0x7F, 0x9B,
            0x8E, 0xE7, 0xEB, 0x4A, 0x7C, 0x0F, 0x9E, 0x16,
            0x2B, 0xCE, 0x33, 0x57, 0x6B, 0x31, 0x5E, 0xCE,
            0xCB, 0xB6, 0x40, 0x68, 0x37, 0xBF, 0x51, 0xF5
        };
        Json inv = Json::object();
        inv["url"] = endpoint;
        inv["group"] = "11111111-2222-4333-8444-555555555555";
        inv["phoneToken"] = b64_encode(tok_bytes);
        inv["macIdentity"] = b64_encode(p256_g);
        inv["secret"] = b64_encode(sec_bytes);
        inv["expires"] = static_cast<int64_t>(1893456000);
        inv["enrollmentKey"] = key;
        std::string invitation;
#ifdef _WIN32
        const auto identity = crypto::generate_identity();
        assert(identity.has_value());
        auto signed_invite = crypto::build_invitation(profile, endpoint, *identity, sec_bytes, 1893456000, key);
        assert(signed_invite.has_value());
        invitation = *signed_invite;
        auto dot = invitation.find('.');
        auto raw = b64_decode_strict(invitation.substr(9, dot - 9));
        auto der = b64_decode_strict(invitation.substr(dot + 1));
        assert(raw && der);
        auto submitted = str_bytes("PRemote2:");
        submitted.insert(submitted.end(), raw->begin(), raw->end());
        assert(crypto::ecdsa_verify_der(identity->public_x963, submitted, *der));

        auto eph = crypto::generate_ephemeral();
        auto phone_id = crypto::generate_identity();
        auto phone_eph = crypto::generate_ephemeral();
        assert(eph && phone_id && phone_eph);
        auto hello = crypto::build_host_hello(*identity, *eph, profile.group);
        assert(hello);
        WireHello phone;
        phone.id = phone_id->public_b64();
        phone.ephemeral = b64_encode(phone_eph->public_x963);
        phone.nonce = b64_encode(Bytes(32, 7));
        auto transcript = hello_canonical("phone", profile.group, phone.id, phone.ephemeral, phone.nonce, hello->nonce);
        auto signature = crypto::ecdsa_sign_der(*phone_id, transcript);
        auto proof = crypto::hmac_sha256(sec_bytes, transcript);
        assert(signature && proof);
        phone.signature = b64_encode(*signature);
        phone.proof = b64_encode(*proof);
        assert(crypto::validate_phone_hello(phone, profile.group, hello->nonce, std::nullopt, sec_bytes));
        assert(!crypto::validate_phone_hello(phone, profile.group, hello->nonce, std::nullopt, tok_bytes));
        auto session = crypto::derive_channel(*hello, phone, profile.group, *eph);
        assert(session && session->channel && session->confirmation_code.size() == 6);
#else
        auto sample_signature = p1363_to_der(std::vector<uint8_t>(64, 0xAA).data());
        invitation = "PRemote2:" + b64_encode(inv.dump()) + "." + b64_encode(sample_signature);
#endif
        auto qr = QrCode::encode_text(invitation);
        assert(qr.has_value() && qr->size >= 65);
        if (argc == 3) {
            write_qr_bmp(*qr, argv[1]);
            std::ofstream text(argv[2]);
            text << invitation;
            assert(text.good());
        }
        std::cout << "Windows protocol, video framing, window recovery and pairing QR passed.\n";
    }
    return 0;
}
