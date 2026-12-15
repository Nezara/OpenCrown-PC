#include "psd.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <set>
#include <stdexcept>

namespace dcp::sprite::psd {

namespace {

std::FILE* open_file(const std::string& path, bool write) {
    return std::fopen(path.c_str(), write ? "wb" : "rb");  // UTF-8 paths as they are
}

struct Out {
    std::vector<uint8_t> b;
    void u8(uint8_t v) { b.push_back(v); }
    void u16(uint16_t v) { u8(uint8_t(v >> 8)), u8(uint8_t(v)); }
    void u32(uint32_t v) { u16(uint16_t(v >> 16)), u16(uint16_t(v)); }
    void str(const char* s) { b.insert(b.end(), s, s + std::strlen(s)); }
    void bytes(const std::vector<uint8_t>& v) { b.insert(b.end(), v.begin(), v.end()); }
    void put32_at(size_t at, uint32_t v) { for (int k = 0; k < 4; ++k) b[at + k] = uint8_t(v >> (24 - 8 * k)); }
};

void packbits(const uint8_t* p, int n, std::vector<uint8_t>& out) {
    int i = 0;
    while (i < n) {
        int run = 1;
        while (i + run < n && run < 128 && p[i + run] == p[i]) ++run;
        if (run >= 3) {
            out.push_back(uint8_t(1 - run));
            out.push_back(p[i]);
            i += run;
            continue;
        }
        int lit = 0;
        while (i + lit < n && lit < 128) {
            if (i + lit + 2 < n && p[i + lit] == p[i + lit + 1] && p[i + lit] == p[i + lit + 2]) break;
            ++lit;
        }
        out.push_back(uint8_t(lit - 1));
        out.insert(out.end(), p + i, p + i + lit);
        i += lit;
    }
}

// One channel of w x h, channel c of RGBA: RLE rows. Returns counts + data (no compression word).
void rle_channel(const std::vector<uint8_t>& rgba, int w, int h, int c, std::vector<uint16_t>& counts, std::vector<uint8_t>& data) {
    std::vector<uint8_t> row(static_cast<size_t>(w));
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) row[size_t(x)] = rgba[(size_t(y) * w + x) * 4 + c];
        size_t before = data.size();
        packbits(row.data(), w, data);
        counts.push_back(uint16_t(data.size() - before));
    }
}

std::vector<uint8_t> utf8_to_utf16be(const std::string& s) {  // invalid UTF-8 -> U+FFFD; above U+FFFF -> surrogate pair
    std::vector<uint8_t> o;
    auto put = [&](uint32_t u) { o.push_back(uint8_t(u >> 8)), o.push_back(uint8_t(u)); };
    const auto* p = reinterpret_cast<const unsigned char*>(s.data());
    const size_t n = s.size();
    for (size_t i = 0; i < n;) {
        const unsigned char c = p[i];
        const int len = c < 0x80 ? 1 : (c & 0xe0) == 0xc0 ? 2 : (c & 0xf0) == 0xe0 ? 3 : (c & 0xf8) == 0xf0 ? 4 : 0;
        uint32_t u = len == 1 ? c : len == 2 ? c & 0x1fu : len == 3 ? c & 0x0fu : c & 0x07u;
        bool ok = len > 0 && i + size_t(len) <= n;
        for (int k = 1; ok && k < len; ++k) {
            if ((p[i + k] & 0xc0) != 0x80) ok = false;
            else u = u << 6 | (p[i + k] & 0x3fu);
        }
        static const uint32_t kMin[5] = {0, 0, 0x80, 0x800, 0x10000};
        if (ok && (u < kMin[len] || u > 0x10ffff || (u >= 0xd800 && u <= 0xdfff))) ok = false;  // overlong / out of range
        if (!ok) { put(0xfffd); ++i; continue; }
        i += size_t(len);
        if (u >= 0x10000) u -= 0x10000, put(0xd800 | u >> 10), put(0xdc00 | (u & 0x3ff));
        else put(u);
    }
    return o;
}

