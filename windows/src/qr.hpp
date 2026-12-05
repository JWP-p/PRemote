#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace premote {

// ISO/IEC 18004 Byte Mode, error correction level M. Includes enough
// capacity for signed invitations that carry a one-time enrollment key.
class QrCode {
public:
    int size = 0;
    std::vector<uint8_t> modules; // 1 = dark, 0 = light

    bool get(int x, int y) const {
        if (x < 0 || y < 0 || x >= size || y >= size) return false;
        return modules[static_cast<size_t>(y) * static_cast<size_t>(size) + static_cast<size_t>(x)] != 0;
    }

    static std::optional<QrCode> encode_text(const std::string& text) {
        // ISO/IEC 18004 Level M table:
        // { version, total_codewords, ec_per_block, num_blocks }
        struct VersionSpec {
            int version;
            int total_codewords;
            int ec_per_block;
            int num_blocks;
        };
        static constexpr VersionSpec kSpecs[] = {
            { 1,   26, 10,  1},
            { 2,   44, 16,  1},
            { 3,   70, 26,  1},
            { 4,  100, 18,  2},
            { 5,  134, 24,  2},
            { 6,  172, 16,  4},
            { 7,  196, 18,  4},
            { 8,  242, 22,  4},
            { 9,  292, 22,  5},
            {10,  346, 26,  5},
            {11,  404, 30,  5},
            {12,  466, 22,  8},
            {13,  532, 22,  9},
            {14,  581, 24,  9},
            {15,  655, 24, 10},
            {16,  733, 28, 10},
            {17,  815, 28, 11},
            {18,  901, 26, 13},
            {19,  991, 26, 14},
            {20, 1085, 26, 16},
            {21, 1156, 26, 17},
            {22, 1258, 28, 17},
            {23, 1364, 28, 18},
            {24, 1474, 28, 20},
            {25, 1588, 28, 21},
            {26, 1706, 28, 23},
        };

        const size_t n = text.size();
        const VersionSpec* chosen = nullptr;
        for (const auto& s : kSpecs) {
            int data_cw = s.total_codewords - s.ec_per_block * s.num_blocks;
            int cc_bits = s.version <= 9 ? 8 : 16;
            size_t needed_bits = 4 + static_cast<size_t>(cc_bits) + n * 8;
            if (needed_bits <= static_cast<size_t>(data_cw) * 8) {
                chosen = &s;
                break;
            }
        }
        if (!chosen) return std::nullopt;

        const int ver = chosen->version;
        const int dim = ver * 4 + 17;
        const int data_cw = chosen->total_codewords - chosen->ec_per_block * chosen->num_blocks;

        // 1. Build bit stream: Byte mode (0100), char count, raw bytes, terminator, pad bytes
        std::vector<uint8_t> bits;
        bits.reserve(static_cast<size_t>(data_cw) * 8);
        auto append_bits = [&](uint32_t val, int len) {
            for (int i = len - 1; i >= 0; --i) {
                bits.push_back(static_cast<uint8_t>((val >> i) & 1u));
            }
        };
        append_bits(0x4, 4);
        append_bits(static_cast<uint32_t>(n), ver <= 9 ? 8 : 16);
        for (unsigned char c : text) append_bits(c, 8);
        int rem_bits = data_cw * 8 - static_cast<int>(bits.size());
        append_bits(0, std::min(4, rem_bits));
        while (bits.size() % 8 != 0) bits.push_back(0);

        std::vector<uint8_t> data_bytes;
        data_bytes.reserve(static_cast<size_t>(data_cw));
        for (size_t i = 0; i < bits.size(); i += 8) {
            uint8_t b = 0;
            for (int j = 0; j < 8; ++j) b = static_cast<uint8_t>((b << 1) | bits[i + j]);
            data_bytes.push_back(b);
        }
        static constexpr uint8_t kPad[2] = {0xEC, 0x11};
        int pad_idx = 0;
        while (static_cast<int>(data_bytes.size()) < data_cw) {
            data_bytes.push_back(kPad[pad_idx++ & 1]);
        }

        // 2. Split into RS blocks & interleave
        const int num_blocks = chosen->num_blocks;
        const int ec_len = chosen->ec_per_block;
        const int short_blocks = num_blocks - (chosen->total_codewords % num_blocks);
        const int short_total = chosen->total_codewords / num_blocks;
        const int short_data = short_total - ec_len;

        std::vector<uint8_t> gen = rs_generator(ec_len);
        std::vector<std::vector<uint8_t>> data_blocks(num_blocks);
        std::vector<std::vector<uint8_t>> ec_blocks(num_blocks);

        size_t offset = 0;
        for (int i = 0; i < num_blocks; ++i) {
            int len = short_data + (i >= short_blocks ? 1 : 0);
            data_blocks[i].assign(data_bytes.begin() + static_cast<ptrdiff_t>(offset),
                                  data_bytes.begin() + static_cast<ptrdiff_t>(offset + len));
            offset += static_cast<size_t>(len);
            ec_blocks[i] = rs_remainder(data_blocks[i], gen);
        }

        std::vector<uint8_t> codewords;
        codewords.reserve(static_cast<size_t>(chosen->total_codewords));
        int max_data = short_data + (short_blocks < num_blocks ? 1 : 0);
        for (int i = 0; i < max_data; ++i) {
            for (int b = 0; b < num_blocks; ++b) {
                if (i < static_cast<int>(data_blocks[b].size())) codewords.push_back(data_blocks[b][i]);
            }
        }
        for (int i = 0; i < ec_len; ++i) {
            for (int b = 0; b < num_blocks; ++b) {
                codewords.push_back(ec_blocks[b][i]);
            }
        }

        // 3. Draw function patterns
        QrCode base;
        base.size = dim;
        base.modules.assign(static_cast<size_t>(dim * dim), 0);
        std::vector<uint8_t> is_func(static_cast<size_t>(dim * dim), 0);

        auto set_func = [&](int x, int y, bool dark) {
            size_t idx = static_cast<size_t>(y * dim + x);
            base.modules[idx] = dark ? 1 : 0;
            is_func[idx] = 1;
        };

        // Timing patterns
        for (int i = 0; i < dim; ++i) {
            set_func(6, i, (i % 2) == 0);
            set_func(i, 6, (i % 2) == 0);
        }

        // Finder patterns + separators
        auto draw_finder = [&](int cx, int cy) {
            for (int dy = -4; dy <= 4; ++dy) {
                for (int dx = -4; dx <= 4; ++dx) {
                    int x = cx + dx, y = cy + dy;
                    if (x < 0 || y < 0 || x >= dim || y >= dim) continue;
                    int dist = std::max(std::abs(dx), std::abs(dy));
                    set_func(x, y, dist != 2 && dist != 4);
                }
            }
        };
        draw_finder(3, 3);
        draw_finder(dim - 4, 3);
        draw_finder(3, dim - 4);

        // Alignment patterns
        std::vector<int> align = alignment_positions(ver);
        size_t ac = align.size();
        for (size_t i = 0; i < ac; ++i) {
            for (size_t j = 0; j < ac; ++j) {
                if ((i == 0 && j == 0) || (i == 0 && j == ac - 1) || (i == ac - 1 && j == 0)) continue;
                int cx = align[i], cy = align[j];
                for (int dy = -2; dy <= 2; ++dy) {
                    for (int dx = -2; dx <= 2; ++dx) {
                        int dist = std::max(std::abs(dx), std::abs(dy));
                        set_func(cx + dx, cy + dy, dist != 1);
                    }
                }
            }
        }

        // Reserve format info (drawn cleanly later per mask)
        draw_format_bits(base.modules, is_func, dim, 0, true);
        // Dark module
        set_func(8, dim - 8, true);
        // Version info for ver >= 7
        if (ver >= 7) {
            draw_version_bits(base.modules, is_func, dim, ver);
        }

        // 4. Place data bits in zigzag
        size_t bit_index = 0;
        const size_t total_bits = codewords.size() * 8;
        for (int right = dim - 1; right >= 1; right -= 2) {
            if (right == 6) right = 5;
            for (int vert = 0; vert < dim; ++vert) {
                for (int j = 0; j < 2; ++j) {
                    int x = right - j;
                    bool upward = ((right + 1) & 2) == 0;
                    int y = upward ? (dim - 1 - vert) : vert;
                    size_t idx = static_cast<size_t>(y * dim + x);
                    if (!is_func[idx]) {
                        bool dark = false;
                        if (bit_index < total_bits) {
                            dark = ((codewords[bit_index >> 3] >> (7 - (bit_index & 7))) & 1u) != 0;
                            ++bit_index;
                        }
                        base.modules[idx] = dark ? 1 : 0;
                    }
                }
            }
        }

        // 5. Try all 8 masks, pick minimum penalty
        QrCode best;
        int best_penalty = 0x7fffffff;
        for (int mask = 0; mask < 8; ++mask) {
            QrCode cand = base;
            for (int y = 0; y < dim; ++y) {
                for (int x = 0; x < dim; ++x) {
                    size_t idx = static_cast<size_t>(y * dim + x);
                    if (is_func[idx]) continue;
                    bool invert = false;
                    switch (mask) {
                        case 0: invert = ((x + y) % 2) == 0; break;
                        case 1: invert = (y % 2) == 0; break;
                        case 2: invert = (x % 3) == 0; break;
                        case 3: invert = ((x + y) % 3) == 0; break;
                        case 4: invert = (((x / 3) + (y / 2)) % 2) == 0; break;
                        case 5: invert = ((x * y) % 2 + (x * y) % 3) == 0; break;
                        case 6: invert = ((((x * y) % 2) + ((x * y) % 3)) % 2) == 0; break;
                        case 7: invert = ((((x + y) % 2) + ((x * y) % 3)) % 2) == 0; break;
                    }
                    if (invert) cand.modules[idx] ^= 1;
                }
            }
            draw_format_bits(cand.modules, is_func, dim, mask, false);
            int p = penalty_score(cand);
            if (p < best_penalty) {
                best_penalty = p;
                best = std::move(cand);
            }
        }
        return best;
    }

private:
    static uint8_t gf_mul(uint8_t x, uint8_t y) {
        uint8_t z = 0;
        for (int i = 7; i >= 0; --i) {
            z = static_cast<uint8_t>((z << 1) ^ ((z >> 7) * 0x1D));
            z ^= static_cast<uint8_t>(((y >> i) & 1) * x);
        }
        return z;
    }

