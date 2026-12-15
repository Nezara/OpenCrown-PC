// See vita_atlas.h.
// GXT: "GXT\0", u32 version, u32 texture count @+8; texture records of 0x20 from +0x20: u32 data offset (from the GXT
// start), u32 size, u32 palette, u32 flags, u32 type (0 = swizzled), u32 base format (0x86000000 UBC2, 0x87000000
// UBC3), u16 width, u16 height, u16 mips. Swizzle on the block grid: Morton with y in the even bits (gpu/texture.cpp).
#include "customize/vita_atlas.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace customize {
namespace {

template <class T> T rd(const uint8_t* p) {
    T v;
    std::memcpy(&v, p, sizeof v);
    return v;
}

uint32_t spread(uint32_t v) {
    v &= 0xffff;
    v = (v | v << 8) & 0x00ff00ffu;
    v = (v | v << 4) & 0x0f0f0f0fu;
    v = (v | v << 2) & 0x33333333u;
    return (v | v << 1) & 0x55555555u;
}
uint32_t log2u(uint32_t v) {
    uint32_t n = 0;
    while ((1u << n) < v) ++n;
    return n;
}
// Swizzled index of block (x, y) in a gw x gh grid (non-square: the longer axis continues above the square part).
uint32_t morton(uint32_t x, uint32_t y, uint32_t gw, uint32_t gh) {
    const uint32_t n = std::min(log2u(gw), log2u(gh)), low = (1u << n) - 1;
    uint32_t i = spread(x & low) << 1 | spread(y & low);
    if (gw > gh) i |= (x >> n) << (2 * n);
    else i |= (y >> n) << (2 * n);
    return i;
}

void colour_decode(const uint8_t* b, uint8_t out[64]) {
    const uint32_t c0 = b[0] | b[1] << 8, c1 = b[2] | b[3] << 8;
    uint8_t pal[4][3];
    auto rgb = [](uint32_t c, uint8_t* o) {
        o[0] = uint8_t((c >> 11 & 31) * 255 / 31), o[1] = uint8_t((c >> 5 & 63) * 255 / 63), o[2] = uint8_t((c & 31) * 255 / 31);
    };
    rgb(c0, pal[0]), rgb(c1, pal[1]);
    for (int k = 0; k < 3; ++k)
        pal[2][k] = uint8_t((2 * pal[0][k] + pal[1][k]) / 3), pal[3][k] = uint8_t((pal[0][k] + 2 * pal[1][k]) / 3);
    const uint32_t idx = rd<uint32_t>(b + 4);
    for (int i = 0; i < 16; ++i) std::memcpy(out + i * 4, pal[idx >> (2 * i) & 3], 3);
}

uint16_t to565(const int c[3]) {
    auto q = [](int v, int bits) { return std::clamp((v * ((1 << bits) - 1) + 127) / 255, 0, (1 << bits) - 1); };
    return uint16_t(q(c[0], 5) << 11 | q(c[1], 6) << 5 | q(c[2], 5));
}
void from565(uint16_t c, int o[3]) {
    o[0] = (c >> 11 & 31) * 255 / 31, o[1] = (c >> 5 & 63) * 255 / 63, o[2] = (c & 31) * 255 / 31;
}

// 4-colour BC1 colour half (always c0 > c1, as DXT3/5 colour halves decode). Texels weigh by alpha (transparent ones
// not at all); the fit is a least-squares refinement from the colour box's diagonal extremes, and `cand` colour halves
// (the blocks a mixed one came from) compete with it: whichever end pair gives the smaller error wins.
long colour_fit(const uint8_t rgba[64], const int wt[16], uint16_t c0, uint16_t c1, uint8_t* b) {
    if (c0 < c1) std::swap(c0, c1);
    int p[4][3];
    from565(c0, p[0]), from565(c1, p[1]);
    for (int k = 0; k < 3; ++k) p[2][k] = (2 * p[0][k] + p[1][k]) / 3, p[3][k] = (p[0][k] + 2 * p[1][k]) / 3;
    uint32_t idx = 0;
    long err = 0;
    for (int i = 0; i < 16; ++i) {
        int best = 0, bd = 1 << 30;
        for (int j = 0; j < (c0 == c1 ? 1 : 4); ++j) {
            int d = 0;
            for (int k = 0; k < 3; ++k) d += (rgba[i * 4 + k] - p[j][k]) * (rgba[i * 4 + k] - p[j][k]);
            if (d < bd) bd = d, best = j;
        }
        idx |= uint32_t(best) << (2 * i);
        err += long(bd) * wt[i];
    }
    b[0] = uint8_t(c0), b[1] = uint8_t(c0 >> 8), b[2] = uint8_t(c1), b[3] = uint8_t(c1 >> 8);
    std::memcpy(b + 4, &idx, 4);
    return err;
}
void colour_encode(const uint8_t rgba[64], uint8_t* b, const uint8_t* cand0 = nullptr, const uint8_t* cand1 = nullptr) {
    int wt[16], n = 0;
    for (int i = 0; i < 16; ++i) wt[i] = rgba[i * 4 + 3] ? 1 + rgba[i * 4 + 3] / 16 : 0, n += wt[i] != 0;
    if (!n) for (int i = 0; i < 16; ++i) wt[i] = 1;
    int lo[3] = {255, 255, 255}, hi[3] = {0, 0, 0};
    for (int i = 0; i < 16; ++i)
        if (wt[i])
            for (int k = 0; k < 3; ++k) lo[k] = std::min(lo[k], int(rgba[i * 4 + k])), hi[k] = std::max(hi[k], int(rgba[i * 4 + k]));
    const int axis[3] = {hi[0] - lo[0], hi[1] - lo[1], hi[2] - lo[2]};
    double e0[3] = {}, e1[3] = {};
    {
        int best0 = -1 << 30, best1 = 1 << 30;
        for (int i = 0; i < 16; ++i) {
            if (!wt[i]) continue;
            const int d = rgba[i * 4] * axis[0] + rgba[i * 4 + 1] * axis[1] + rgba[i * 4 + 2] * axis[2];
            if (d > best0) best0 = d, e0[0] = rgba[i * 4], e0[1] = rgba[i * 4 + 1], e0[2] = rgba[i * 4 + 2];
            if (d < best1) best1 = d, e1[0] = rgba[i * 4], e1[1] = rgba[i * 4 + 1], e1[2] = rgba[i * 4 + 2];
        }
    }
    uint8_t best[8], cur[8];
    long best_err = -1;
    for (int pass = 0; pass < 4; ++pass) {
        int ie0[3], ie1[3];
        for (int k = 0; k < 3; ++k) ie0[k] = std::clamp(int(std::lround(e0[k])), 0, 255), ie1[k] = std::clamp(int(std::lround(e1[k])), 0, 255);
        const long err = colour_fit(rgba, wt, to565(ie0), to565(ie1), cur);
        if (best_err < 0 || err < best_err) best_err = err, std::memcpy(best, cur, 8);
        // Least squares for the two ends from the assigned indices (t = weight of the first end).
        uint32_t idx;
        std::memcpy(&idx, cur + 4, 4);
        double aa = 0, ab = 0, bb = 0, ax[3] = {}, bx[3] = {};
        for (int i = 0; i < 16; ++i) {
            const int j = idx >> (2 * i) & 3;
            const double t = j == 0 ? 1 : j == 1 ? 0 : j == 2 ? 2.0 / 3 : 1.0 / 3, u = 1 - t, w = wt[i];
            aa += w * t * t, ab += w * t * u, bb += w * u * u;
            for (int k = 0; k < 3; ++k) ax[k] += w * t * rgba[i * 4 + k], bx[k] += w * u * rgba[i * 4 + k];
        }
        const double det = aa * bb - ab * ab;
        if (std::abs(det) < 1e-9) break;
        // colour_fit put the larger 565 value first: its ends are p0 / p1 of the indices just used.
        for (int k = 0; k < 3; ++k) e0[k] = (ax[k] * bb - bx[k] * ab) / det, e1[k] = (bx[k] * aa - ax[k] * ab) / det;
    }
    for (const uint8_t* c : {cand0, cand1}) {
        if (!c) continue;
        const long err = colour_fit(rgba, wt, uint16_t(c[0] | c[1] << 8), uint16_t(c[2] | c[3] << 8), cur);
        if (err < best_err) best_err = err, std::memcpy(best, cur, 8);
    }
    std::memcpy(b, best, 8);
}

void alpha5_decode(const uint8_t* b, uint8_t out[16]) {
    const int a0 = b[0], a1 = b[1];
    uint8_t pal[8] = {uint8_t(a0), uint8_t(a1)};
    if (a0 > a1)
        for (int i = 1; i < 7; ++i) pal[i + 1] = uint8_t(((7 - i) * a0 + i * a1) / 7);
    else {
        for (int i = 1; i < 5; ++i) pal[i + 1] = uint8_t(((5 - i) * a0 + i * a1) / 5);
        pal[6] = 0, pal[7] = 255;
    }
    uint64_t idx = 0;
    for (int i = 0; i < 6; ++i) idx |= uint64_t(b[2 + i]) << (8 * i);
    for (int i = 0; i < 16; ++i) out[i] = pal[idx >> (3 * i) & 7];
}
// 8-value mode (a0 > a1) over the block's range; all-equal blocks keep exact values.
void alpha5_encode(const uint8_t a[16], uint8_t* b) {
    int lo = 255, hi = 0;
    for (int i = 0; i < 16; ++i) lo = std::min(lo, int(a[i])), hi = std::max(hi, int(a[i]));
    uint8_t pal[8];
    if (hi == lo) {
        b[0] = uint8_t(hi), b[1] = uint8_t(lo);
        std::memset(b + 2, 0, 6);
        return;
    }
    // Pure 0 / 255 ends (common at sprite edges) are exact in the 6-value mode; use it when the block holds them.
    bool six = false;
    int lo6 = 255, hi6 = 0;
    for (int i = 0; i < 16; ++i)
        if (a[i] != 0 && a[i] != 255) lo6 = std::min(lo6, int(a[i])), hi6 = std::max(hi6, int(a[i]));
    if ((lo == 0 || hi == 255) && lo6 <= hi6 && (lo6 > 0 || hi6 < 255)) six = true;
    int a0, a1;
    if (six) {
        a0 = lo6, a1 = hi6;  // a0 <= a1: 6-value mode
        pal[0] = uint8_t(a0), pal[1] = uint8_t(a1);
        for (int i = 1; i < 5; ++i) pal[i + 1] = uint8_t(((5 - i) * a0 + i * a1) / 5);
        pal[6] = 0, pal[7] = 255;
    } else {
        a0 = hi, a1 = lo;
        pal[0] = uint8_t(a0), pal[1] = uint8_t(a1);
        for (int i = 1; i < 7; ++i) pal[i + 1] = uint8_t(((7 - i) * a0 + i * a1) / 7);
    }
    uint64_t idx = 0;
    for (int i = 0; i < 16; ++i) {
        int best = 0, bd = 1 << 30;
        for (int j = 0; j < 8; ++j) {
            const int d = std::abs(int(a[i]) - pal[j]);
            if (d < bd) bd = d, best = j;
        }
        idx |= uint64_t(best) << (3 * i);
    }
    b[0] = uint8_t(a0), b[1] = uint8_t(a1);
    for (int i = 0; i < 6; ++i) b[2 + i] = uint8_t(idx >> (8 * i));
}

}  // namespace