std::string utf16be_to_utf8(const uint8_t* p, size_t chars) {  // lone surrogates -> U+FFFD
    std::string s;
    auto unit = [&](size_t i) { return uint32_t(p[2 * i] << 8 | p[2 * i + 1]); };
    for (size_t i = 0; i < chars; ++i) {
        uint32_t u = unit(i);
        if (u >= 0xd800 && u <= 0xdbff && i + 1 < chars && unit(i + 1) >= 0xdc00 && unit(i + 1) <= 0xdfff)
            u = 0x10000 + ((u - 0xd800) << 10) + (unit(++i) - 0xdc00);
        else if (u >= 0xd800 && u <= 0xdfff)
            u = 0xfffd;
        if (u < 0x80) s += char(u);
        else if (u < 0x800) s += char(0xc0 | u >> 6), s += char(0x80 | (u & 0x3f));
        else if (u < 0x10000) s += char(0xe0 | u >> 12), s += char(0x80 | (u >> 6 & 0x3f)), s += char(0x80 | (u & 0x3f));
        else s += char(0xf0 | u >> 18), s += char(0x80 | (u >> 12 & 0x3f)), s += char(0x80 | (u >> 6 & 0x3f)), s += char(0x80 | (u & 0x3f));
    }
    return s;
}

struct In {
    const uint8_t* p;
    size_t n, pos = 0;
    void need(size_t k) const {
        if (pos + k > n) throw std::runtime_error("the PSD file is truncated or damaged");
    }
    uint8_t u8() { need(1); return p[pos++]; }
    uint16_t u16() { need(2); uint16_t v = uint16_t(p[pos] << 8 | p[pos + 1]); pos += 2; return v; }
    uint32_t u32() { need(4); uint32_t v = uint32_t(p[pos]) << 24 | uint32_t(p[pos + 1]) << 16 | uint32_t(p[pos + 2]) << 8 | p[pos + 3]; pos += 4; return v; }
    int32_t i32() { return int32_t(u32()); }
    std::string tag() { need(4); std::string s(reinterpret_cast<const char*>(p + pos), 4); pos += 4; return s; }
    void skip(size_t k) { need(k); pos += k; }
};

// Decodes one channel (compression word first) of w x h into dst (stride 4, channel offset applied by caller).
bool read_channel(In& in, size_t end, int w, int h, uint8_t* dst) {
    uint16_t comp = in.u16();
    if (comp == 0) {
        if (in.pos + size_t(w) * h > end) return false;
        for (size_t i = 0; i < size_t(w) * h; ++i) dst[i * 4] = in.p[in.pos + i];
        return true;
    }
    if (comp != 1) return false;
    std::vector<uint16_t> counts(static_cast<size_t>(h));
    for (auto& c : counts) c = in.u16();
    for (int y = 0; y < h; ++y) {
        size_t at = in.pos, stop = at + counts[size_t(y)];
        if (stop > end) return false;
        int x = 0;
        while (at < stop && x < w) {
            int8_t k = int8_t(in.p[at++]);
            if (k >= 0) {
                for (int j = 0; j <= k && at < stop && x < w; ++j) dst[(size_t(y) * w + x++) * 4] = in.p[at++];
            } else if (k != -128) {
                if (at >= stop) return false;
                uint8_t v = in.p[at++];
                for (int j = 0; j < 1 - k && x < w; ++j) dst[(size_t(y) * w + x++) * 4] = v;
            }
        }
        in.pos = stop;
    }
    return true;
}

const std::set<std::string> kAdjust = {"SoCo", "GdFl", "PtFl", "brit", "levl", "curv", "expA", "vibA", "hue ", "hue2", "blnc",
                                       "blwh", "phfl", "mixr", "clrL", "nvrt", "post", "thrs", "grdm", "selc"};