    static std::vector<uint8_t> rs_generator(int degree) {
        std::vector<uint8_t> res(static_cast<size_t>(degree), 0);
        res[static_cast<size_t>(degree - 1)] = 1;
        uint8_t root = 1;
        for (int i = 0; i < degree; ++i) {
            for (int j = 0; j < degree; ++j) {
                res[static_cast<size_t>(j)] = gf_mul(res[static_cast<size_t>(j)], root);
                if (j + 1 < degree) {
                    res[static_cast<size_t>(j)] ^= res[static_cast<size_t>(j + 1)];
                }
            }
            root = gf_mul(root, 0x02);
        }
        return res;
    }

    static std::vector<uint8_t> rs_remainder(const std::vector<uint8_t>& data, const std::vector<uint8_t>& gen) {
        std::vector<uint8_t> res(gen.size(), 0);
        for (uint8_t b : data) {
            uint8_t factor = b ^ res[0];
            res.erase(res.begin());
            res.push_back(0);
            for (size_t i = 0; i < gen.size(); ++i) {
                res[i] ^= gf_mul(gen[i], factor);
            }
        }
        return res;
    }

    static std::vector<int> alignment_positions(int ver) {
        if (ver == 1) return {};
        int num = ver / 7 + 2;
        int step = (ver == 32) ? 26 : ((ver * 4 + num * 2 + 1) / (num * 2 - 2)) * 2;
        std::vector<int> res;
        res.push_back(6);
        for (int pos = ver * 4 + 10; static_cast<int>(res.size()) < num; pos -= step) {
            res.insert(res.begin() + 1, pos);
        }
        return res;
    }

