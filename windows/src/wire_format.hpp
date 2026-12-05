#pragma once

#include "json.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace premote {

using Bytes = std::vector<uint8_t>;

// MARK: - Strict Canonical Base64 (matches Security.swift & relay.mjs)

inline std::string b64_encode(const uint8_t* data, size_t len) {
    static constexpr char kTable[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve(((len + 2) / 3) * 4);
    for (size_t i = 0; i < len; i += 3) {
        uint32_t v = static_cast<uint32_t>(data[i]) << 16;
        if (i + 1 < len) v |= static_cast<uint32_t>(data[i + 1]) << 8;
        if (i + 2 < len) v |= static_cast<uint32_t>(data[i + 2]);
        out.push_back(kTable[(v >> 18) & 0x3F]);
        out.push_back(kTable[(v >> 12) & 0x3F]);
        out.push_back(i + 1 < len ? kTable[(v >> 6) & 0x3F] : '=');
        out.push_back(i + 2 < len ? kTable[v & 0x3F] : '=');
    }
    return out;
}

inline std::string b64_encode(const Bytes& data) {
    return b64_encode(data.data(), data.size());
}

inline std::string b64_encode(std::string_view s) {
    return b64_encode(reinterpret_cast<const uint8_t*>(s.data()), s.size());
}

inline std::optional<Bytes> b64_decode_strict(std::string_view input, std::optional<size_t> expected_len = std::nullopt) {
    if (input.size() % 4 != 0) return std::nullopt;
    auto val = [](unsigned char c) -> int {
        if (c >= 'A' && c <= 'Z') return c - 'A';
        if (c >= 'a' && c <= 'z') return c - 'a' + 26;
        if (c >= '0' && c <= '9') return c - '0' + 52;
        if (c == '+') return 62;
        if (c == '/') return 63;
        return -1;
    };
    Bytes out;
    out.reserve((input.size() / 4) * 3);
    for (size_t i = 0; i < input.size(); i += 4) {
        int a = val(static_cast<unsigned char>(input[i]));
        int b = val(static_cast<unsigned char>(input[i + 1]));
        if (a < 0 || b < 0) return std::nullopt;
        bool pad2 = input[i + 2] == '=';
        bool pad3 = input[i + 3] == '=';
        if (pad2 && !pad3) return std::nullopt;
        if ((pad2 || pad3) && (i + 4 != input.size())) return std::nullopt;
        int c = pad2 ? 0 : val(static_cast<unsigned char>(input[i + 2]));
        int d = pad3 ? 0 : val(static_cast<unsigned char>(input[i + 3]));
        if (c < 0 || d < 0) return std::nullopt;
        uint32_t triple = (static_cast<uint32_t>(a) << 18) |
                          (static_cast<uint32_t>(b) << 12) |
                          (static_cast<uint32_t>(c) << 6) |
                          static_cast<uint32_t>(d);
        out.push_back(static_cast<uint8_t>((triple >> 16) & 0xFF));
        if (!pad2) out.push_back(static_cast<uint8_t>((triple >> 8) & 0xFF));
        if (!pad3) out.push_back(static_cast<uint8_t>(triple & 0xFF));
    }
    if (b64_encode(out) != input) return std::nullopt;
    if (expected_len && out.size() != *expected_len) return std::nullopt;
    return out;
}

struct TailnetProfile {
    std::string group;
    std::string phone_token;

    bool valid() const {
        if (group.size() != 36 || !b64_decode_strict(phone_token, 32)) return false;
        for (size_t i = 0; i < group.size(); ++i) {
            if (i == 8 || i == 13 || i == 18 || i == 23) {
                if (group[i] != '-') return false;
            } else if (std::string_view("0123456789abcdef").find(group[i]) == std::string_view::npos) {
                return false;
            }
        }
        return true;
    }
};

inline bool valid_tailnet_target(std::string_view endpoint) {
    constexpr std::string_view prefix = "premote-tailnet:";
    constexpr std::string_view address_prefix = "@[fd7a:115c:a1e0:";
    if (!endpoint.starts_with(prefix) || !endpoint.ends_with("]:47653")) return false;
    auto tail = endpoint.substr(prefix.size());
    if (tail.size() < 64 + address_prefix.size() + 7 ||
        tail.substr(0, 64).find_first_not_of("0123456789abcdef") != std::string_view::npos ||
        !tail.substr(64).starts_with(address_prefix)) return false;
    auto address = tail.substr(66, tail.size() - 66 - 7);
    return address.size() <= 39 && address.find_first_not_of("0123456789abcdef:") == std::string_view::npos;
}

inline bool valid_enrollment_key(std::string_view key) {
    if (key.empty()) return true;
    constexpr std::string_view prefix = "tskey-auth-";
    if (!key.starts_with(prefix)) return false;
    key.remove_prefix(prefix.size());
    return key.size() >= 12 && key.size() <= 220 &&
           key.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_-") == std::string_view::npos;
}

// MARK: - Signed handshake transcripts

inline Bytes str_bytes(std::string_view s) {
    return Bytes(reinterpret_cast<const uint8_t*>(s.data()),
                 reinterpret_cast<const uint8_t*>(s.data()) + s.size());
}

inline Bytes hello_canonical(std::string_view role, std::string_view group,
                             std::string_view id, std::string_view ephemeral,
                             std::string_view nonce, std::string_view challenge) {
    std::string s = "PRemote/1/";
    s += role; s += '/';
    s += group; s += '/';
    s += id; s += '/';
    s += ephemeral; s += '/';
    s += nonce; s += '/';
    s += challenge;
    return str_bytes(s);
}



inline std::string pairing_code_from_salt(const Bytes& salt32) {
    if (salt32.size() < 4) return "000000";
    uint32_t v = (static_cast<uint32_t>(salt32[0]) << 24) |
                 (static_cast<uint32_t>(salt32[1]) << 16) |
                 (static_cast<uint32_t>(salt32[2]) << 8) |
                 static_cast<uint32_t>(salt32[3]);
    char buf[16];
    std::snprintf(buf, sizeof(buf), "%06u", v % 1000000u);
    return buf;
}

// MARK: - ECDSA P-256 IEEE P1363 (64B R||S) <-> ASN.1 DER Conversion

inline Bytes p1363_to_der(const uint8_t raw64[64]) {
    auto encode_int = [](const uint8_t* p, size_t len) -> Bytes {
        size_t i = 0;
        while (i + 1 < len && p[i] == 0) ++i;
        bool pad_zero = (p[i] & 0x80) != 0;
        size_t body = (len - i) + (pad_zero ? 1 : 0);
        Bytes out;
        out.reserve(2 + body);
        out.push_back(0x02);
        out.push_back(static_cast<uint8_t>(body));
        if (pad_zero) out.push_back(0x00);
        out.insert(out.end(), p + i, p + len);
        return out;
    };
    Bytes r = encode_int(raw64, 32);
    Bytes s = encode_int(raw64 + 32, 32);
    Bytes der;
    der.reserve(2 + r.size() + s.size());
    der.push_back(0x30);
    der.push_back(static_cast<uint8_t>(r.size() + s.size()));
    der.insert(der.end(), r.begin(), r.end());
    der.insert(der.end(), s.begin(), s.end());
    return der;
}

inline std::optional<std::array<uint8_t, 64>> der_to_p1363(const Bytes& der) {
    if (der.size() < 8 || der[0] != 0x30) return std::nullopt;
    size_t seq_len = der[1];
    if (seq_len & 0x80) return std::nullopt; // P-256 DER signatures are always <= 72 bytes
    if (2 + seq_len != der.size()) return std::nullopt;

    size_t pos = 2;
    auto read_int = [&](uint8_t dst[32]) -> bool {
        if (pos + 2 > der.size() || der[pos] != 0x02) return false;
        size_t len = der[pos + 1];
        pos += 2;
        if (len == 0 || pos + len > der.size()) return false;
        // Reject negative integers or non-minimal padding
        if ((der[pos] & 0x80) != 0) return false;
        if (len > 1 && der[pos] == 0x00 && (der[pos + 1] & 0x80) == 0) return false;
        size_t start = pos;
        size_t n = len;
        if (n > 0 && der[start] == 0x00) {
            ++start;
            --n;
        }
        if (n > 32) return false;
        std::memset(dst, 0, 32);
        std::memcpy(dst + (32 - n), der.data() + start, n);
        pos += len;
        return true;
    };

    std::array<uint8_t, 64> out{};
    if (!read_int(out.data())) return std::nullopt;
    if (!read_int(out.data() + 32)) return std::nullopt;
    if (pos != der.size()) return std::nullopt;
    return out;
}

// MARK: - PRemote/1 Video Frame Packetizer (Annex-B -> AVCC + PRemote/1 binary header)

struct VideoRegion {
    float x = 0.0f;
    float y = 0.0f;
    float width = 1.0f;
    float height = 1.0f;

    bool differs(const VideoRegion& old) const {
        return std::fabs(x - old.x) > 0.002f || std::fabs(y - old.y) > 0.002f ||
               std::fabs(width - old.width) > 0.002f || std::fabs(height - old.height) > 0.002f;
    }
};

struct PackedPicture {
    uint64_t number = 0;
    uint16_t width = 0;
    uint16_t height = 0;
    VideoRegion region;
    bool is_keyframe = false;
    Bytes bytes; // Plaintext starting with 0x01
};

inline std::vector<std::pair<const uint8_t*, size_t>> split_annex_b_nalus(const uint8_t* data, size_t len) {
    std::vector<std::pair<const uint8_t*, size_t>> nalus;
    auto find_start = [&](size_t from) -> std::pair<size_t, size_t> {
        for (size_t i = from; i + 2 < len; ++i) {
            if (data[i] == 0 && data[i + 1] == 0) {
                if (data[i + 2] == 1) return {i, 3};
                if (i + 3 < len && data[i + 2] == 0 && data[i + 3] == 1) return {i, 4};
            }
        }
        return {len, 0};
    };

    auto [pos, sc_len] = find_start(0);
    while (pos < len) {
        size_t nalu_start = pos + sc_len;
        auto [next_pos, next_sc] = find_start(nalu_start);
        size_t nalu_end = next_pos;
        while (nalu_end > nalu_start && data[nalu_end - 1] == 0) {
            // Only strip trailing zero bytes that belong to a 4-byte start code boundary;
            // find_start already prefers 3-byte at i, so next_pos points at first 0 of 00 00 01 or 00 00 00 01.
            break;
        }
        if (nalu_end > nalu_start) {
            nalus.emplace_back(data + nalu_start, nalu_end - nalu_start);
        }
        pos = next_pos;
        sc_len = next_sc;
    }
    return nalus;
}

class VideoPacketizer {
public:
    Bytes cached_sps;
    Bytes cached_pps;

    std::optional<PackedPicture> pack_annex_b(uint64_t frame_num, uint16_t width, uint16_t height,
                                              VideoRegion region, const uint8_t* annex_b, size_t len,
                                              bool hint_keyframe = false) {
        auto nalus = split_annex_b_nalus(annex_b, len);
        if (nalus.empty()) return std::nullopt;

        bool has_idr = hint_keyframe;
        Bytes avcc;
        avcc.reserve(len + 32);

        for (const auto& [ptr, sz] : nalus) {
            if (sz == 0) continue;
            uint8_t nalu_type = ptr[0] & 0x1F;
            if (nalu_type == 7) {
                cached_sps.assign(ptr, ptr + sz);
                continue;
            }
            if (nalu_type == 8) {
                cached_pps.assign(ptr, ptr + sz);
                continue;
            }
            if (nalu_type == 9) {
                continue; // Skip AUD
            }
            if (nalu_type == 5) {
                has_idr = true;
            }
            uint32_t n = static_cast<uint32_t>(sz);
            avcc.push_back(static_cast<uint8_t>((n >> 24) & 0xFF));
            avcc.push_back(static_cast<uint8_t>((n >> 16) & 0xFF));
            avcc.push_back(static_cast<uint8_t>((n >> 8) & 0xFF));
            avcc.push_back(static_cast<uint8_t>(n & 0xFF));
            avcc.insert(avcc.end(), ptr, ptr + sz);
        }

        if (avcc.empty() || avcc.size() >= 950000) return std::nullopt;

        bool attach_params = has_idr && !cached_sps.empty() && !cached_pps.empty() &&
                             cached_sps.size() < 4096 && cached_pps.size() < 4096;
        if (has_idr && !attach_params) return std::nullopt;

        PackedPicture pic;
        pic.number = frame_num;
        pic.width = width;
        pic.height = height;
        pic.region = region;
        pic.is_keyframe = attach_params;

        auto put_u16 = [&](uint16_t v) {
            pic.bytes.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
            pic.bytes.push_back(static_cast<uint8_t>(v & 0xFF));
        };
        auto put_u32 = [&](uint32_t v) {
            pic.bytes.push_back(static_cast<uint8_t>((v >> 24) & 0xFF));
            pic.bytes.push_back(static_cast<uint8_t>((v >> 16) & 0xFF));
            pic.bytes.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
            pic.bytes.push_back(static_cast<uint8_t>(v & 0xFF));
        };
        auto put_u64 = [&](uint64_t v) {
            for (int shift = 56; shift >= 0; shift -= 8) {
                pic.bytes.push_back(static_cast<uint8_t>((v >> shift) & 0xFF));
            }
        };
        auto put_f32 = [&](float f) {
            uint32_t bits = 0;
            std::memcpy(&bits, &f, 4);
            put_u32(bits);
        };

        pic.bytes.reserve(32 + (attach_params ? cached_sps.size() + cached_pps.size() + 4 : 0) + avcc.size());
        pic.bytes.push_back(0x01); // Video record marker
        put_u64(frame_num);
        put_u16(width);
        put_u16(height);
        put_f32(region.x);
        put_f32(region.y);
        put_f32(region.width);
        put_f32(region.height);
        if (attach_params) {
            pic.bytes.push_back(2);
            put_u16(static_cast<uint16_t>(cached_sps.size()));
            pic.bytes.insert(pic.bytes.end(), cached_sps.begin(), cached_sps.end());
            put_u16(static_cast<uint16_t>(cached_pps.size()));
            pic.bytes.insert(pic.bytes.end(), cached_pps.begin(), cached_pps.end());
        } else {
            pic.bytes.push_back(0);
        }
        pic.bytes.insert(pic.bytes.end(), avcc.begin(), avcc.end());
        return pic;
    }
};

// Windows H.264 output follows the captured HWND's current aspect ratio.
// Keeping this independent of Win32 also lets protocol checks cover rotation.
struct WindowVideoGeometry {
    static std::pair<int, int> dimensions(double width, double height) {
        if (!std::isfinite(width) || !std::isfinite(height) || width < 1 || height < 1) return {4, 4};
        const bool portrait = height >= width;
        const double scale = std::min({2.0, (portrait ? 480.0 : 854.0) / width,
                                            (portrait ? 854.0 : 480.0) / height});
        return {std::max(4, static_cast<int>(width * scale) / 2 * 2),
                std::max(4, static_cast<int>(height * scale) / 2 * 2)};
    }
};

// MARK: - Window Recovery Policy (1:1 port of macOS build 7 WindowRecoveryCheck)

struct RectF {
    double x = 0;
    double y = 0;
    double w = 0;
    double h = 0;

    double mid_x() const { return x + w * 0.5; }
    double mid_y() const { return y + h * 0.5; }
    double max_x() const { return x + w; }
    double max_y() const { return y + h; }
    bool contains(double px, double py) const {
        return px >= x && px <= x + w && py >= y && py <= y + h;
    }
};

struct WindowMarker {
    uint64_t hwnd_id = 0;
    uint32_t pid = 0;
    uint64_t creation_time_100ns = 0;
    std::optional<std::pair<double, double>> phone_size;
    std::optional<RectF> desktop;
    std::optional<std::string> title_hash_b64;

    Json to_json() const {
        Json j = Json::object();
        j["id"] = static_cast<double>(hwnd_id);
        j["process"] = static_cast<double>(pid);
        j["launched"] = static_cast<double>(creation_time_100ns);
        if (phone_size) {
            Json a = Json::array();
            a.push_back(phone_size->first);
            a.push_back(phone_size->second);
            j["phoneSize"] = std::move(a);
        }
        if (desktop) {
            Json origin = Json::array();
            origin.push_back(desktop->x);
            origin.push_back(desktop->y);
            Json size = Json::array();
            size.push_back(desktop->w);
            size.push_back(desktop->h);
            Json rect = Json::array();
            rect.push_back(std::move(origin));
            rect.push_back(std::move(size));
            j["desktop"] = std::move(rect);
        }
        if (title_hash_b64) {
            j["title"] = *title_hash_b64;
        }
        return j;
    }

    static std::optional<WindowMarker> from_json(const Json& j) {
        auto id = j.get_uint64("id");
        auto pid = j.get_uint64("process");
        auto launched = j.get_uint64("launched");
        if (!id || !pid || !launched) return std::nullopt;
        WindowMarker m;
        m.hwnd_id = *id;
        m.pid = static_cast<uint32_t>(*pid);
        m.creation_time_100ns = *launched;
        if (const Json* ps = j.get("phoneSize"); ps && ps->is_array() && ps->as_array().size() == 2) {
            m.phone_size = {ps->as_array()[0].as_double(), ps->as_array()[1].as_double()};
        }
        if (const Json* d = j.get("desktop"); d && d->is_array() && d->as_array().size() == 2) {
            const auto& o = d->as_array()[0];
            const auto& s = d->as_array()[1];
            if (o.is_array() && o.as_array().size() == 2 && s.is_array() && s.as_array().size() == 2) {
                m.desktop = RectF{o.as_array()[0].as_double(), o.as_array()[1].as_double(),
                                  s.as_array()[0].as_double(), s.as_array()[1].as_double()};
            }
        }
        if (auto t = j.get_string("title"); t && !t->empty()) {
            m.title_hash_b64 = *t;
        }
        return m;
    }
};

struct WindowRecoveryPolicy {
    static constexpr double kMinWidth = 240.0;
    static constexpr double kMinHeight = 180.0;

    static bool can_capture(const RectF& r) {
        return std::isfinite(r.w) && std::isfinite(r.h) && r.w >= kMinWidth && r.h >= kMinHeight;
    }

    static bool approximately(const RectF& a, const RectF& b, double tol = 7.0) {
        return std::fabs(a.x - b.x) <= tol && std::fabs(a.y - b.y) <= tol &&
               std::fabs(a.w - b.w) <= tol && std::fabs(a.h - b.h) <= tol;
    }

    // Mirrors macOS build 7 Desktop.newWindowAllowed:
    // Only allow creating a new Codex window if all 3 independent checks confirm absence.
    static bool new_window_allowed(bool capture_has_window, std::optional<bool> win32_has_window, bool uia_has_window) {
        return !capture_has_window && win32_has_window.has_value() && !(*win32_has_window) && !uia_has_window;
    }

    static RectF compute_target_rect(const RectF& area, const RectF& current,
                                     int phone_width, int phone_height, bool keyboard, double dpi_scale = 1.0) {
        double aspect = std::min(keyboard ? 3.0 : 1.25,
                                 std::max(0.25, static_cast<double>(phone_width) / static_cast<double>(phone_height)));
        double base_w = (keyboard ? 490.0 : 500.0) * dpi_scale;
        double target_h = std::min({area.h - 8.0 * dpi_scale,
                                    (area.w - 10.0 * dpi_scale) / aspect,
                                    base_w / aspect});
        double h = std::max(kMinHeight * dpi_scale, std::floor(target_h));
        double w = std::max(kMinWidth * dpi_scale, std::floor(h * aspect));
        double x = std::clamp(current.x, area.x, std::max(area.x, area.max_x() - w));
        double y = std::clamp(current.y, area.y, std::max(area.y, area.max_y() - h));
        return RectF{x, y, w, h};
    }
};

} // namespace premote