void parse_layer_info(In& in, size_t end, Doc& d) {
    int16_t cnt = int16_t(in.u16());
    int n = std::abs(int(cnt));
    struct Ch { int16_t id; uint32_t len; };
    std::vector<std::vector<Ch>> chans(static_cast<size_t>(n));
    std::vector<Layer>& L = d.layers;
    size_t first = L.size();
    std::vector<uint8_t> flags_v(static_cast<size_t>(n)), clip_v(static_cast<size_t>(n));
    for (int i = 0; i < n; ++i) {
        Layer l;
        l.top = in.i32(), l.left = in.i32(), l.bottom = in.i32(), l.right = in.i32();
        int nch = in.u16();
        for (int c = 0; c < nch; ++c) {
            int16_t id = int16_t(in.u16());
            uint32_t len = in.u32();
            chans[size_t(i)].push_back({id, len});
        }
        if (in.tag() != "8BIM") throw std::runtime_error("the PSD layer records are damaged");
        std::string blend = in.tag();
        l.opacity = in.u8();
        clip_v[size_t(i)] = in.u8();
        uint8_t flags = in.u8();
        l.hidden = flags & 2;
        in.u8();
        uint32_t extra = in.u32();
        size_t xend = in.pos + extra;
        in.need(extra);
        uint32_t mlen = in.u32();
        in.skip(mlen);
        bool mask = mlen > 0;
        uint32_t blen = in.u32();
        in.skip(blen);
        uint8_t nl = in.u8();
        in.need(nl);
        l.name.assign(reinterpret_cast<const char*>(in.p + in.pos), nl);
        in.pos += nl;
        while ((1 + nl) % 4 && in.pos < xend) ++nl, ++in.pos;
        bool text = false, adjust = false, section = false;
        while (in.pos + 12 <= xend) {
            std::string sig = in.tag();
            if (sig != "8BIM" && sig != "8B64") {
                in.pos -= 3;  // odd padding before the next block
                continue;
            }
            std::string key = in.tag();
            uint32_t len = in.u32();
            size_t bend = std::min(in.pos + len, xend);
            if (key == "luni" && len >= 4) {
                uint32_t chars = in.u32();
                if (in.pos + size_t(chars) * 2 <= bend) l.name = utf16be_to_utf8(in.p + in.pos, chars);
            } else if ((key == "lsct" || key == "lsdk") && len >= 4) {
                uint32_t t = in.u32();
                section = t >= 1 && t <= 3;
                if (section) l.section = int(t);
            } else if (key == "TySh" || key == "tySh") {
                text = true;
            } else if (kAdjust.count(key)) {
                adjust = true;
            }
            in.pos = bend;
        }
        in.pos = xend;
        if (section) l.pixels = false;
        else if (adjust) {
            l.pixels = false;
            d.warnings.push_back("Layer '" + l.name + "' is an adjustment / fill layer; it is ignored (merge it into a pixel layer).");
        } else {
            if (text) d.warnings.push_back("Layer '" + l.name + "' is a text layer; only its pixels are used (rasterise it to be sure).");
            if (mask) d.warnings.push_back("Layer '" + l.name + "' has a mask; it is ignored (apply the mask first).");
            if (blend != "norm" && blend != "pass")
                d.warnings.push_back("Layer '" + l.name + "' uses blend mode '" + blend + "'; it is treated as Normal.");
            if (clip_v[size_t(i)]) d.warnings.push_back("Layer '" + l.name + "' is a clipping layer; clipping is ignored.");
        }
        flags_v[size_t(i)] = flags;
        L.push_back(std::move(l));
    }
    for (int i = 0; i < n; ++i) {
        Layer& l = L[first + size_t(i)];
        const int w = std::max(0, l.width()), h = std::max(0, l.height());
        bool usable = l.pixels && w > 0 && h > 0;
        if (usable) l.rgba.assign(size_t(w) * h * 4, 255);
        bool has_alpha = false;
        for (const auto& ch : chans[size_t(i)]) {
            size_t cend = in.pos + ch.len;
            in.need(ch.len);
            if (usable && ch.len >= 2 && ch.id >= -1 && ch.id <= 2) {
                int off = ch.id == -1 ? 3 : ch.id;
                has_alpha |= ch.id == -1;
                In sub{in.p, cend, in.pos};
                if (!read_channel(sub, cend, w, h, l.rgba.data() + off)) {
                    d.warnings.push_back("Layer '" + l.name + "' uses ZIP or damaged channel data; it is ignored (save with RLE compression).");
                    usable = false;
                }
            }
            in.pos = cend;
        }
        (void)has_alpha;
        if (!usable) {
            l.rgba.clear();
            if (w > 0 && h > 0) l.pixels = false;
        }
    }
    (void)end;
}

}  // namespace