    static void draw_format_bits(std::vector<uint8_t>& mod, std::vector<uint8_t>& is_func, int dim, int mask, bool mark_func) {
        // Level M format indicator bits = 00
        int data = (0 << 3) | mask;
        int rem = data;
        for (int i = 0; i < 10; ++i) rem = (rem << 1) ^ ((rem >> 9) * 0x537);
        int bits = ((data << 10) | rem) ^ 0x5412;

        auto put = [&](int x, int y, bool dark) {
            size_t idx = static_cast<size_t>(y * dim + x);
            mod[idx] = dark ? 1 : 0;
            if (mark_func) is_func[idx] = 1;
        };

        for (int i = 0; i <= 5; ++i) put(8, i, ((bits >> i) & 1) != 0);
        put(8, 7, ((bits >> 6) & 1) != 0);
        put(8, 8, ((bits >> 7) & 1) != 0);
        put(7, 8, ((bits >> 8) & 1) != 0);
        for (int i = 9; i < 15; ++i) put(14 - i, 8, ((bits >> i) & 1) != 0);

        for (int i = 0; i < 8; ++i) put(dim - 1 - i, 8, ((bits >> i) & 1) != 0);
        for (int i = 8; i < 15; ++i) put(8, dim - 15 + i, ((bits >> i) & 1) != 0);
    }