std::string gxt_textures(const uint8_t* ftx, size_t size, std::vector<GxtTexture>& out) {
    out.clear();
    size_t g = SIZE_MAX;
    for (size_t i = 0; i + 4 <= size && i < 0x4000; i += 4)
        if (std::memcmp(ftx + i, "GXT\0", 4) == 0) { g = i; break; }
    if (g == SIZE_MAX || g + 0x20 > size) return "no GXT in the FTX";
    const uint32_t n = rd<uint32_t>(ftx + g + 8);
    if (n == 0 || n > 64 || g + 0x20 + size_t(n) * 0x20 > size) return "bad GXT texture count";
    for (uint32_t i = 0; i < n; ++i) {
        const uint8_t* t = ftx + g + 0x20 + size_t(i) * 0x20;
        GxtTexture x;
        x.data_off = uint32_t(g) + rd<uint32_t>(t);
        x.data_size = rd<uint32_t>(t + 4);
        const uint32_t type = rd<uint32_t>(t + 0x10), fmt = rd<uint32_t>(t + 0x14);
        x.width = rd<uint16_t>(t + 0x18), x.height = rd<uint16_t>(t + 0x1a);
        if (type != 0) return "texture " + std::to_string(i) + " is not swizzled";
        if (fmt == 0x86000000u) x.format = Bc::Dxt3;
        else if (fmt == 0x87000000u) x.format = Bc::Dxt5;
        else return "texture " + std::to_string(i) + " is not DXT3 / DXT5";
        if (x.width < 4 || x.height < 4 || (x.width & (x.width - 1)) || (x.height & (x.height - 1))) return "texture size not a power of two";
        if (uint64_t(x.width) * x.height != uint64_t(x.data_size) || uint64_t(x.data_off) + x.data_size > size) return "texture data out of bounds";
        out.push_back(x);
    }
    return "";
}

