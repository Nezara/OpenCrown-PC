#include "png_io.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <queue>
#include <thread>

#ifdef _WIN32
#include <windows.h>
#endif

namespace dcp::formats {

namespace {

bool fail(std::string* err, const std::string& msg) {
    if (err) *err = msg;
    return false;
}

std::FILE* open_file(const std::string& path, bool write) {
#ifdef _WIN32
    int n = MultiByteToWideChar(CP_UTF8, 0, path.c_str(), -1, nullptr, 0);
    std::wstring w(n ? n - 1 : 0, L'\0');
    if (n > 1) MultiByteToWideChar(CP_UTF8, 0, path.c_str(), -1, w.data(), n);
    return _wfopen(w.c_str(), write ? L"wb" : L"rb");
#else
    return std::fopen(path.c_str(), write ? "wb" : "rb");
#endif
}

// ---- CRC32 / Adler32 ----
const std::array<uint32_t, 256>& crc_table() {
    static const auto t = [] {
        std::array<uint32_t, 256> r{};
        for (uint32_t i = 0; i < 256; ++i) {
            uint32_t c = i;
            for (int k = 0; k < 8; ++k) c = c & 1 ? 0xedb88320u ^ (c >> 1) : c >> 1;
            r[i] = c;
        }
        return r;
    }();
    return t;
}

uint32_t crc32(uint32_t crc, const uint8_t* p, size_t n) {
    const auto& t = crc_table();
    crc = ~crc;
    for (size_t i = 0; i < n; ++i) crc = t[(crc ^ p[i]) & 0xff] ^ (crc >> 8);
    return ~crc;
}

constexpr uint32_t kAdlerBase = 65521;

uint32_t adler32(uint32_t a, const uint8_t* p, size_t n) {
    uint32_t s1 = a & 0xffff, s2 = a >> 16;
    while (n) {
        size_t k = std::min<size_t>(n, 5552);
        n -= k;
        while (k--) { s1 += *p++; s2 += s1; }
        s1 %= kAdlerBase;
        s2 %= kAdlerBase;
    }
    return s1 | s2 << 16;
}

uint32_t adler32_combine(uint32_t a1, uint32_t a2, uint64_t len2) {
    uint32_t rem = uint32_t(len2 % kAdlerBase);
    uint32_t s1 = a1 & 0xffff;
    uint32_t s2 = uint32_t(uint64_t(rem) * s1 % kAdlerBase);
    s1 += (a2 & 0xffff) + kAdlerBase - 1;
    s2 += (a1 >> 16) + (a2 >> 16) + kAdlerBase - rem;
    if (s1 >= kAdlerBase) s1 -= kAdlerBase;
    if (s1 >= kAdlerBase) s1 -= kAdlerBase;
    if (s2 >= 2 * kAdlerBase) s2 -= 2 * kAdlerBase;
    if (s2 >= kAdlerBase) s2 -= kAdlerBase;
    return s1 | s2 << 16;
}

// ---- deflate tables ----
const uint16_t kLenBase[29] = {3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
const uint8_t kLenExtra[29] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
const uint16_t kDistBase[30] = {1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
const uint8_t kDistExtra[30] = {0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};
const uint8_t kClOrder[19] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};

uint32_t reverse_bits(uint32_t c, int len) {
    uint32_t r = 0;
    for (int i = 0; i < len; ++i) r |= ((c >> i) & 1) << (len - 1 - i);
    return r;
}

// ---- inflate ----
struct Huff {
    static constexpr int kFast = 10;
    uint16_t count[16] = {};
    uint16_t sym[320] = {};
    uint16_t fast[1 << kFast] = {};  // (sym << 4) | len, 0 = slow path
};

bool build_huff(Huff& h, const uint8_t* len, int num) {
    std::memset(h.count, 0, sizeof h.count);
    std::memset(h.fast, 0, sizeof h.fast);
    for (int i = 0; i < num; ++i) h.count[len[i]]++;
    h.count[0] = 0;
    int left = 1;
    for (int i = 1; i < 16; ++i) {
        left = (left << 1) - h.count[i];
        if (left < 0) return false;
    }
    uint16_t offs[16] = {}, next[16] = {};
    for (int i = 1; i < 15; ++i) offs[i + 1] = uint16_t(offs[i] + h.count[i]);
    int code = 0;
    for (int l = 1; l < 16; ++l) {  // canonical first codes (RFC 1951 3.2.2); count[0] is 0
        code = (code + h.count[l - 1]) << 1;
        next[l] = uint16_t(code);
    }
    for (int i = 0; i < num; ++i) {
        int l = len[i];
        if (!l) continue;
        h.sym[offs[l]++] = uint16_t(i);
        uint32_t c = next[l]++;
        if (l <= Huff::kFast) {
            uint32_t r = reverse_bits(c, l);
            for (uint32_t j = r; j < (1u << Huff::kFast); j += 1u << l) h.fast[j] = uint16_t(i << 4 | l);
        }
    }
    return true;
}

struct Inflater {
    const uint8_t* p;
    size_t n;
    uint8_t* out;
    size_t cap, pos = 0, ip = 0;
    uint64_t buf = 0;
    int cnt = 0, over = 0;
    bool bad = false;

    void refill() {
        while (cnt <= 56) {
            if (ip < n) buf |= uint64_t(p[ip++]) << cnt;
            else if (++over > 16) { bad = true; return; }
            cnt += 8;
        }
    }
    uint32_t bits(int k) {
        if (cnt < k) refill();
        uint32_t v = uint32_t(buf & ((1ull << k) - 1));
        buf >>= k;
        cnt -= k;
        return v;
    }
    int decode(const Huff& h) {
        if (cnt < 16) refill();
        uint16_t e = h.fast[buf & ((1u << Huff::kFast) - 1)];
        if (e) {
            buf >>= (e & 15);
            cnt -= (e & 15);
            return e >> 4;
        }
        int code = 0, first = 0, index = 0;
        for (int l = 1; l < 16; ++l) {
            code |= int(buf & 1);
            buf >>= 1;
            --cnt;
            int c = h.count[l];
            if (code - c < first) return h.sym[index + (code - first)];
            index += c;
            first = (first + c) << 1;
            code <<= 1;
        }
        bad = true;
        return -1;
    }
    bool codes(const Huff& lit, const Huff& dist) {
        for (;;) {
            int s = decode(lit);
            if (s < 0 || bad) return false;
            if (s < 256) {
                if (pos >= cap) return false;
                out[pos++] = uint8_t(s);
                continue;
            }
            if (s == 256) return true;
            s -= 257;
            if (s >= 29) return false;
            size_t len = kLenBase[s] + bits(kLenExtra[s]);
            int d = decode(dist);
            if (d < 0 || d >= 30) return false;
            size_t back = kDistBase[d] + bits(kDistExtra[d]);
            if (bad || back > pos || pos + len > cap) return false;
            uint8_t* o = out + pos;
            const uint8_t* f = o - back;
            for (size_t i = 0; i < len; ++i) o[i] = f[i];
            pos += len;
        }
    }
    bool run() {
        if (n < 2 || (p[0] & 0x0f) != 8 || ((p[0] << 8) | p[1]) % 31 || (p[1] & 0x20)) return false;
        ip = 2;
        for (int last = 0; !last;) {
            last = int(bits(1));
            int type = int(bits(2));
            if (bad) return false;
            if (type == 0) {
                int drop = cnt & 7;
                bits(drop);
                uint32_t len = bits(16), nlen = bits(16);
                if (bad || (len ^ nlen) != 0xffff || pos + len > cap) return false;
                for (uint32_t i = 0; i < len; ++i) out[pos++] = uint8_t(bits(8));
                if (bad) return false;
            } else if (type == 1) {
                static const auto fixed = [] {
                    std::pair<Huff, Huff> r;
                    uint8_t l[288];
                    for (int i = 0; i < 288; ++i) l[i] = i < 144 ? 8 : i < 256 ? 9 : i < 280 ? 7 : 8;
                    build_huff(r.first, l, 288);
                    for (int i = 0; i < 30; ++i) l[i] = 5;
                    build_huff(r.second, l, 30);
                    return r;
                }();
                if (!codes(fixed.first, fixed.second)) return false;
            } else if (type == 2) {
                int nlen = int(bits(5)) + 257, ndist = int(bits(5)) + 1, ncode = int(bits(4)) + 4;
                if (bad || nlen > 286 || ndist > 30) return false;
                uint8_t l[19] = {};
                for (int i = 0; i < ncode; ++i) l[kClOrder[i]] = uint8_t(bits(3));
                Huff lc;
                if (!build_huff(lc, l, 19)) return false;
                uint8_t ll[320] = {};
                for (int i = 0; i < nlen + ndist;) {
                    int s = decode(lc);
                    if (s < 0 || bad) return false;
                    if (s < 16) { ll[i++] = uint8_t(s); continue; }
                    int rep, val = 0;
                    if (s == 16) {
                        if (!i) return false;
                        val = ll[i - 1];
                        rep = 3 + int(bits(2));
                    } else if (s == 17) rep = 3 + int(bits(3));
                    else rep = 11 + int(bits(7));
                    if (i + rep > nlen + ndist) return false;
                    while (rep--) ll[i++] = uint8_t(val);
                }
                Huff lit, dist;
                if (!build_huff(lit, ll, nlen) || !build_huff(dist, ll + nlen, ndist)) return false;
                if (!codes(lit, dist)) return false;
            } else {
                return false;
            }
        }
        return !bad;
    }
};

// ---- deflate ----
struct BitWriter {
    std::vector<uint8_t> out;
    uint64_t buf = 0;
    int cnt = 0;
    void put(uint32_t v, int k) {
        buf |= uint64_t(v) << cnt;
        cnt += k;
        while (cnt >= 8) {
            out.push_back(uint8_t(buf));
            buf >>= 8;
            cnt -= 8;
        }
    }
    void align() {
        if (cnt) put(0, 8 - cnt);
    }
};

// Code lengths limited to maxlen; at least two codes are always given a length.
void huff_lengths(const uint32_t* freq, int num, int maxlen, uint8_t* len) {
    std::vector<uint32_t> f(freq, freq + num);
    int used = 0;
    for (int i = 0; i < num; ++i) used += f[i] != 0;
    for (int i = 0; used < 2 && i < num; ++i)
        if (!f[i]) f[i] = 1, ++used;
    for (;;) {
        struct Node { uint64_t w; int l, r; };
        std::vector<Node> nodes;
        using E = std::pair<uint64_t, int>;
        std::priority_queue<E, std::vector<E>, std::greater<E>> q;
        for (int i = 0; i < num; ++i)
            if (f[i]) {
                nodes.push_back({f[i], -1, i});
                q.push({f[i], int(nodes.size()) - 1});
            }
        while (q.size() > 1) {
            auto a = q.top(); q.pop();
            auto b = q.top(); q.pop();
            nodes.push_back({a.first + b.first, a.second, b.second});
            q.push({a.first + b.first, int(nodes.size()) - 1});
        }
        std::memset(len, 0, size_t(num));
        int maxl = 0;
        std::vector<std::pair<int, int>> st{{q.top().second, 0}};
        while (!st.empty()) {
            auto [ni, d] = st.back();
            st.pop_back();
            const Node& nd = nodes[ni];
            if (nd.l < 0) {
                len[nd.r] = uint8_t(std::max(d, 1));
                maxl = std::max(maxl, d);
            } else {
                st.push_back({nd.l, d + 1});
                st.push_back({nd.r, d + 1});
            }
        }
        if (maxl <= maxlen) return;
        for (auto& x : f)
            if (x) x = (x >> 1) | 1;
    }
}

void canonical_codes(const uint8_t* len, int num, uint16_t* code) {
    uint16_t count[16] = {}, next[16] = {};
    for (int i = 0; i < num; ++i) count[len[i]]++;
    count[0] = 0;
    int c = 0;
    for (int l = 1; l < 16; ++l) {
        c = (c + count[l - 1]) << 1;
        next[l] = uint16_t(c);
    }
    for (int i = 0; i < num; ++i)
        code[i] = len[i] ? uint16_t(reverse_bits(next[len[i]]++, len[i])) : 0;
}

struct Sym { uint16_t lit; uint16_t dist; };  // dist 0: lit = literal byte; else lit = match length

uint8_t len_code(int len) {
    static const auto t = [] {
        std::array<uint8_t, 259> r{};
        for (int c = 0; c < 29; ++c)
            for (int l = kLenBase[c]; l < (c == 28 ? 259 : kLenBase[c + 1]) && l < 259; ++l) r[l] = uint8_t(c);
        r[258] = 28;
        return r;
    }();
    return t[len];
}

uint8_t dist_code(int d) {
    static const auto t = [] {
        std::vector<uint8_t> r(32769);
        for (int c = 0; c < 30; ++c)
            for (int x = kDistBase[c]; x < (c == 29 ? 32769 : kDistBase[c + 1]); ++x) r[x] = uint8_t(c);
        return r;
    }();
    return t[d];
}

void write_block(BitWriter& bw, const Sym* s, size_t n) {
    uint32_t lf[286] = {}, df[30] = {};
    for (size_t i = 0; i < n; ++i) {
        if (!s[i].dist) lf[s[i].lit]++;
        else {
            lf[257 + len_code(s[i].lit)]++;
            df[dist_code(s[i].dist)]++;
        }
    }
    lf[256] = 1;
    uint8_t ll[286], dl[30];
    huff_lengths(lf, 286, 15, ll);
    huff_lengths(df, 30, 15, dl);
    int nlit = 286, ndist = 30;
    while (nlit > 257 && !ll[nlit - 1]) --nlit;
    while (ndist > 1 && !dl[ndist - 1]) --ndist;
    // code-length sequence with RLE
    std::vector<uint8_t> all(ll, ll + nlit);
    all.insert(all.end(), dl, dl + ndist);
    std::vector<std::pair<uint8_t, uint8_t>> rle;  // (symbol, extra)
    for (size_t i = 0; i < all.size();) {
        uint8_t v = all[i];
        size_t run = 1;
        while (i + run < all.size() && all[i + run] == v) ++run;
        if (v == 0 && run >= 3) {
            size_t r = std::min<size_t>(run, 138);
            rle.push_back(r >= 11 ? std::pair<uint8_t, uint8_t>{18, uint8_t(r - 11)} : std::pair<uint8_t, uint8_t>{17, uint8_t(r - 3)});
            i += r;
        } else if (v != 0 && run >= 4) {
            rle.push_back({v, 0});
            size_t r = std::min<size_t>(run - 1, 6);
            rle.push_back({16, uint8_t(r - 3)});
            i += 1 + r;
        } else {
            rle.push_back({v, 0});
            ++i;
        }
    }
    uint32_t cf[19] = {};
    for (auto& e : rle) cf[e.first]++;
    uint8_t cl[19];
    huff_lengths(cf, 19, 7, cl);
    int ncl = 19;
    while (ncl > 4 && !cl[kClOrder[ncl - 1]]) --ncl;
    uint16_t lcode[286], dcode[30], ccode[19];
    canonical_codes(ll, 286, lcode);
    canonical_codes(dl, 30, dcode);
    canonical_codes(cl, 19, ccode);
    bw.put(2, 2);  // dynamic (the final bit was written by the caller)
    bw.put(uint32_t(nlit - 257), 5);
    bw.put(uint32_t(ndist - 1), 5);
    bw.put(uint32_t(ncl - 4), 4);
    for (int i = 0; i < ncl; ++i) bw.put(cl[kClOrder[i]], 3);
    for (auto& e : rle) {
        bw.put(ccode[e.first], cl[e.first]);
        if (e.first == 16) bw.put(e.second, 2);
        else if (e.first == 17) bw.put(e.second, 3);
        else if (e.first == 18) bw.put(e.second, 7);
    }
    for (size_t i = 0; i < n; ++i) {
        if (!s[i].dist) {
            bw.put(lcode[s[i].lit], ll[s[i].lit]);
        } else {
            int lc = len_code(s[i].lit), dc = dist_code(s[i].dist);
            bw.put(lcode[257 + lc], ll[257 + lc]);
            if (kLenExtra[lc]) bw.put(uint32_t(s[i].lit - kLenBase[lc]), kLenExtra[lc]);
            bw.put(dcode[dc], dl[dc]);
            if (kDistExtra[dc]) bw.put(uint32_t(s[i].dist - kDistBase[dc]), kDistExtra[dc]);
        }
    }
    bw.put(lcode[256], ll[256]);
}

// Compresses one independent piece as non-final blocks ending byte aligned (empty stored block).
std::vector<uint8_t> deflate_piece(const uint8_t* d, size_t n) {
    constexpr int kHashBits = 16, kWindow = 32768, kMaxChain = 24, kNice = 258;
    std::vector<int32_t> head(1 << kHashBits, -1), prev(n, -1);
    auto hash = [&](size_t i) {
        uint32_t v;
        std::memcpy(&v, d + i, 4);
        return (v * 2654435761u) >> (32 - kHashBits);
    };
    auto insert = [&](size_t i) {
        if (i + 4 > n) return;
        uint32_t h = hash(i);
        prev[i] = head[h];
        head[h] = int32_t(i);
    };
    std::vector<Sym> syms;
    syms.reserve(1 << 16);
    BitWriter bw;
    auto flush = [&] {
        if (syms.empty()) return;
        bw.put(0, 1);
        write_block(bw, syms.data(), syms.size());
        syms.clear();
    };
    size_t i = 0;
    while (i < n) {
        int best = 0, bdist = 0;
        if (i + 4 <= n) {
            uint32_t h = hash(i);
            int32_t c = head[h];
            const size_t maxlen = std::min<size_t>(258, n - i);
            for (int chain = 0; c >= 0 && chain < kMaxChain; ++chain, c = prev[c]) {
                size_t dist = i - size_t(c);
                if (dist > kWindow) break;
                if (d[c + best] != d[i + best] || std::memcmp(d + c, d + i, 4)) continue;
                size_t l = 4;
                while (l < maxlen && d[c + l] == d[i + l]) ++l;
                if (int(l) > best) {
                    best = int(l);
                    bdist = int(dist);
                    if (best >= kNice || size_t(best) == maxlen) break;
                }
            }
            prev[i] = head[h];
            head[h] = int32_t(i);
        }
        if (best >= 4) {
            syms.push_back({uint16_t(best), uint16_t(bdist)});
            size_t end = i + size_t(best);
            if (best <= 32)
                for (size_t k = i + 1; k < end; ++k) insert(k);
            else
                for (size_t k = end - 3; k < end; ++k) insert(k);
            i = end;
        } else {
            syms.push_back({d[i], 0});
            ++i;
        }
        if (syms.size() >= (1 << 16)) flush();
    }
    flush();
    bw.put(0, 3);  // empty stored block: byte align
    bw.align();
    bw.put(0, 16);
    bw.put(0xffff, 16);
    return std::move(bw.out);
}

uint8_t paeth(int a, int b, int c) {
    int p = a + b - c, pa = std::abs(p - a), pb = std::abs(p - b), pc = std::abs(p - c);
    return uint8_t(pa <= pb && pa <= pc ? a : pb <= pc ? b : c);
}

// Filters rows [y0, y1) of an RGBA image into PNG scanlines (filter byte + row), picking the cheapest filter.
void filter_rows(const Image& img, int y0, int y1, std::vector<uint8_t>& out) {
    const size_t stride = size_t(img.w) * 4;
    out.resize((stride + 1) * size_t(y1 - y0));
    std::vector<uint8_t> cand[5];
    for (auto& c : cand) c.resize(stride);
    std::vector<uint8_t> zero(stride, 0);
    for (int y = y0; y < y1; ++y) {
        const uint8_t* row = img.rgba.data() + size_t(y) * stride;
        const uint8_t* up = y ? row - stride : zero.data();
        uint8_t* dst = out.data() + size_t(y - y0) * (stride + 1);
        bool blank = true;
        for (size_t x = 0; x < stride && blank; ++x) blank = row[x] == 0 && up[x] == 0;
        if (blank) {
            dst[0] = 0;
            std::memset(dst + 1, 0, stride);
            continue;
        }
        uint64_t best = UINT64_MAX;
        int bf = 0;
        for (int f = 0; f < 5; ++f) {
            uint8_t* c = cand[f].data();
            uint64_t sum = 0;
            for (size_t x = 0; x < stride; ++x) {
                int a = x >= 4 ? row[x - 4] : 0, b = up[x], cc = x >= 4 ? up[x - 4] : 0;
                uint8_t v = row[x];
                switch (f) {
                    case 1: v = uint8_t(v - a); break;
                    case 2: v = uint8_t(v - b); break;
                    case 3: v = uint8_t(v - ((a + b) >> 1)); break;
                    case 4: v = uint8_t(v - paeth(a, b, cc)); break;
                    default: break;
                }
                c[x] = v;
                sum += v < 128 ? v : 256 - v;
            }
            if (sum < best) { best = sum; bf = f; }
        }
        dst[0] = uint8_t(bf);
        std::memcpy(dst + 1, cand[bf].data(), stride);
    }
}

void put_be32(std::vector<uint8_t>& v, uint32_t x) {
    for (int s = 24; s >= 0; s -= 8) v.push_back(uint8_t(x >> s));
}

void put_chunk(std::vector<uint8_t>& f, const char* type, const uint8_t* data, size_t n) {
    put_be32(f, uint32_t(n));
    size_t at = f.size();
    f.insert(f.end(), type, type + 4);
    f.insert(f.end(), data, data + n);
    put_be32(f, crc32(0, f.data() + at, n + 4));
}

uint32_t be32(const uint8_t* p) { return uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | p[3]; }

}  // namespace

std::vector<uint8_t> png_encode(const Image& img) {
    const size_t stride = size_t(img.w) * 4 + 1;
    const int rows_per = std::max(1, int((1u << 20) / stride));
    const int pieces = img.h ? (img.h + rows_per - 1) / rows_per : 0;
    std::vector<std::vector<uint8_t>> comp(static_cast<size_t>(pieces));
    std::vector<uint32_t> adl(static_cast<size_t>(pieces));
    std::atomic<int> next{0};
    auto work = [&] {
        std::vector<uint8_t> raw;
        for (int k; (k = next++) < pieces;) {
            int y0 = k * rows_per, y1 = std::min(img.h, y0 + rows_per);
            filter_rows(img, y0, y1, raw);
            adl[size_t(k)] = adler32(1, raw.data(), raw.size());
            comp[size_t(k)] = deflate_piece(raw.data(), raw.size());
        }
    };
    unsigned nt = std::clamp(std::thread::hardware_concurrency(), 1u, 16u);
    std::vector<std::thread> th;
    for (unsigned t = 1; t < nt; ++t) th.emplace_back(work);
    work();
    for (auto& t : th) t.join();

    std::vector<uint8_t> z{0x78, 0x01};
    uint32_t adler = 1;
    for (int k = 0; k < pieces; ++k) {
        z.insert(z.end(), comp[size_t(k)].begin(), comp[size_t(k)].end());
        int y0 = k * rows_per, y1 = std::min(img.h, y0 + rows_per);
        adler = adler32_combine(adler, adl[size_t(k)], uint64_t(y1 - y0) * stride);
        std::vector<uint8_t>().swap(comp[size_t(k)]);
    }
    z.push_back(0x03);  // final fixed block, end of block only
    z.push_back(0x00);
    put_be32(z, adler);

    std::vector<uint8_t> f{0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n'};
    uint8_t ihdr[13];
    for (int s = 0; s < 4; ++s) ihdr[s] = uint8_t(uint32_t(img.w) >> (24 - 8 * s)), ihdr[4 + s] = uint8_t(uint32_t(img.h) >> (24 - 8 * s));
    ihdr[8] = 8; ihdr[9] = 6; ihdr[10] = ihdr[11] = ihdr[12] = 0;
    put_chunk(f, "IHDR", ihdr, 13);
    constexpr size_t kIdat = 8u << 20;
    for (size_t at = 0; at < z.size(); at += kIdat) put_chunk(f, "IDAT", z.data() + at, std::min(kIdat, z.size() - at));
    put_chunk(f, "IEND", nullptr, 0);
    return f;
}

bool png_write(const std::string& path, const Image& img, std::string* err) {
    if (img.w <= 0 || img.h <= 0 || img.rgba.size() != size_t(img.w) * img.h * 4) return fail(err, "empty or inconsistent image");
    auto f = png_encode(img);
    std::FILE* fp = open_file(path, true);
    if (!fp) return fail(err, "cannot write " + path);
    bool ok = std::fwrite(f.data(), 1, f.size(), fp) == f.size();
    ok = std::fclose(fp) == 0 && ok;
    return ok ? true : fail(err, "write failed: " + path);
}

bool png_decode(const std::vector<uint8_t>& file, Image& out, std::string* err) {
    static const uint8_t kSig[8] = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n'};
    if (file.size() < 8 || std::memcmp(file.data(), kSig, 8)) return fail(err, "not a PNG file");
    uint32_t w = 0, h = 0;
    int depth = 0, ctype = -1;
    bool have_hdr = false;
    std::vector<uint8_t> idat, plte, trns;
    for (size_t at = 8;;) {
        if (at + 12 > file.size()) return fail(err, "PNG is truncated");
        uint32_t n = be32(&file[at]);
        if (n > file.size() - at - 12) return fail(err, "PNG is truncated");
        const uint8_t* type = &file[at + 4];
        const uint8_t* d = &file[at + 8];
        if (crc32(0, type, n + 4) != be32(d + n)) return fail(err, "PNG is damaged (CRC mismatch)");
        if (!std::memcmp(type, "IHDR", 4)) {
            if (n < 13) return fail(err, "bad PNG header");
            w = be32(d); h = be32(d + 4); depth = d[8]; ctype = d[9];
            if (d[10] || d[11]) return fail(err, "unsupported PNG compression / filter method");
            if (d[12]) return fail(err, "interlaced PNGs are not supported; save the image without interlacing");
            have_hdr = true;
        } else if (!std::memcmp(type, "PLTE", 4)) plte.assign(d, d + n);
        else if (!std::memcmp(type, "tRNS", 4)) trns.assign(d, d + n);
        else if (!std::memcmp(type, "IDAT", 4)) idat.insert(idat.end(), d, d + n);
        else if (!std::memcmp(type, "IEND", 4)) break;
        at += 12 + n;
    }
    if (!have_hdr || !w || !h) return fail(err, "PNG has no header");
    if (uint64_t(w) * h > (1ull << 28)) return fail(err, "PNG is too large");
    int ch = 0;
    switch (ctype) {
        case 0: ch = 1; break;
        case 2: ch = 3; break;
        case 3: ch = 1; break;
        case 4: ch = 2; break;
        case 6: ch = 4; break;
        default: return fail(err, "unknown PNG colour type");
    }
    bool depth_ok = (ctype == 0 && (depth == 1 || depth == 2 || depth == 4 || depth == 8 || depth == 16)) ||
                    (ctype == 3 && (depth == 1 || depth == 2 || depth == 4 || depth == 8)) ||
                    ((ctype == 2 || ctype == 4 || ctype == 6) && (depth == 8 || depth == 16));
    if (!depth_ok) return fail(err, "unsupported PNG bit depth");
    if (ctype == 3 && plte.empty()) return fail(err, "palette PNG without palette");
    const size_t stride = (size_t(w) * ch * depth + 7) / 8;
    const size_t bpp = std::max<size_t>(1, size_t(ch) * depth / 8);
    std::vector<uint8_t> raw((stride + 1) * h);
    Inflater inf{idat.data(), idat.size(), raw.data(), raw.size()};
    if (!inf.run() || inf.pos != raw.size()) return fail(err, "PNG pixel data is damaged");
    // unfilter in place
    for (uint32_t y = 0; y < h; ++y) {
        uint8_t* row = raw.data() + size_t(y) * (stride + 1);
        uint8_t f = row[0];
        uint8_t* r = row + 1;
        const uint8_t* up = y ? r - (stride + 1) : nullptr;
        if (f > 4) return fail(err, "PNG has a bad row filter");
        for (size_t x = 0; x < stride; ++x) {
            int a = x >= bpp ? r[x - bpp] : 0, b = up ? up[x] : 0, c = (up && x >= bpp) ? up[x - bpp] : 0;
            switch (f) {
                case 1: r[x] = uint8_t(r[x] + a); break;
                case 2: r[x] = uint8_t(r[x] + b); break;
                case 3: r[x] = uint8_t(r[x] + ((a + b) >> 1)); break;
                case 4: r[x] = uint8_t(r[x] + paeth(a, b, c)); break;
                default: break;
            }
        }
    }
    out.w = int(w);
    out.h = int(h);
    out.rgba.assign(size_t(w) * h * 4, 0);
    auto sample = [&](const uint8_t* r, size_t idx) -> int {  // idx-th sample of the row (sub-byte / 8 / 16 bit)
        if (depth == 8) return r[idx];
        if (depth == 16) return r[idx * 2];
        size_t bit = idx * size_t(depth);
        return (r[bit >> 3] >> (8 - depth - int(bit & 7))) & ((1 << depth) - 1);
    };
    auto sample16 = [&](const uint8_t* r, size_t idx) -> int { return depth == 16 ? (r[idx * 2] << 8 | r[idx * 2 + 1]) : sample(r, idx); };
    const int maxv = (1 << depth) - 1;
    for (uint32_t y = 0; y < h; ++y) {
        const uint8_t* r = raw.data() + size_t(y) * (stride + 1) + 1;
        uint8_t* o = out.rgba.data() + size_t(y) * w * 4;
        for (uint32_t x = 0; x < w; ++x, o += 4) {
            switch (ctype) {
                case 0: {
                    int v = sample(r, x);
                    uint8_t g = depth == 16 ? uint8_t(v) : uint8_t(v * 255 / maxv);
                    o[0] = o[1] = o[2] = g;
                    o[3] = 255;
                    if (trns.size() >= 2 && sample16(r, x) == (trns[0] << 8 | trns[1])) o[3] = 0;
                    break;
                }
                case 2:
                    for (int k = 0; k < 3; ++k) o[k] = uint8_t(sample(r, size_t(x) * 3 + k));
                    o[3] = 255;
                    if (trns.size() >= 6 && sample16(r, size_t(x) * 3) == (trns[0] << 8 | trns[1]) &&
                        sample16(r, size_t(x) * 3 + 1) == (trns[2] << 8 | trns[3]) &&
                        sample16(r, size_t(x) * 3 + 2) == (trns[4] << 8 | trns[5]))
                        o[3] = 0;
                    break;
                case 3: {
                    size_t i = size_t(sample(r, x));
                    if (i * 3 + 2 >= plte.size()) return fail(err, "PNG palette index out of range");
                    o[0] = plte[i * 3]; o[1] = plte[i * 3 + 1]; o[2] = plte[i * 3 + 2];
                    o[3] = i < trns.size() ? trns[i] : 255;
                    break;
                }
                case 4:
                    o[0] = o[1] = o[2] = uint8_t(sample(r, size_t(x) * 2));
                    o[3] = uint8_t(sample(r, size_t(x) * 2 + 1));
                    break;
                case 6:
                    for (int k = 0; k < 4; ++k) o[k] = uint8_t(sample(r, size_t(x) * 4 + k));
                    break;
            }
        }
    }
    return true;
}

bool png_read(const std::string& path, Image& out, std::string* err) {
    std::FILE* fp = open_file(path, false);
    if (!fp) return fail(err, "cannot open " + path);
    std::vector<uint8_t> f;
    uint8_t buf[1 << 16];
    for (size_t n; (n = std::fread(buf, 1, sizeof buf, fp)) > 0;) f.insert(f.end(), buf, buf + n);
    std::fclose(fp);
    return png_decode(f, out, err);
}

}  // namespace dcp::formats