    static void draw_version_bits(std::vector<uint8_t>& mod, std::vector<uint8_t>& is_func, int dim, int ver) {
        int rem = ver;
        for (int i = 0; i < 12; ++i) rem = (rem << 1) ^ ((rem >> 11) * 0x1F25);
        int bits = (ver << 12) | rem;
        for (int i = 0; i < 18; ++i) {
            bool dark = ((bits >> i) & 1) != 0;
            int a = dim - 11 + i % 3;
            int b = i / 3;
            size_t i1 = static_cast<size_t>(b * dim + a);
            size_t i2 = static_cast<size_t>(a * dim + b);
            mod[i1] = dark ? 1 : 0;
            is_func[i1] = 1;
            mod[i2] = dark ? 1 : 0;
            is_func[i2] = 1;
        }
    }

    static int penalty_score(const QrCode& q) {
        int dim = q.size;
        int pen = 0;
        // Rule 1: adjacent modules in row/col of same color
        for (int y = 0; y < dim; ++y) {
            int run = 1;
            uint8_t last = q.modules[static_cast<size_t>(y * dim)];
            for (int x = 1; x < dim; ++x) {
                uint8_t cur = q.modules[static_cast<size_t>(y * dim + x)];
                if (cur == last) {
                    ++run;
                    if (run == 5) pen += 3;
                    else if (run > 5) pen += 1;
                } else {
                    last = cur;
                    run = 1;
                }
            }
        }
        for (int x = 0; x < dim; ++x) {
            int run = 1;
            uint8_t last = q.modules[static_cast<size_t>(x)];
            for (int y = 1; y < dim; ++y) {
                uint8_t cur = q.modules[static_cast<size_t>(y * dim + x)];
                if (cur == last) {
                    ++run;
                    if (run == 5) pen += 3;
                    else if (run > 5) pen += 1;
                } else {
                    last = cur;
                    run = 1;
                }
            }
        }
        // Rule 2: 2x2 blocks
        for (int y = 0; y < dim - 1; ++y) {
            for (int x = 0; x < dim - 1; ++x) {
                uint8_t c = q.modules[static_cast<size_t>(y * dim + x)];
                if (c == q.modules[static_cast<size_t>(y * dim + x + 1)] &&
                    c == q.modules[static_cast<size_t>((y + 1) * dim + x)] &&
                    c == q.modules[static_cast<size_t>((y + 1) * dim + x + 1)]) {
                    pen += 3;
                }
            }
        }
        // Rule 4: dark/light balance
        int dark = 0;
        for (uint8_t v : q.modules) dark += v;
        int total = dim * dim;
        int k = (std::abs(dark * 20 - total * 10) + total - 1) / total - 1;
        if (k > 0) pen += k * 10;
        return pen;
    }
};

} // namespace premote
