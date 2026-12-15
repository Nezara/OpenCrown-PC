#include "render/bc7_codec.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <utility>

namespace dcp::render {
namespace {

constexpr uint16_t kPartition2[64] = {
    0xCCCC, 0x8888, 0xEEEE, 0xECC8, 0xC880, 0xFEEC, 0xFEC8, 0xEC80, 0xC800, 0xFFEC, 0xFE80, 0xE800, 0xFFE8, 0xFF00, 0xFFF0, 0xF000,
    0xF710, 0x008E, 0x7100, 0x08CE, 0x008C, 0x7310, 0x3100, 0x8CCE, 0x088C, 0x3110, 0x6666, 0x366C, 0x17E8, 0x0FF0, 0x718E, 0x399C,
    0xAAAA, 0xF0F0, 0x5A5A, 0x33CC, 0x3C3C, 0x55AA, 0x9696, 0xA55A, 0x73CE, 0x13C8, 0x324C, 0x3BDC, 0x6996, 0xC33C, 0x9966, 0x0660,
    0x0272, 0x04E4, 0x4E40, 0x2720, 0xC936, 0x936C, 0x39C6, 0x639C, 0x9336, 0x9CC6, 0x817E, 0xE718, 0xCCF0, 0x0FCC, 0x7744, 0xEE22};
constexpr uint8_t kAnchor2[64] = {15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 2,  8,  2,  2,  8,
                                  8,  15, 2,  8,  2,  2,  8,  8,  2,  2,  15, 15, 6,  8,  2,  8,  15, 15, 2,  8,  2,  2,
                                  2,  15, 15, 6,  6,  2,  6,  8,  15, 15, 2,  2,  15, 15, 15, 15, 15, 2,  2,  15};
constexpr uint32_t kPartition3[64] = {  // 2 bits per pixel, pixel 0 lowest
    0xAA685050, 0x6A5A5040, 0x5A5A4200, 0x5450A0A8, 0xA5A50000, 0xA0A05050, 0x5555A0A0, 0x5A5A5050,
    0xAA550000, 0xAA555500, 0xAAAA5500, 0x90909090, 0x94949494, 0xA4A4A4A4, 0xA9A59450, 0x2A0A4250,
    0xA5945040, 0x0A425054, 0xA5A5A500, 0x55A0A0A0, 0xA8A85454, 0x6A6A4040, 0xA4A45000, 0x1A1A0500,
    0x0050A4A4, 0xAAA59090, 0x14696914, 0x69691400, 0xA08585A0, 0xAA821414, 0x50A4A450, 0x6A5A0200,
    0xA9A58000, 0x5090A0A8, 0xA8A09050, 0x24242424, 0x00AA5500, 0x24924924, 0x24499224, 0x50A50A50,
    0x500AA550, 0xAAAA4444, 0x66660000, 0xA5A0A5A0, 0x50A050A0, 0x69286928, 0x44AAAA44, 0x66666600,
    0xAA444444, 0x54A854A8, 0x95809580, 0x96969600, 0xA85454A8, 0x80959580, 0xAA141414, 0x96960000,
    0xAAAA1414, 0xA05050A0, 0xA0A5A5A0, 0x96000000, 0x40804080, 0xA9A8A9A8, 0xAAAAAA44, 0x2A4A5254,
};
constexpr uint8_t kAnchor3a[64] = {3, 3, 15, 15, 8, 3, 15, 15, 8, 8, 6, 6, 6, 5, 3, 3, 3, 3, 8, 15, 3, 3, 6, 10, 5, 8, 8, 6, 8, 5, 15, 15, 8, 15, 3, 5, 6, 10, 8, 15, 15, 3, 15, 5, 15, 15, 15, 15, 3, 15, 5, 5, 5, 8, 5, 10, 5, 10, 8, 13, 15, 12, 3, 3};
constexpr uint8_t kAnchor3b[64] = {15, 8, 8, 3, 15, 15, 3, 8, 15, 15, 15, 15, 15, 15, 15, 8, 15, 8, 15, 3, 15, 8, 15, 8, 3, 15, 6, 10, 15, 15, 10, 8, 15, 3, 15, 10, 10, 8, 9, 10, 6, 15, 8, 15, 3, 6, 6, 8, 15, 3, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 3, 15, 15, 8};
constexpr uint8_t kW2[4] = {0, 21, 43, 64};
constexpr uint8_t kW3[8] = {0, 9, 18, 27, 37, 46, 55, 64};
constexpr uint8_t kW4[16] = {0, 4, 9, 13, 17, 21, 26, 30, 34, 38, 43, 47, 51, 55, 60, 64};

struct Bits {
    const uint8_t* p;
    int at = 0;
    unsigned get(int n) {
        unsigned v = 0;
        for (int i = 0; i < n; ++i, ++at) v |= unsigned(p[at >> 3] >> (at & 7) & 1) << i;
        return v;
    }
};

int weight(int bits, int i) { return bits == 2 ? kW2[i] : bits == 3 ? kW3[i] : kW4[i]; }
int lerp(int a, int b, int w) { return ((64 - w) * a + w * b + 32) >> 6; }
int expand(unsigned v, int bits) { return int((v << (8 - bits)) | (v >> (2 * bits - 8))); }

}  // namespace

bool bc7_decode_block(const uint8_t block[16], uint8_t rgba[64]) {
    Bits b{block};
    int mode = 0;
    while (mode < 8 && !b.get(1)) ++mode;
    struct M { int subsets, part, rot, sel, cb, ab, ep, sp, ib, ib2; };
    static constexpr M kModes[8] = {{3, 4, 0, 0, 4, 0, 1, 0, 3, 0},  {2, 6, 0, 0, 6, 0, 0, 1, 3, 0}, {3, 6, 0, 0, 5, 0, 0, 0, 2, 0},
                                    {2, 6, 0, 0, 7, 0, 1, 0, 2, 0},  {1, 0, 2, 1, 5, 6, 0, 0, 2, 3}, {1, 0, 2, 0, 7, 8, 0, 0, 2, 2},
                                    {1, 0, 0, 0, 7, 7, 1, 0, 4, 0},  {2, 6, 0, 0, 5, 5, 1, 0, 2, 0}};
    if (mode >= 8) return false;
    const M& m = kModes[mode];
    const unsigned part = b.get(m.part);
    const unsigned rot = b.get(m.rot);
    const unsigned sel = b.get(m.sel);
    unsigned ep[6][4] = {};  // endpoint, channel
    const int nep = m.subsets * 2;
    for (int c = 0; c < 3; ++c)
        for (int e = 0; e < nep; ++e) ep[e][c] = b.get(m.cb);
    for (int e = 0; e < nep; ++e) ep[e][3] = m.ab ? b.get(m.ab) : 255;
    int cbits = m.cb, abits = m.ab;
    if (m.ep || m.sp) {
        unsigned pb[6] = {};
        if (m.ep)
            for (int e = 0; e < nep; ++e) pb[e] = b.get(1);
        else
            for (int s = 0; s < m.subsets; ++s) pb[s * 2] = pb[s * 2 + 1] = b.get(1);
        for (int e = 0; e < nep; ++e) {
            for (int c = 0; c < 3; ++c) ep[e][c] = ep[e][c] << 1 | pb[e];
            if (m.ab) ep[e][3] = ep[e][3] << 1 | pb[e];
        }
        ++cbits;
        if (m.ab) ++abits;
    }
    for (int e = 0; e < nep; ++e) {
        for (int c = 0; c < 3; ++c) ep[e][c] = unsigned(expand(ep[e][c], cbits));
        if (m.ab) ep[e][3] = unsigned(expand(ep[e][3], abits));
    }
    int subset[16] = {};
    int anchor1 = 0, anchor2 = 0;  // 0 = none (pixel 0 is always an anchor)
    if (m.subsets == 2) {
        for (int i = 0; i < 16; ++i) subset[i] = kPartition2[part] >> i & 1;
        anchor1 = kAnchor2[part];
    } else if (m.subsets == 3) {
        for (int i = 0; i < 16; ++i) subset[i] = int(kPartition3[part] >> (2 * i) & 3);
        anchor1 = kAnchor3a[part], anchor2 = kAnchor3b[part];
    }
    int i1[16], i2[16] = {};
    for (int i = 0; i < 16; ++i) i1[i] = int(b.get(m.ib - (i == 0 || (anchor1 && i == anchor1) || (anchor2 && i == anchor2) ? 1 : 0)));
    if (m.ib2)
        for (int i = 0; i < 16; ++i) i2[i] = int(b.get(m.ib2 - (i == 0 ? 1 : 0)));
    for (int i = 0; i < 16; ++i) {
        const int s = subset[i];
        const unsigned* e0 = ep[s * 2];
        const unsigned* e1 = ep[s * 2 + 1];
        int ci = i1[i], cb = m.ib, ai = i2[i], ab = m.ib2;
        if (!m.ib2) {
            ai = ci, ab = cb;
        } else if (sel) {
            std::swap(ci, ai), std::swap(cb, ab);
        }
        int px[4];
        for (int c = 0; c < 3; ++c) px[c] = lerp(int(e0[c]), int(e1[c]), weight(cb, ci));
        px[3] = lerp(int(e0[3]), int(e1[3]), weight(ab, ai));
        if (rot) std::swap(px[3], px[rot - 1]);
        for (int c = 0; c < 4; ++c) rgba[i * 4 + c] = uint8_t(px[c]);
    }
    return true;
}

void bc7_encode_block(const uint8_t rgba[64], uint8_t block[16]) {
    // Line through the 16 pixels (power iteration), ends snapped to the 7+1 bit grid of mode 6.
    float mean[4] = {};
    for (int i = 0; i < 16; ++i)
        for (int c = 0; c < 4; ++c) mean[c] += float(rgba[i * 4 + c]) / 16.f;
    float cov[4][4] = {};
    for (int i = 0; i < 16; ++i)
        for (int a = 0; a < 4; ++a)
            for (int d = 0; d < 4; ++d) cov[a][d] += (rgba[i * 4 + a] - mean[a]) * (rgba[i * 4 + d] - mean[d]);
    float axis[4] = {1, 1, 1, 0.5f};
    for (int it = 0; it < 6; ++it) {
        float n[4] = {};
        for (int a = 0; a < 4; ++a)
            for (int d = 0; d < 4; ++d) n[a] += cov[a][d] * axis[d];
        float l = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2] + n[3] * n[3]);
        if (l < 1e-3f) break;
        for (int a = 0; a < 4; ++a) axis[a] = n[a] / l;
    }
    float lo = 1e9f, hi = -1e9f;
    for (int i = 0; i < 16; ++i) {
        float t = 0;
        for (int c = 0; c < 4; ++c) t += (rgba[i * 4 + c] - mean[c]) * axis[c];
        lo = std::min(lo, t), hi = std::max(hi, t);
    }
    int best_err = 1 << 30, best_ep[2][4] = {}, best_p[2] = {}, best_idx[16] = {};
    for (int p0 = 0; p0 < 2; ++p0)
        for (int p1 = 0; p1 < 2; ++p1) {
            int ep[2][4], err = 0, idx[16] = {};
            for (int c = 0; c < 4; ++c) {
                ep[0][c] = std::clamp(int(std::lround((mean[c] + axis[c] * lo - float(p0)) / 2.f)), 0, 127);
                ep[1][c] = std::clamp(int(std::lround((mean[c] + axis[c] * hi - float(p1)) / 2.f)), 0, 127);
            }
            for (int i = 0; i < 16; ++i) {
                int be = 1 << 30;
                for (int k = 0; k < 16; ++k) {
                    int e = 0;
                    for (int c = 0; c < 4; ++c) {
                        int d = lerp(ep[0][c] << 1 | p0, ep[1][c] << 1 | p1, kW4[k]) - rgba[i * 4 + c];
                        e += d * d;
                    }
                    if (e < be) be = e, idx[i] = k;
                }
                err += be;
            }
            if (err < best_err) {
                best_err = err;
                std::memcpy(best_ep, ep, sizeof ep);
                std::memcpy(best_idx, idx, sizeof idx);
                best_p[0] = p0, best_p[1] = p1;
            }
        }
    if (best_idx[0] & 8) {  // the first index's top bit is implied 0
        for (int c = 0; c < 4; ++c) std::swap(best_ep[0][c], best_ep[1][c]);
        std::swap(best_p[0], best_p[1]);
        for (int& i : best_idx) i = 15 - i;
    }
    std::memset(block, 0, 16);
    int at = 0;
    auto put = [&](unsigned v, int n) {
        for (int i = 0; i < n; ++i, ++at) block[at >> 3] |= uint8_t((v >> i & 1) << (at & 7));
    };
    put(1 << 6, 7);
    for (int c = 0; c < 4; ++c) put(unsigned(best_ep[0][c]), 7), put(unsigned(best_ep[1][c]), 7);
    put(unsigned(best_p[0]), 1), put(unsigned(best_p[1]), 1);
    for (int i = 0; i < 16; ++i) put(unsigned(best_idx[i]), i ? 4 : 3);
}

}  // namespace dcp::render