std::vector<uint8_t> encode(const Doc& d) {
    Out o;
    o.str("8BPS");
    o.u16(1);
    for (int i = 0; i < 6; ++i) o.u8(0);
    o.u16(4);
    o.u32(uint32_t(d.h));
    o.u32(uint32_t(d.w));
    o.u16(8);
    o.u16(3);
    o.u32(0);  // colour mode data
    o.u32(0);  // image resources
    size_t lm_at = o.b.size();
    o.u32(0);  // layer and mask info length (patched)
    size_t li_at = o.b.size();
    o.u32(0);  // layer info length (patched)
    o.u16(uint16_t(-int16_t(d.layers.size())));  // negative: first alpha channel = merged transparency
    struct Enc { std::vector<std::vector<uint8_t>> ch; };
    std::vector<Enc> enc(d.layers.size());
    for (size_t i = 0; i < d.layers.size(); ++i) {
        const Layer& l = d.layers[i];
        const int w = l.width(), h = l.height();
        static const int order[4] = {3, 0, 1, 2};  // alpha (-1), R, G, B
        for (int k = 0; k < 4; ++k) {
            std::vector<uint8_t> c;
            if (w <= 0 || h <= 0) {
                c = {0, 0};
            } else {
                std::vector<uint16_t> counts;
                std::vector<uint8_t> data;
                rle_channel(l.rgba, w, h, order[k], counts, data);
                c = {0, 1};
                for (uint16_t v : counts) c.push_back(uint8_t(v >> 8)), c.push_back(uint8_t(v));
                c.insert(c.end(), data.begin(), data.end());
            }
            enc[i].ch.push_back(std::move(c));
        }
        o.u32(uint32_t(l.top)), o.u32(uint32_t(l.left)), o.u32(uint32_t(l.bottom)), o.u32(uint32_t(l.right));
        o.u16(4);
        static const int16_t ids[4] = {-1, 0, 1, 2};
        for (int k = 0; k < 4; ++k) o.u16(uint16_t(ids[k])), o.u32(uint32_t(enc[i].ch[size_t(k)].size()));
        o.str("8BIM");
        o.str("norm");
        o.u8(l.opacity);
        o.u8(0);
        o.u8(uint8_t(0x08 | (l.hidden ? 0x02 : 0)));
        o.u8(0);
        Out x;
        x.u32(0);  // mask
        x.u32(0);  // blending ranges
        std::string nm;
        for (unsigned char ch : l.name) {
            if (ch < 0x80) nm += char(ch);
            else if (ch >= 0xC0) nm += '-';  // one '-' per non-ASCII character
        }
        nm = nm.substr(0, 255);
        x.u8(uint8_t(nm.size()));
        x.str(nm.c_str());
        while ((x.b.size() - 8) % 4) x.u8(0);  // pascal string padded to 4
        auto u16s = utf8_to_utf16be(l.name);
        x.str("8BIM");
        x.str("luni");
        x.u32(uint32_t(4 + u16s.size() + (u16s.size() % 4 ? 2 : 0)));
        x.u32(uint32_t(u16s.size() / 2));
        x.bytes(u16s);
        if (u16s.size() % 4) x.u16(0);
        if (l.section) {
            x.str("8BIM");
            x.str("lsct");
            x.u32(12);
            x.u32(uint32_t(l.section));
            x.str("8BIM");
            x.str(l.section == 3 ? "norm" : "pass");
        }
        o.u32(uint32_t(x.b.size()));
        o.bytes(x.b);
    }
    for (const auto& e : enc)
        for (const auto& c : e.ch) o.bytes(c);
    if ((o.b.size() - li_at - 4) % 2) o.u8(0);
    o.put32_at(li_at, uint32_t(o.b.size() - li_at - 4));
    o.u32(0);  // global layer mask info
    o.put32_at(lm_at, uint32_t(o.b.size() - lm_at - 4));
    // merged image: RLE, all row counts first, channels R, G, B, A
    o.u16(1);
    std::vector<uint16_t> counts;
    std::vector<uint8_t> data;
    std::vector<uint8_t> matted = d.composite;  // Photoshop stores the merged colours blended with white
    for (size_t i = 0; i < matted.size(); i += 4) {
        const int a = matted[i + 3];
        for (int k = 0; k < 3; ++k) matted[i + k] = uint8_t((matted[i + k] * a + 255 * (255 - a) + 127) / 255);
    }
    for (int c = 0; c < 4; ++c) rle_channel(matted, d.w, d.h, c, counts, data);
    for (uint16_t v : counts) o.u16(v);
    o.bytes(data);
    return std::move(o.b);
}

