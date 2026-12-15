// 6-row shop frame on FMBS 0x6e, see vita_shop_rows.h.
#include "customize/vita_shop_rows.h"

#include <cstdio>
#include <cstring>
#include <map>
#include <tuple>

namespace customize {
namespace {

constexpr size_t kHdr = 0xe4;
enum Sec { kPart = 1, kCell = 3, kTransform = 4, kFrame = 5, kMotion = 6, kTrack = 7, kVset = 9 };
constexpr size_t kPartSz = 12, kCellSz = 28, kTransformSz = 36, kFrameSz = 32, kMotionSz = 48, kTrackSz = 20, kVsetSz = 120;
constexpr size_t kVertSz = 20;
constexpr uint8_t kRelocated = 0x04;

template <class T> T rd(const uint8_t* p) {
    T v;
    std::memcpy(&v, p, sizeof v);
    return v;
}
template <class T> void wr(uint8_t* p, T v) { std::memcpy(p, &v, sizeof v); }
size_t align16(size_t v) { return (v + 15) & ~size_t(15); }

struct File {
    const uint8_t* b = nullptr;
    size_t size = 0;
    uint32_t off[13] = {};
    uint32_t parts = 0, cells = 0, transforms = 0, frames = 0, motions = 0, tracks = 0, vsets = 0;