void unswizzle_blocks(const uint8_t* src, uint8_t* dst, uint32_t width, uint32_t height) {
    const uint32_t gw = width / 4, gh = height / 4;
    for (uint32_t y = 0; y < gh; ++y)
        for (uint32_t x = 0; x < gw; ++x) std::memcpy(dst + (size_t(y) * gw + x) * 16, src + size_t(morton(x, y, gw, gh)) * 16, 16);
}
void swizzle_blocks(const uint8_t* src, uint8_t* dst, uint32_t width, uint32_t height) {
    const uint32_t gw = width / 4, gh = height / 4;
    for (uint32_t y = 0; y < gh; ++y)
        for (uint32_t x = 0; x < gw; ++x) std::memcpy(dst + size_t(morton(x, y, gw, gh)) * 16, src + (size_t(y) * gw + x) * 16, 16);
}

void bc_decode(const uint8_t block[16], Bc f, uint8_t rgba[64]) {
    colour_decode(block + 8, rgba);
    if (f == Bc::Dxt3) {
        for (int i = 0; i < 16; ++i) rgba[i * 4 + 3] = uint8_t((block[i / 2] >> (4 * (i & 1)) & 15) * 17);
    } else {
        uint8_t a[16];
        alpha5_decode(block, a);
        for (int i = 0; i < 16; ++i) rgba[i * 4 + 3] = a[i];
    }
}