bool decode(const std::vector<uint8_t>& file, Doc& d, std::string* err) {
    try {
        In in{file.data(), file.size()};
        if (in.tag() != "8BPS") throw std::runtime_error("not a Photoshop (.psd) file");
        uint16_t ver = in.u16();
        if (ver == 2) throw std::runtime_error("large document (.psb) files are not supported; save as .psd");
        if (ver != 1) throw std::runtime_error("unknown PSD version");
        in.skip(6);
        int channels = in.u16();
        d.h = int(in.u32());
        d.w = int(in.u32());
        int depth = in.u16(), mode = in.u16();
        if (depth != 8) throw std::runtime_error("the PSD is " + std::to_string(depth) + "-bit; save it as 8 bits per channel");
        if (mode != 3) throw std::runtime_error("the PSD is not in RGB colour mode; switch it to RGB, 8 bits per channel");
        in.skip(in.u32());
        in.skip(in.u32());
        uint32_t lm = in.u32();
        size_t lm_end = in.pos + lm;
        in.need(lm);
        if (lm >= 4) {
            uint32_t li = in.u32();
            size_t li_end = in.pos + li;
            if (li >= 2) parse_layer_info(in, li_end, d);
            in.pos = li_end;
            if (in.pos + 4 <= lm_end) in.skip(std::min<size_t>(in.u32(), lm_end - in.pos));
            while (in.pos + 12 <= lm_end) {  // additional layer information (16 / 32-bit layers live here)
                std::string sig = in.tag();
                if (sig != "8BIM" && sig != "8B64") break;
                std::string key = in.tag();
                uint32_t len = in.u32();
                size_t bend = std::min(in.pos + len, lm_end);
                if (key == "Layr" && d.layers.empty()) parse_layer_info(in, bend, d);
                else if (key == "Lr16" || key == "Lr32") d.warnings.push_back("16 / 32-bit layers found; save as 8 bits per channel.");
                in.pos = bend + (len & 1 && bend < lm_end ? 1 : 0);
            }
        }
        in.pos = lm_end;
        if (in.pos + 2 <= file.size()) {
            uint16_t comp = in.u16();
            d.composite.assign(size_t(d.w) * d.h * 4, 255);
            bool ok = comp == 0 || comp == 1;
            std::vector<uint16_t> counts;
            if (comp == 1)
                for (int i = 0; i < channels * d.h; ++i) counts.push_back(in.u16());
            for (int c = 0; c < channels && c < 4 && ok; ++c) {
                for (int y = 0; y < d.h && ok; ++y) {
                    uint8_t* dst = d.composite.data() + size_t(y) * d.w * 4 + c;
                    if (comp == 0) {
                        in.need(size_t(d.w));
                        for (int x = 0; x < d.w; ++x) dst[size_t(x) * 4] = in.p[in.pos + size_t(x)];
                        in.pos += size_t(d.w);
                    } else {
                        size_t stop = in.pos + counts[size_t(c * d.h + y)];
                        in.need(stop - in.pos);
                        In row{in.p, stop, in.pos};
                        int x = 0;
                        while (row.pos < stop && x < d.w) {
                            int8_t k = int8_t(row.p[row.pos++]);
                            if (k >= 0) for (int j = 0; j <= k && row.pos < stop && x < d.w; ++j) dst[size_t(x++) * 4] = row.p[row.pos++];
                            else if (k != -128 && row.pos < stop) {
                                uint8_t v = row.p[row.pos++];
                                for (int j = 0; j < 1 - k && x < d.w; ++j) dst[size_t(x++) * 4] = v;
                            }
                        }
                        in.pos = stop;
                    }
                }
            }
            if (!ok) d.composite.clear();
            if (channels >= 4)  // undo the white matte
                for (size_t i = 0; i < d.composite.size(); i += 4) {
                    const int a = d.composite[i + 3];
                    for (int k = 0; k < 3; ++k)
                        d.composite[i + k] = a ? uint8_t(std::clamp((int(d.composite[i + k]) * 255 - 255 * (255 - a) + a / 2) / a, 0, 255)) : 0;
                }
        }
        return true;
    } catch (const std::exception& e) {
        if (err) *err = e.what();
        return false;
    }
}

bool write(const std::string& path, const Doc& d, std::string* err) {
    auto b = encode(d);
    std::FILE* f = open_file(path, true);
    if (!f) {
        if (err) *err = "cannot write " + path;
        return false;
    }
    bool ok = std::fwrite(b.data(), 1, b.size(), f) == b.size();
    ok = std::fclose(f) == 0 && ok;
    if (!ok && err) *err = "write failed: " + path;
    return ok;
}

bool read(const std::string& path, Doc& d, std::string* err) {
    std::FILE* f = open_file(path, false);
    if (!f) {
        if (err) *err = "cannot open " + path;
        return false;
    }
    std::vector<uint8_t> b;
    uint8_t buf[1 << 16];
    for (size_t n; (n = std::fread(buf, 1, sizeof buf, f)) > 0;) b.insert(b.end(), buf, buf + n);
    std::fclose(f);
    return decode(b, d, err);
}

}  // namespace dcp::sprite::psd