    const uint8_t* part(uint32_t i) const { return b + off[kPart] + i * kPartSz; }
    const uint8_t* cell(uint32_t c) const { return b + off[kCell] + c * kCellSz; }
    const uint8_t* frame(uint32_t f) const { return b + off[kFrame] + f * kFrameSz; }
    const uint8_t* motion(uint32_t m) const { return b + off[kMotion] + m * kMotionSz; }
    const uint8_t* track(uint32_t t) const { return b + off[kTrack] + t * kTrackSz; }
    const uint8_t* vset(uint32_t v) const { return b + off[kVset] + v * kVsetSz; }
    uint32_t cell_first(uint32_t c) const { return rd<uint32_t>(cell(c) + 0x10); }
    uint32_t cell_count(uint32_t c) const { return rd<uint16_t>(cell(c) + 0x16); }
    uint32_t part_of(uint32_t c, uint32_t k) const { return cell_first(c) + k; }
    uint16_t part_vs(uint32_t p) const { return rd<uint16_t>(part(p) + 0xa); }
    uint32_t first_track(uint32_t m) const { return rd<uint16_t>(motion(m) + 0x28); }
    uint32_t track_count(uint32_t m) const { return motion(m)[0x2a]; }
    uint32_t first_frame(uint32_t t) const { return rd<uint16_t>(track(t)); }
    uint32_t frame_count(uint32_t t) const { return rd<uint16_t>(track(t) + 2); }
    uint32_t frame_cell(uint32_t f) const { return rd<uint16_t>(frame(f)); }
    float frame_y(uint32_t f) const {
        const uint32_t t = rd<uint16_t>(frame(f) + 4);
        return t < transforms ? rd<float>(b + off[kTransform] + t * kTransformSz + 4) : 1e9f;
    }
    int find_motion(const char* name) const {
        for (uint32_t m = 0; m < motions; ++m)
            if (std::strncmp(reinterpret_cast<const char*>(motion(m) + 0x10), name, 24) == 0) return int(m);
        return -1;
    }
    std::vector<uint32_t> track_cells(uint32_t t) const {
        std::vector<uint32_t> r;
        for (uint32_t f = first_frame(t); f < first_frame(t) + frame_count(t); ++f) r.push_back(frame_cell(f));
        return r;
    }
    // Part identity (Vita parts have no id): flags, texture, UV rect of the four fan corners.
    std::tuple<uint8_t, uint8_t, float, float, float, float> key(uint32_t p) const {
        const uint8_t* r = part(p);
        const uint16_t vs = part_vs(p);
        float u0 = 1e30f, v0 = 1e30f, u1 = -1e30f, v1 = -1e30f;
        if (vs < vsets && !(r[0] & 4))
            for (int k = 1; k <= 4; ++k) {
                const float u = rd<float>(vset(vs) + k * kVertSz + 12), v = rd<float>(vset(vs) + k * kVertSz + 16);
                u0 = u < u0 ? u : u0, v0 = v < v0 ? v : v0, u1 = u > u1 ? u : u1, v1 = v > v1 ? v : v1;
            }
        else u0 = v0 = u1 = v1 = 0;
        return {r[0], r[3], u0, v0, u1, v1};
    }
};

const char* open(File& f, const uint8_t* img, size_t size) {
    if (size < kHdr + 0x10 || std::memcmp(img, "FMBS", 4) || rd<uint16_t>(img + 0x14) != 0x6e || (img[0x17] & 1))
        return "not a little-endian FMBS v0x6e";
    f.b = img, f.size = size;
    for (int s = 0; s < 13; ++s) {
        f.off[s] = rd<uint32_t>(img + 0x80 + 4 * s);
        if (f.off[s] >= size) return "section outside the file";
    }
    f.parts = rd<uint32_t>(img + 0x50), f.transforms = rd<uint16_t>(img + 0x5e), f.frames = rd<uint16_t>(img + 0x60);
    f.cells = rd<uint16_t>(img + 0x64), f.motions = rd<uint16_t>(img + 0x66), f.tracks = rd<uint16_t>(img + 0x68);
    f.vsets = rd<uint16_t>(img + 0x6e);
    auto fits = [&](int s, size_t n, size_t sz) { return f.off[s] && f.off[s] + n * sz <= size; };
    if (!fits(kPart, f.parts, kPartSz) || !fits(kCell, f.cells, kCellSz) || !fits(kFrame, f.frames, kFrameSz) ||
        !fits(kMotion, f.motions, kMotionSz) || !fits(kTrack, f.tracks, kTrackSz) || !fits(kTransform, f.transforms, kTransformSz) ||
        !fits(kVset, f.vsets, kVsetSz))
        return "section sizes do not fit";
    for (uint32_t c = 0; c < f.cells; ++c)
        if (size_t(f.cell_first(c)) + f.cell_count(c) > f.parts) return "cell part run outside the part table";
    for (uint32_t m = 0; m < f.motions; ++m)
        if (f.first_track(m) + f.track_count(m) > f.tracks) return "motion track run outside the track table";
    for (uint32_t t = 0; t < f.tracks; ++t)
        if (f.first_frame(t) + f.frame_count(t) > f.frames) return "track frame run outside the frame table";
    for (uint32_t i = 0; i < f.frames; ++i)
        if (f.frame_cell(i) >= f.cells) return "frame cell out of range";
    for (uint32_t p = 0; p < f.parts; ++p)
        if (f.part_vs(p) >= f.vsets && !(f.part(p)[0] & 4)) return "part vertex set out of range";
    return nullptr;
}

std::vector<uint8_t> build(const uint8_t* img, size_t size, ShopRows* out, std::string* why) {
    auto fail = [&](const char* w) {
        if (why) *why = w;
        return std::vector<uint8_t>{};
    };
    File f;
    if (const char* e = open(f, img, size)) return fail(e);
    const int shop[3] = {f.find_motion("SHOP_0"), f.find_motion("SHOP_1"), f.find_motion("SHOP_2")};
    const int inn[3] = {f.find_motion("INN_0"), f.find_motion("INN_1"), f.find_motion("INN_2")};
    for (int i = 0; i < 3; ++i)
        if (shop[i] < 0 || inn[i] < 0) return fail("SHOP_0..2 / INN_0..2 not found");
    if (f.find_motion("SHOP6_0") >= 0) return fail("already rebuilt");
    constexpr uint32_t kRows = 5;
    for (int i = 0; i < 3; ++i)
        if (f.track_count(uint32_t(shop[i])) != kRows + 1 || f.track_count(uint32_t(inn[i])) < kRows + 2)
            return fail("unexpected track counts");

    // Banner cells: idle = SHOP_1 / INN_1 track 0; open = the other same-sized cell of SHOP_0 / INN_0 track 0; close =
    // the other same-sized cell of SHOP_2 track 0.
    auto first_cell = [&](int m) { return f.frame_cell(f.first_frame(f.first_track(uint32_t(m)))); };
    const uint32_t a_shop = first_cell(shop[1]), a_inn = first_cell(inn[1]);
    const uint32_t ns = f.cell_count(a_shop), ni = f.cell_count(a_inn);
    if (ni != ns + 1) return fail("the Inn banner is not one part longer than the shop's");
    auto other = [&](int m, uint32_t idle) -> int64_t {
        for (uint32_t c : f.track_cells(f.first_track(uint32_t(m))))
            if (c != idle && f.cell_count(c) == f.cell_count(idle)) return c;
        return -1;
    };
    const int64_t b_shop = other(shop[0], a_shop), c_shop = other(shop[2], a_shop), b_inn = other(inn[0], a_inn);
    if (b_shop < 0 || c_shop < 0 || b_inn < 0) return fail("open / close banner cells not found");
    auto key = [&](uint32_t c, uint32_t k) { return f.key(f.part_of(c, k)); };
    for (uint32_t k = 0; k < ns; ++k)
        if (key(uint32_t(b_shop), k) != key(a_shop, k)) return fail("shop banner cells differ in part order");
    for (uint32_t k = 0; k < ni; ++k)
        if (key(uint32_t(b_inn), k) != key(a_inn, k)) return fail("Inn banner cells differ in part order");

    // Inn part k <-> shop part map(k); x = the Inn's extra part (a repeat of the part before it: the 6th bullet).
    uint32_t x = 0, best = ~0u;
    for (uint32_t cand = 1; cand < ni; ++cand) {
        if (key(a_inn, cand) != key(a_inn, cand - 1) || key(a_inn, cand) != key(a_shop, cand - 1)) continue;
        uint32_t miss = 0;
        for (uint32_t k = 0; k < ni; ++k)
            if (k != cand && key(a_inn, k) != key(a_shop, k < cand ? k : k - 1)) ++miss;
        if (miss < best) best = miss, x = cand;
    }
    if (best > 4) return fail("the Inn and shop banners do not line up");
    auto map = [&](uint32_t k) { return k < x ? k : k - 1; };
    auto own = [&](uint32_t k) { return k != x && key(a_inn, k) != key(a_shop, map(k)); };  // emblem: the shop's

    // Fade: vertex colours of the shop's idle cell -> its close cell (same part, same vertex).
    std::map<uint32_t, uint32_t> fade;
    for (uint32_t k = 0; k < ns; ++k) {
        const uint32_t pa = f.part_of(a_shop, k), pc = f.part_of(uint32_t(c_shop), k);
        if ((f.part(pa)[0] & 4) != (f.part(pc)[0] & 4)) return fail("close cell parts differ");
        for (int v = 0; v < 6; ++v) {
            const uint32_t from = rd<uint32_t>(f.vset(f.part_vs(pa)) + v * kVertSz + 8);
            const uint32_t to = rd<uint32_t>(f.vset(f.part_vs(pc)) + v * kVertSz + 8);
            auto it = fade.find(from);
            if (it != fade.end() && it->second != to) return fail("close cell colours do not map one to one");
            fade[from] = to;
        }
    }

    std::vector<uint8_t> parts(f.part(0), f.part(0) + size_t(f.parts) * kPartSz);
    std::vector<uint8_t> vsets(f.vset(0), f.vset(0) + size_t(f.vsets) * kVsetSz);
    auto add_cell = [&](uint32_t inn_cell, uint32_t shop_cell, bool faded) -> bool {
        for (uint32_t k = 0; k < ni; ++k) {
            const uint32_t src = own(k) ? f.part_of(shop_cell, map(k)) : f.part_of(inn_cell, k);
            const size_t o = parts.size();
            parts.insert(parts.end(), f.part(src), f.part(src) + kPartSz);
            if (!faded || own(k)) continue;
            const size_t vo = vsets.size();  // the Inn piece with faded colours: a vertex set of its own
            vsets.insert(vsets.end(), f.vset(f.part_vs(src)), f.vset(f.part_vs(src)) + kVsetSz);
            for (int v = 0; v < 6; ++v) {
                auto it = fade.find(rd<uint32_t>(&vsets[vo + v * kVertSz + 8]));
                if (it == fade.end()) return false;
                wr<uint32_t>(&vsets[vo + v * kVertSz + 8], it->second);
            }
            wr<uint16_t>(&parts[o + 0xa], uint16_t(vo / kVsetSz));
        }
        return true;
    };
    const uint32_t part0 = f.parts;
    if (!add_cell(a_inn, a_shop, false) || !add_cell(uint32_t(b_inn), uint32_t(b_shop), false) ||
        !add_cell(a_inn, uint32_t(c_shop), true))
        return fail("a banner colour has no faded counterpart");
    if (vsets.size() / kVsetSz > 0xffff) return fail("vertex set table overflow");
    std::vector<uint8_t> cells(f.cell(0), f.cell(0) + size_t(f.cells) * kCellSz);
    const uint32_t new_a = f.cells, new_b = f.cells + 1, new_c = f.cells + 2;
    const uint32_t like[3] = {a_shop, uint32_t(b_shop), uint32_t(c_shop)};
    for (int i = 0; i < 3; ++i) {
        const size_t o = cells.size();
        cells.insert(cells.end(), f.cell(like[i]), f.cell(like[i]) + kCellSz);
        wr<uint32_t>(&cells[o + 0x10], part0 + uint32_t(i) * ni);
        wr<uint16_t>(&cells[o + 0x16], uint16_t(ni));
    }

    // The 6th plate: the shop's plates are tracks 1..5 (same plate cell, y step from the last two); the Inn track with that
    // cell one step further down and as many frames.
    const uint32_t idle_t = f.first_track(uint32_t(shop[1]));
    auto last_frame = [&](uint32_t t) { return f.first_frame(t) + f.frame_count(t) - 1; };
    const uint32_t plate = f.frame_cell(last_frame(idle_t + 1));
    const float y4 = f.frame_y(last_frame(idle_t + kRows - 1)), y5 = f.frame_y(last_frame(idle_t + kRows));
    const float y6 = y5 + (y5 - y4);
    std::vector<uint8_t> frames(f.frame(0), f.frame(0) + size_t(f.frames) * kFrameSz);
    std::vector<uint8_t> tracks(f.track(0), f.track(0) + size_t(f.tracks) * kTrackSz);
    std::vector<uint8_t> motions(f.motion(0), f.motion(0) + size_t(f.motions) * kMotionSz);
    for (int i = 0; i < 3; ++i) {
        const uint32_t ft = f.first_track(uint32_t(shop[i]));
        int64_t sixth = -1;
        for (uint32_t t = f.first_track(uint32_t(inn[i])); t < f.first_track(uint32_t(inn[i])) + f.track_count(uint32_t(inn[i])); ++t)
            if (f.frame_count(t) && f.frame_cell(last_frame(t)) == plate && f.frame_y(last_frame(t)) == y6 &&
                f.frame_count(t) == f.frame_count(ft + kRows))
                sixth = t;
        if (sixth < 0) return fail("the Inn's 6th plate track not found");
        const uint32_t new_track = uint32_t(tracks.size() / kTrackSz), new_frame = uint32_t(frames.size() / kFrameSz);
        for (uint32_t fr = f.first_frame(ft); fr < f.first_frame(ft) + f.frame_count(ft); ++fr) {  // banner, new cells
            const size_t o = frames.size();
            frames.insert(frames.end(), f.frame(fr), f.frame(fr) + kFrameSz);
            const uint32_t c = f.frame_cell(fr);
            wr<uint16_t>(&frames[o], uint16_t(c == a_shop ? new_a : c == uint32_t(b_shop) ? new_b : c == uint32_t(c_shop) ? new_c : c));
        }
        for (uint32_t t = 0; t <= kRows; ++t) tracks.insert(tracks.end(), f.track(ft + t), f.track(ft + t) + kTrackSz);
        wr<uint16_t>(&tracks[size_t(new_track) * kTrackSz], uint16_t(new_frame));
        tracks.insert(tracks.end(), f.track(uint32_t(sixth)), f.track(uint32_t(sixth)) + kTrackSz);
        const size_t mo = motions.size();
        motions.insert(motions.end(), f.motion(uint32_t(shop[i])), f.motion(uint32_t(shop[i])) + kMotionSz);
        char name[24] = {};
        std::snprintf(name, sizeof name, "SHOP6_%d", i);
        std::memcpy(&motions[mo + 0x10], name, sizeof name);
        wr<uint16_t>(&motions[mo + 0x28], uint16_t(new_track));
        motions[mo + 0x2a] = uint8_t(kRows + 2);
    }
    if (frames.size() / kFrameSz > 0xffff || tracks.size() / kTrackSz > 0xffff || cells.size() / kCellSz > 0xffff ||
        motions.size() / kMotionSz > 0xffff)
        return fail("table overflow");

    const size_t part_at = align16(size), vset_at = align16(part_at + parts.size()), cell_at = align16(vset_at + vsets.size());
    const size_t frame_at = align16(cell_at + cells.size()), track_at = align16(frame_at + frames.size());
    const size_t motion_at = align16(track_at + tracks.size()), foot_at = align16(motion_at + motions.size());
    std::vector<uint8_t> o(foot_at + 0x10, 0);
    std::memcpy(o.data(), img, size);
    std::memcpy(&o[part_at], parts.data(), parts.size());
    std::memcpy(&o[vset_at], vsets.data(), vsets.size());
    std::memcpy(&o[cell_at], cells.data(), cells.size());
    std::memcpy(&o[frame_at], frames.data(), frames.size());
    std::memcpy(&o[track_at], tracks.data(), tracks.size());
    std::memcpy(&o[motion_at], motions.data(), motions.size());
    std::memcpy(&o[foot_at], "FEOC\0\0\0\0\x10\0\0\0\0\0\0\0", 0x10);
    o[0x17] &= uint8_t(~kRelocated);
    wr<uint32_t>(&o[0x80 + 4 * kPart], uint32_t(part_at));
    wr<uint32_t>(&o[0x80 + 4 * kVset], uint32_t(vset_at));
    wr<uint32_t>(&o[0x80 + 4 * kCell], uint32_t(cell_at));
    wr<uint32_t>(&o[0x80 + 4 * kFrame], uint32_t(frame_at));
    wr<uint32_t>(&o[0x80 + 4 * kTrack], uint32_t(track_at));
    wr<uint32_t>(&o[0x80 + 4 * kMotion], uint32_t(motion_at));
    wr<uint32_t>(&o[0x50], uint32_t(parts.size() / kPartSz));
    wr<uint16_t>(&o[0x6e], uint16_t(vsets.size() / kVsetSz));
    wr<uint16_t>(&o[0x60], uint16_t(frames.size() / kFrameSz));
    wr<uint16_t>(&o[0x64], uint16_t(cells.size() / kCellSz));
    wr<uint16_t>(&o[0x66], uint16_t(motions.size() / kMotionSz));
    wr<uint16_t>(&o[0x68], uint16_t(tracks.size() / kTrackSz));
    wr<uint32_t>(&o[4], uint32_t(o.size() - kHdr - 0x10));
    if (out) out->open = int(f.motions), out->idle = int(f.motions) + 1, out->close = int(f.motions) + 2;
    return o;
}

}  // namespace

bool vita_mbs_is_menu(const uint8_t* img, size_t size) {
    if (!img || size < kHdr || std::memcmp(img, "FMBS", 4)) return false;
    const char* s = reinterpret_cast<const char*>(img + 0xb4);
    if (std::strncmp(s, "Menu.mbs", 9) == 0) return true;
    return std::strncmp(s, "Menu_", 5) == 0 && std::strncmp(s + 7, ".mbs", 5) == 0;
}

std::vector<uint8_t> vita_shop_six_rows(const uint8_t* img, size_t size, uint32_t guest_base, ShopRows* out, std::string* why) noexcept {
    try {
        std::vector<uint8_t> own;
        if (img && size >= kHdr && (img[0x17] & kRelocated)) {  // relocated: section offsets are guest addresses
            own.assign(img, img + size);
            for (int s = 0; s < 13; ++s) {
                const uint32_t v = rd<uint32_t>(&own[0x80 + 4 * s]);
                if (!v) continue;
                if (v < guest_base || v - guest_base >= size) {
                    if (why) *why = "relocated section outside the bank";
                    return {};
                }
                wr<uint32_t>(&own[0x80 + 4 * s], v - guest_base);
            }
            own[0x17] &= uint8_t(~kRelocated);
            img = own.data();
        }
        return build(img, size, out, why);
    } catch (...) {
        if (why) *why = "out of memory";
        return {};
    }
}

}  // namespace customize