void bc_encode(const uint8_t rgba[64], Bc f, uint8_t block[16], const uint8_t* from0, const uint8_t* from1) {
    colour_encode(rgba, block + 8, from0 ? from0 + 8 : nullptr, from1 ? from1 + 8 : nullptr);
    uint8_t a[16];
    for (int i = 0; i < 16; ++i) a[i] = rgba[i * 4 + 3];
    if (f == Bc::Dxt3) {
        std::memset(block, 0, 8);
        for (int i = 0; i < 16; ++i) block[i / 2] |= uint8_t(((a[i] * 15 + 127) / 255) << (4 * (i & 1)));
    } else {
        alpha5_encode(a, block);
    }
}

void bc_convert(const uint8_t in[16], Bc from, Bc to, uint8_t out[16]) {
    std::memcpy(out + 8, in + 8, 8);
    if (from == to) { std::memcpy(out, in, 8); return; }
    uint8_t a[16];
    if (from == Bc::Dxt3)
        for (int i = 0; i < 16; ++i) a[i] = uint8_t((in[i / 2] >> (4 * (i & 1)) & 15) * 17);
    else
        alpha5_decode(in, a);
    if (to == Bc::Dxt3) {
        std::memset(out, 0, 8);
        for (int i = 0; i < 16; ++i) out[i / 2] |= uint8_t(((a[i] * 15 + 127) / 255) << (4 * (i & 1)));
    } else {
        alpha5_encode(a, out);
    }
}

}  // namespace customize
