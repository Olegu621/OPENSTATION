#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <sstream>
#include <string>
#include <vector>

namespace openstation {

// Pure-C++ ISO 18004 QR Code encoder (Byte mode, ECC Level L, Versions 1..6 up to 134 bytes).
// Renders an offline crisp monochrome SVG without third-party dependencies.
inline std::string qr_encode_svg(const std::string& text, int quiet = 4) {
    const size_t raw_len = text.size();
    if (raw_len == 0 || raw_len > 134) return {};
    if (quiet < 0) quiet = 0;

    int version = 1;
    int data_cw = 19;
    int ec_per_block = 7;
    int num_blocks = 1;
    int align_pos = -1;
    if (raw_len <= 17) {
        version = 1; data_cw = 19; ec_per_block = 7; num_blocks = 1; align_pos = -1;
    } else if (raw_len <= 32) {
        version = 2; data_cw = 34; ec_per_block = 10; num_blocks = 1; align_pos = 18;
    } else if (raw_len <= 53) {
        version = 3; data_cw = 55; ec_per_block = 15; num_blocks = 1; align_pos = 22;
    } else if (raw_len <= 78) {
        version = 4; data_cw = 80; ec_per_block = 20; num_blocks = 1; align_pos = 26;
    } else if (raw_len <= 106) {
        version = 5; data_cw = 108; ec_per_block = 26; num_blocks = 1; align_pos = 30;
    } else {
        version = 6; data_cw = 136; ec_per_block = 18; num_blocks = 2; align_pos = 34;
    }

    int gf_exp[512]{};
    int gf_log[256]{};
    {
        int x = 1;
        for (int i = 0; i < 255; ++i) {
            gf_exp[i] = x;
            gf_log[x] = i;
            x <<= 1;
            if (x & 0x100) x ^= 0x11D;
        }
        for (int i = 255; i < 512; ++i) gf_exp[i] = gf_exp[i - 255];
    }
    auto gf_mul = [&](int a, int b) -> int {
        if (a == 0 || b == 0) return 0;
        return gf_exp[gf_log[a] + gf_log[b]];
    };
    auto rs_compute = [&](const uint8_t* data, int len, int ec_count) -> std::vector<uint8_t> {
        std::vector<int> poly{1};
        for (int i = 0; i < ec_count; ++i) {
            std::vector<int> next(poly.size() + 1, 0);
            const int factor = gf_exp[i];
            for (size_t j = 0; j < poly.size(); ++j) {
                next[j] ^= poly[j];
                next[j + 1] ^= gf_mul(poly[j], factor);
            }
            poly = std::move(next);
        }
        std::vector<int> rem(static_cast<size_t>(ec_count), 0);
        for (int i = 0; i < len; ++i) {
            const int factor = static_cast<int>(data[i]) ^ rem[0];
            for (int k = 0; k + 1 < ec_count; ++k) rem[static_cast<size_t>(k)] = rem[static_cast<size_t>(k + 1)];
            rem[static_cast<size_t>(ec_count - 1)] = 0;
            for (int j = 0; j < ec_count; ++j) {
                rem[static_cast<size_t>(j)] ^= gf_mul(poly[static_cast<size_t>(j + 1)], factor);
            }
        }
        std::vector<uint8_t> out(static_cast<size_t>(ec_count));
        for (int i = 0; i < ec_count; ++i) out[static_cast<size_t>(i)] = static_cast<uint8_t>(rem[static_cast<size_t>(i)] & 0xFF);
        return out;
    };

    std::vector<uint8_t> bits;
    bits.reserve(static_cast<size_t>(data_cw * 8));
    auto push_bits = [&](uint32_t v, int len) {
        for (int i = len - 1; i >= 0; --i) bits.push_back(static_cast<uint8_t>((v >> i) & 1u));
    };
    push_bits(0x04, 4); // Byte mode
    push_bits(static_cast<uint32_t>(raw_len), 8);
    for (unsigned char c : text) push_bits(static_cast<uint32_t>(c), 8);

    const size_t cap_bits = static_cast<size_t>(data_cw) * 8u;
    const size_t term = std::min<size_t>(4u, cap_bits - bits.size());
    for (size_t i = 0; i < term; ++i) bits.push_back(0);
    while ((bits.size() % 8u) != 0u) bits.push_back(0);
    size_t pad_idx = 0;
    while (bits.size() < cap_bits) {
        push_bits((pad_idx % 2u == 0u) ? 0xECu : 0x11u, 8);
        ++pad_idx;
    }

    std::vector<uint8_t> data_bytes(static_cast<size_t>(data_cw), 0);
    for (int i = 0; i < data_cw; ++i) {
        uint8_t b = 0;
        for (int j = 0; j < 8; ++j) b = static_cast<uint8_t>((b << 1) | bits[static_cast<size_t>(i * 8 + j)]);
        data_bytes[static_cast<size_t>(i)] = b;
    }

    const int block_data_size = data_cw / num_blocks;
    std::vector<std::vector<uint8_t>> ec_blocks(static_cast<size_t>(num_blocks));
    for (int blk = 0; blk < num_blocks; ++blk) {
        ec_blocks[static_cast<size_t>(blk)] = rs_compute(
            data_bytes.data() + blk * block_data_size, block_data_size, ec_per_block);
    }

    std::vector<uint8_t> all_bits;
    all_bits.reserve(static_cast<size_t>((data_cw + ec_per_block * num_blocks) * 8));
    for (int i = 0; i < block_data_size; ++i) {
        for (int blk = 0; blk < num_blocks; ++blk) {
            const uint8_t b = data_bytes[static_cast<size_t>(blk * block_data_size + i)];
            for (int j = 7; j >= 0; --j) all_bits.push_back(static_cast<uint8_t>((b >> j) & 1u));
        }
    }
    for (int i = 0; i < ec_per_block; ++i) {
        for (int blk = 0; blk < num_blocks; ++blk) {
            const uint8_t b = ec_blocks[static_cast<size_t>(blk)][static_cast<size_t>(i)];
            for (int j = 7; j >= 0; --j) all_bits.push_back(static_cast<uint8_t>((b >> j) & 1u));
        }
    }

    const int dim = version * 4 + 17;
    std::vector<int> base(static_cast<size_t>(dim * dim), -1);
    std::vector<uint8_t> is_func(static_cast<size_t>(dim * dim), 0);
    auto at = [&](std::vector<int>& g, int r, int c) -> int& { return g[static_cast<size_t>(r * dim + c)]; };
    auto set_func = [&](int r, int c, bool black) {
        if (r >= 0 && r < dim && c >= 0 && c < dim) {
            base[static_cast<size_t>(r * dim + c)] = black ? 1 : 0;
            is_func[static_cast<size_t>(r * dim + c)] = 1;
        }
    };
    auto draw_finder = [&](int tr, int tc) {
        for (int dr = -1; dr <= 7; ++dr) {
            for (int dc = -1; dc <= 7; ++dc) {
                const int r = tr + dr;
                const int c = tc + dc;
                if (r < 0 || r >= dim || c < 0 || c >= dim) continue;
                const bool black = (dr >= 0 && dr <= 6 && dc >= 0 && dc <= 6) &&
                                   (dr == 0 || dr == 6 || dc == 0 || dc == 6 || (dr >= 2 && dr <= 4 && dc >= 2 && dc <= 4));
                set_func(r, c, black);
            }
        }
    };
    draw_finder(0, 0);
    draw_finder(0, dim - 7);
    draw_finder(dim - 7, 0);

    if (align_pos > 0) {
        for (int dr = -2; dr <= 2; ++dr) {
            for (int dc = -2; dc <= 2; ++dc) {
                const bool black = (dr == -2 || dr == 2 || dc == -2 || dc == 2 || (dr == 0 && dc == 0));
                set_func(align_pos + dr, align_pos + dc, black);
            }
        }
    }

    for (int i = 8; i < dim - 8; ++i) {
        const bool b = (i % 2 == 0);
        set_func(6, i, b);
        set_func(i, 6, b);
    }
    set_func(4 * version + 9, 8, true);

    for (int i = 0; i <= 8; ++i) {
        if (!is_func[static_cast<size_t>(8 * dim + i)]) set_func(8, i, false);
        if (!is_func[static_cast<size_t>(i * dim + 8)]) set_func(i, 8, false);
    }
    for (int i = 0; i <= 7; ++i) {
        set_func(8, dim - 1 - i, false);
        if (i < 7) set_func(dim - 1 - i, 8, false);
    }

    size_t bit_ptr = 0;
    int col = dim - 1;
    bool upward = true;
    while (col > 0) {
        if (col == 6) --col;
        for (int step = 0; step < dim; ++step) {
            const int r = upward ? (dim - 1 - step) : step;
            for (int dc = 0; dc <= 1; ++dc) {
                const int c = col - dc;
                if (!is_func[static_cast<size_t>(r * dim + c)]) {
                    base[static_cast<size_t>(r * dim + c)] =
                        (bit_ptr < all_bits.size()) ? static_cast<int>(all_bits[bit_ptr++]) : 0;
                }
            }
        }
        upward = !upward;
        col -= 2;
    }

    auto apply_format = [&](std::vector<int>& g, int mask) {
        const int data = (0x01 << 3) | mask;
        int d = data << 10;
        const int poly = 0x537;
        for (int i = 14; i >= 10; --i) {
            if ((d >> i) & 1) d ^= (poly << (i - 10));
        }
        const int fmt = ((data << 10) | d) ^ 0x5412;
        for (int i = 0; i <= 14; ++i) {
            const int bit = (fmt >> i) & 1;
            if (i < 6) at(g, i, 8) = bit;
            else if (i == 6) at(g, 7, 8) = bit;
            else if (i == 7) at(g, 8, 8) = bit;
            else if (i == 8) at(g, 8, 7) = bit;
            else at(g, 8, 14 - i) = bit;

            if (i < 8) at(g, 8, dim - 1 - i) = bit;
            else at(g, dim - 15 + i, 8) = bit;
        }
    };

    auto penalty_score = [&](const std::vector<int>& g) -> int {
        int score = 0;
        for (int r = 0; r < dim; ++r) {
            int run_r = 1;
            int run_c = 1;
            for (int i = 1; i < dim; ++i) {
                if (g[static_cast<size_t>(r * dim + i)] == g[static_cast<size_t>(r * dim + i - 1)]) ++run_r;
                else {
                    if (run_r >= 5) score += 3 + (run_r - 5);
                    run_r = 1;
                }
                if (g[static_cast<size_t>(i * dim + r)] == g[static_cast<size_t>((i - 1) * dim + r)]) ++run_c;
                else {
                    if (run_c >= 5) score += 3 + (run_c - 5);
                    run_c = 1;
                }
            }
            if (run_r >= 5) score += 3 + (run_r - 5);
            if (run_c >= 5) score += 3 + (run_c - 5);
        }
        for (int r = 0; r < dim - 1; ++r) {
            for (int c = 0; c < dim - 1; ++c) {
                const int v = g[static_cast<size_t>(r * dim + c)];
                if (v == g[static_cast<size_t>(r * dim + c + 1)] &&
                    v == g[static_cast<size_t>((r + 1) * dim + c)] &&
                    v == g[static_cast<size_t>((r + 1) * dim + c + 1)]) {
                    score += 3;
                }
            }
        }
        for (int r = 0; r < dim; ++r) {
            uint32_t row_bits = 0;
            uint32_t col_bits = 0;
            for (int c = 0; c < dim; ++c) {
                row_bits = ((row_bits << 1) | static_cast<uint32_t>(g[static_cast<size_t>(r * dim + c)])) & 0x7FFu;
                col_bits = ((col_bits << 1) | static_cast<uint32_t>(g[static_cast<size_t>(c * dim + r)])) & 0x7FFu;
                if (c >= 10) {
                    if (row_bits == 0x5D0u || row_bits == 0x05Du) score += 40;
                    if (col_bits == 0x5D0u || col_bits == 0x05Du) score += 40;
                }
            }
        }
        int dark = 0;
        for (int v : g) if (v == 1) ++dark;
        const int pct = (dark * 100) / (dim * dim);
        score += (std::abs(pct - 50) / 5) * 10;
        return score;
    };

    int best_score = 0x7FFFFFFF;
    std::vector<int> best_grid;
    for (int m = 0; m < 8; ++m) {
        std::vector<int> g(static_cast<size_t>(dim * dim), 0);
        for (int r = 0; r < dim; ++r) {
            for (int c = 0; c < dim; ++c) {
                const size_t idx = static_cast<size_t>(r * dim + c);
                if (is_func[idx]) {
                    g[idx] = base[idx];
                } else {
                    bool inv = false;
                    switch (m) {
                        case 0: inv = ((r + c) % 2) == 0; break;
                        case 1: inv = (r % 2) == 0; break;
                        case 2: inv = (c % 3) == 0; break;
                        case 3: inv = ((r + c) % 3) == 0; break;
                        case 4: inv = ((r / 2 + c / 3) % 2) == 0; break;
                        case 5: inv = ((r * c) % 2 + (r * c) % 3) == 0; break;
                        case 6: inv = (((r * c) % 2 + (r * c) % 3) % 2) == 0; break;
                        default: inv = (((r + c) % 2 + (r * c) % 3) % 2) == 0; break;
                    }
                    g[idx] = base[idx] ^ (inv ? 1 : 0);
                }
            }
        }
        apply_format(g, m);
        const int sc = penalty_score(g);
        if (sc < best_score) {
            best_score = sc;
            best_grid = std::move(g);
        }
    }

    const int total = dim + quiet * 2;
    std::ostringstream oss;
    oss << "<svg xmlns=\"http://www.w3.org/2000/svg\" viewBox=\"0 0 " << total << ' ' << total
        << "\" shape-rendering=\"crispEdges\"><rect width=\"100%\" height=\"100%\" fill=\"#ffffff\"/><path fill=\"#0b0f17\" d=\"";
    for (int r = 0; r < dim; ++r) {
        int c = 0;
        while (c < dim) {
            if (best_grid[static_cast<size_t>(r * dim + c)] != 1) { ++c; continue; }
            int c2 = c + 1;
            while (c2 < dim && best_grid[static_cast<size_t>(r * dim + c2)] == 1) ++c2;
            const int w = c2 - c;
            oss << 'M' << (c + quiet) << ' ' << (r + quiet) << 'h' << w << "v1h-" << w << 'z';
            c = c2;
        }
    }
    oss << "\"/></svg>";
    return oss.str();
}

} // namespace openstation
