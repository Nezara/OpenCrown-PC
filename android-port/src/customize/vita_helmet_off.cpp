// Customize headgear bank rebuild for FMBS 0x6e, see vita_helmet_off.h.
// Rules and numbers are the PC ones (port/src/formats/mbs_helmet_off.cpp).
// Checked against a 1.09 dump (every part within 0.16 units of the PC rebuild, same hidden flags): Vita part records
// = Pro's (+0 flags = Pro +5, +2 = +6, +3 child = +7, +4 vis = +8, +6 = Pro uv index (no table on Vita), +8 colour row =
// +0xc, +0xa vertex set); positions = Pro's; atlas pixels = Pro / 4 except where the Vita atlas is re-packed.
#include "customize/vita_helmet_off.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <exception>
#include <map>
#include <tuple>

#include "customize/vita_mbs.h"

namespace customize {
namespace {

constexpr size_t kPartStride = VitaMbs::kPartStride, kCellStride = VitaMbs::kCellStride, kVsetStride = VitaMbs::kVsetStride;
constexpr size_t kVertStride = VitaMbs::kVertStride;
constexpr int kSecPart = VitaMbs::kSecPart, kSecCell = VitaMbs::kSecCell, kSecFrame = 5, kSecTrack = 7, kSecVset = VitaMbs::kSecVset;
constexpr size_t kFrameStride = 32, kTrackStride = 20;  // Pro 32 / 24; cell u16 at frame +0, first / count u16 at track +0 / +2
constexpr size_t kOffParts = 0x50, kOffFrames = 0x60, kOffTracks = 0x68, kOffVsets = 0x6e, kOffSections = 0x80;
constexpr uint8_t kRelocated = 0x04;  // header byte 0x17

// ---- Fighter (PC constants) ----
// Bare-head template: IDLE_A cell 190 (standing, hair down), pieces in its draw order. Cells 190 / 309 / the held overlays
// keep their Pro index on Vita (its 2 extra cells are at 2657).
constexpr uint32_t kTemplateCell = 190, kHelmetIdleCell = 309;
constexpr uint16_t kTemplateIds[4] = {1203, 1201, 1200, 1202};
constexpr uint16_t kFace = 1200, kGorget = 1040, kHelmetFront = 1100;
constexpr uint32_t kHeldOverlay[] = {251, 252, 253, 286, 287, 288};
constexpr uint16_t kEyes[] = {1104, 1106, 1111, 1116, 1117};   // visor inserts
constexpr uint16_t kLoose[] = {1118, 1130, 1132, 1134, 1135};  // in the hand / on the ground / flying

// Per helmet view: offset of the head in that view's atlas texture space relative to view 1100, in Pro atlas pixels
// (4096), with the y tuning (+ = lower) of the PC table. pu / pv = the view piece's UV rect origin on the Pro atlas.
// Vita offset = d / 4 + (Vita origin(id) - Vita origin(1100)) - (pu, pv)(id) - (pu, pv)(1100)) / 4: the part of d that is
// the atlas distance between the two pieces is replaced by the Vita one (1110 and 1120 are re-packed on Vita; the rest
// is exactly Pro / 4), the rest (head shift inside the piece + tuning) is scaled.
struct View { uint16_t id; double dx, dy, pu, pv; };
constexpr View kViews[] = {
    {1100, 0.000, 6.000, 2764, 844},         {1101, 588.432, 297.883, 3352, 1140},  {1102, 906.548, -842.031, 3664, 0},
    {1103, -303.944, 568.794, 2436, 1412},   {1105, -2351.242, 1008.153, 372, 1856}, {1107, -472.123, 824.543, 2268, 1668},
    {1110, 712.378, 762.236, 3496, 1608},    {1113, 378.204, 583.837, 3108, 1412},  {1115, 209.474, -583.973, 2952, 256},
    {1120, 1072.875, 755.776, 3844, 1608},   {1122, -683.459, -560.330, 2040, 288}, {1127, -260.112, 289.552, 2464, 1140},
};
constexpr double kProToVita = 1024.0 / 4096.0;

struct M3 {
    double m[3][3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}};
    M3 operator*(const M3& o) const {
        M3 r;
        for (int i = 0; i < 3; ++i)
            for (int j = 0; j < 3; ++j) r.m[i][j] = m[i][0] * o.m[0][j] + m[i][1] * o.m[1][j] + m[i][2] * o.m[2][j];
        return r;
    }
    void apply(double x, double y, double& ox, double& oy) const {
        ox = m[0][0] * x + m[0][1] * y + m[0][2];
        oy = m[1][0] * x + m[1][1] * y + m[1][2];
    }
};

bool inverse(const M3& a, M3& r) {  // affine (last row 0 0 1)
    double det = a.m[0][0] * a.m[1][1] - a.m[0][1] * a.m[1][0];
    if (std::fabs(det) < 1e-12) return false;
    r.m[0][0] = a.m[1][1] / det, r.m[0][1] = -a.m[0][1] / det;
    r.m[1][0] = -a.m[1][0] / det, r.m[1][1] = a.m[0][0] / det;
    r.m[0][2] = -(r.m[0][0] * a.m[0][2] + r.m[0][1] * a.m[1][2]);
    r.m[1][2] = -(r.m[1][0] * a.m[0][2] + r.m[1][1] * a.m[1][2]);
    r.m[2][0] = r.m[2][1] = 0, r.m[2][2] = 1;
    return true;
}

template <class T> T rd(const uint8_t* p) {
    T v;
    std::memcpy(&v, p, sizeof v);
    return v;
}
template <class T> void wr(uint8_t* p, T v) { std::memcpy(p, &v, sizeof v); }

bool in(const uint16_t* a, size_t n, uint16_t v) {
    for (size_t i = 0; i < n; ++i)
        if (a[i] == v) return true;
    return false;
}

size_t align16(size_t v) { return (v + 15) & ~size_t(15); }

bool stem_is(const uint8_t* img, size_t size, const char* stem) {
    return img && vita_mbs_is(img, size) && std::strncmp(reinterpret_cast<const char*>(img + 0xb4), stem, 0x20) == 0;
}

struct Part {
    uint16_t id;
    uint8_t flags;
    uint16_t vis, col, vs;
};

struct Bank {
    std::vector<uint8_t> own;  // unrelocated copy when the input was relocated
    VitaMbs m;
    std::vector<uint16_t> ids;

    const uint8_t* rec(uint32_t i) const { return m.part(i); }
    Part part(uint32_t i) const {
        const uint8_t* p = m.part(i);
        const uint16_t id = ids[i] == kNoPiece ? 0 : ids[i];  // untextured parts: id 0, as on Pro
        return {id, p[0], rd<uint16_t>(p + 4), rd<uint16_t>(p + 8), rd<uint16_t>(p + 0xa)};
    }
    uint32_t cell_first(uint32_t c) const { return m.cell_first(c); }
    uint16_t cell_count(uint32_t c) const { return m.cell_count(c); }
    float xy(uint16_t vs, int v, int k) const { return m.vert(vs, v, k); }
    float uv(uint16_t vs, int v, int k) const { return m.vert(vs, v, 3 + k); }  // atlas pixels
    uint32_t rgba(uint16_t vs, int v) const {
        return rd<uint32_t>(m.b + m.off[kSecVset] + size_t(vs) * kVsetStride + size_t(v) * kVertStride + 8);
    }

    // Texture pixel -> position: affine least-squares fit over the 4 fan corners (v1..v4).
    M3 aff(const Part& p) const {
        double ata[3][3] = {}, atq[3][2] = {};
        for (int v = 1; v <= 4; ++v) {
            double a[3] = {uv(p.vs, v, 0), uv(p.vs, v, 1), 1.0};
            double q[2] = {xy(p.vs, v, 0), xy(p.vs, v, 1)};
            for (int i = 0; i < 3; ++i) {
                for (int j = 0; j < 3; ++j) ata[i][j] += a[i] * a[j];
                for (int k = 0; k < 2; ++k) atq[i][k] += a[i] * q[k];
            }
        }
        auto det3 = [](double mm[3][3]) {
            return mm[0][0] * (mm[1][1] * mm[2][2] - mm[1][2] * mm[2][1]) - mm[0][1] * (mm[1][0] * mm[2][2] - mm[1][2] * mm[2][0]) +
                   mm[0][2] * (mm[1][0] * mm[2][1] - mm[1][1] * mm[2][0]);
        };
        double d = det3(ata);
        M3 r;
        for (int k = 0; k < 2; ++k)
            for (int c = 0; c < 3; ++c) {
                double t[3][3];
                std::memcpy(t, ata, sizeof t);
                for (int i = 0; i < 3; ++i) t[i][c] = atq[i][k];
                r.m[k][c] = d != 0 ? det3(t) / d : 0;
            }
        return r;
    }
    bool find(uint32_t c, uint16_t id, Part& out) const {
        for (uint32_t k = 0; k < cell_count(c); ++k)
            if (Part p = part(cell_first(c) + k); p.id == id) return out = p, true;
        return false;
    }
    // UV rect origin (min corner, atlas px) of the first textured part with this id.
    bool origin(uint16_t id, double& u0, double& v0) const {
        for (uint32_t i = 0; i < m.parts; ++i) {
            const Part p = part(i);
            if (p.id != id || (p.flags & 4)) continue;
            u0 = v0 = 1e30;
            for (int v = 1; v <= 4; ++v) u0 = std::min(u0, double(uv(p.vs, v, 0))), v0 = std::min(v0, double(uv(p.vs, v, 1)));
            return true;
        }
        return false;
    }
};

std::string open_bank(Bank& b, const uint8_t* img, size_t size, uint32_t guest_base) {
    if (!img || !vita_mbs_is(img, size)) return "not an FMBS 0x6e bank";
    if (img[0x17] & 1) return "big-endian bank";
    if (img[0x17] & kRelocated) {
        b.own.assign(img, img + size);
        for (int s = 0; s < 13; ++s) {
            uint8_t* p = &b.own[kOffSections + 4 * s];
            uint32_t v = rd<uint32_t>(p);
            if (!v) continue;
            if (v < guest_base || v - guest_base >= size) return "relocated section outside the bank";
            wr<uint32_t>(p, v - guest_base);
        }
        b.own[0x17] &= uint8_t(~kRelocated);
        img = b.own.data();
    }
    std::string e = vita_mbs_open(b.m, img, size);
    if (e.empty()) e = vita_mbs_piece_ids(b.m, b.ids);
    return e;
}

// Output: input bytes (cells rewritten) + vertex sets (grown in place when they are the last section) + new Part table.
std::vector<uint8_t> write_out(const Bank& f, const std::vector<uint8_t>& parts, const std::vector<uint8_t>& new_vs,
                               const std::vector<uint32_t>& first, const std::vector<uint32_t>& count, std::string* why) {
    auto fail = [&](const char* w) {
        if (why) *why = w;
        return std::vector<uint8_t>{};
    };
    const VitaMbs& m = f.m;
    const size_t vs_bytes = size_t(m.vsets) * kVsetStride, total_vs = m.vsets + new_vs.size() / kVsetStride;
    if (total_vs > 0xffff) return fail("vertex set table overflow");
    bool last = true;
    for (int s = 0; s < 13; ++s)
        if (s != kSecVset && m.off[s] >= m.off[kSecVset]) last = false;
    const size_t keep = last ? m.off[kSecVset] + vs_bytes : m.size;
    const size_t vs_at = last ? m.off[kSecVset] : align16(keep);
    const size_t part_at = align16(vs_at + vs_bytes + new_vs.size());
    const size_t foot_at = align16(part_at + parts.size());
    std::vector<uint8_t> out(foot_at + 0x10, 0);
    std::memcpy(out.data(), m.b, keep);
    if (!last) std::memcpy(&out[vs_at], m.b + m.off[kSecVset], vs_bytes);
    if (!new_vs.empty()) std::memcpy(&out[vs_at + vs_bytes], new_vs.data(), new_vs.size());
    std::memcpy(&out[part_at], parts.data(), parts.size());
    std::memcpy(&out[foot_at], "FEOC\0\0\0\0\x10\0\0\0\0\0\0\0", 0x10);
    out[0x17] &= uint8_t(~kRelocated);
    wr<uint32_t>(&out[kOffSections + 4 * kSecPart], uint32_t(part_at));
    wr<uint32_t>(&out[kOffSections + 4 * kSecVset], uint32_t(vs_at));
    wr<uint32_t>(&out[kOffParts], uint32_t(parts.size() / kPartStride));
    wr<uint16_t>(&out[kOffVsets], uint16_t(total_vs));
    wr<uint32_t>(&out[4], uint32_t(out.size() - VitaMbs::kHeader - 0x10));
    uint8_t* cells = &out[m.off[kSecCell]];
    for (uint32_t c = 0; c < m.cells; ++c) {
        if (count[c] > 0xffff) return fail("cell part count overflow");
        wr<uint32_t>(cells + size_t(c) * kCellStride + 0x10, first[c]);
        wr<uint16_t>(cells + size_t(c) * kCellStride + 0x16, uint16_t(count[c]));
    }
    return out;
}

// One vertex set: 6 x {x, y, rgba, u, v}.
void put_vertex(std::vector<uint8_t>& vs, size_t at, int v, double x, double y, uint32_t rgba, float u, float t) {
    uint8_t* o = &vs[at + size_t(v) * kVertStride];
    wr<float>(o, float(x)), wr<float>(o + 4, float(y)), wr<uint32_t>(o + 8, rgba), wr<float>(o + 12, u), wr<float>(o + 16, t);
}

// Template + calibration from Fighter00.mbs (view 1100 against the bare-head idle, aligned on the gorget).
struct Head {
    const uint8_t* rec[4];        // template part records (cell 190)
    uint16_t vs[4];               // their vertex sets (in the main bank)
    M3 tmpl[4];                   // piece texture -> face texture
    std::map<uint16_t, M3> view;  // face texture -> helmet view texture
};

const char* calibrate(const Bank& f, Head& h) {
    if (f.m.cells <= kHelmetIdleCell) return "too few cells";
    Part tp[4], face, g190, g309, h309;
    for (int k = 0; k < 4; ++k)
        if (!f.find(kTemplateCell, kTemplateIds[k], tp[k])) return "template cell 190 has no bare head";
    if (!f.find(kTemplateCell, kFace, face) || !f.find(kTemplateCell, kGorget, g190) ||
        !f.find(kHelmetIdleCell, kGorget, g309) || !f.find(kHelmetIdleCell, kHelmetFront, h309))
        return "calibration cells 190 / 309 do not match";
    int k = 0;  // draw order in cell 190 must be 1203, 1201, 1200, 1202
    for (uint32_t i = 0; i < f.cell_count(kTemplateCell); ++i) {
        const uint32_t pi = f.cell_first(kTemplateCell) + i;
        const uint16_t id = f.part(pi).id;
        if (id < 1200 || id >= 1300) continue;
        if (k >= 4 || id != kTemplateIds[k]) return "template order differs";
        h.rec[k++] = f.rec(pi);
    }
    if (k != 4) return "template piece count differs";
    M3 af = f.aff(face), iaf, ig190, ih309;
    if (!inverse(af, iaf) || !inverse(f.aff(g190), ig190) || !inverse(f.aff(h309), ih309)) return "singular fit";
    const M3 r1100 = ih309 * f.aff(g309) * ig190 * af;
    for (int j = 0; j < 4; ++j) h.tmpl[j] = iaf * f.aff(tp[j]), h.vs[j] = tp[j].vs;
    double u1100, v1100;
    if (!f.origin(kHelmetFront, u1100, v1100)) return "no helmet view 1100";
    for (const View& v : kViews) {
        double u, w;
        if (!f.origin(v.id, u, w)) return "a helmet view piece is missing";
        M3 t;
        t.m[0][2] = v.dx * kProToVita + (u - u1100) - (v.pu - kViews[0].pu) * kProToVita;
        t.m[1][2] = v.dy * kProToVita + (w - v1100) - (v.pv - kViews[0].pv) * kProToVita;
        h.view[v.id] = t * r1100;
    }
    return nullptr;
}

std::vector<uint8_t> build_helmet_off(const uint8_t* img, size_t size, const uint8_t* ref, size_t ref_size, uint32_t base,
                                      uint32_t ref_base, HeadgearStats* st, std::string* why) {
    auto fail = [&](const std::string& w) {
        if (why) *why = w;
        return std::vector<uint8_t>{};
    };
    const bool main = stem_is(img, size, "Fighter00.mbs");
    if (!main && !stem_is(img, size, "Fighter00_select.mbs")) return fail("not a Fighter00 sprite bank");
    if (main) ref = img, ref_size = size, ref_base = base;
    if (!stem_is(ref, ref_size, "Fighter00.mbs")) return fail("no Fighter00.mbs to take the bare head from");
    Bank f, r;
    if (std::string e = open_bank(f, img, size, base); !e.empty()) return fail(e);
    if (!main)
        if (std::string e = open_bank(r, ref, ref_size, ref_base); !e.empty()) return fail("Fighter00.mbs: " + e);
    const Bank& rf = main ? f : r;
    Head head;
    if (const char* e = calibrate(rf, head)) return fail(e);
    const uint32_t ncells = f.m.cells, nparts = f.m.parts;

    // Which cells wear the helmet.
    std::vector<uint8_t> worn(ncells, 0);
    HeadgearStats s;
    for (uint32_t c = 0; c < ncells; ++c) {
        int body = 0;
        bool bare = false;
        for (uint32_t k = 0; k < f.cell_count(c); ++k) {
            uint16_t id = f.part(f.cell_first(c) + k).id;
            body += id < 1100;
            bare |= id >= 1200 && id < 1300;
        }
        bool held = false;
        if (main)
            for (uint32_t h : kHeldOverlay) held |= h == c;
        worn[c] = body >= 8 && !bare && !held;
    }
    std::vector<int32_t> cell_of(nparts, -1);
    for (uint32_t c = 0; c < ncells; ++c)
        for (uint32_t k = 0; k < f.cell_count(c); ++k) cell_of[f.cell_first(c) + k] = int32_t(c);

    // New part table (original order, each helmet part -> 4) and the new vertex sets (head placements).
    std::vector<uint8_t> parts, vsets;
    parts.reserve((size_t(nparts) + 6000) * kPartStride);
    std::vector<uint32_t> remap(size_t(nparts) + 1);
    std::map<std::tuple<uint16_t, uint16_t, int>, uint16_t> placed;  // (helmet vertex set, view, piece) -> new set
    std::vector<uint8_t> worn_counted(ncells, 0);
    for (uint32_t i = 0; i < nparts; ++i) {
        remap[i] = uint32_t(parts.size() / kPartStride);
        const uint8_t* rec = f.rec(i);
        Part p = f.part(i);
        if (p.id < 1100 || p.id >= 1200) {
            parts.insert(parts.end(), rec, rec + kPartStride);
            continue;
        }
        int32_t c = cell_of[i];
        auto v = head.view.find(p.id);
        bool replace = c >= 0 && worn[c] && !(p.flags & 2) && v != head.view.end() && !in(kEyes, 5, p.id) &&
                       !in(kLoose, 5, p.id);
        if (!replace) {
            for (int k = 0; k < 4; ++k) {
                size_t at = parts.size();
                parts.insert(parts.end(), rec, rec + kPartStride);
                parts[at] |= 2;  // hidden
            }
            ++s.hidden;
            continue;
        }
        if (!worn_counted[c]) worn_counted[c] = 1, ++s.worn_cells;
        ++s.replaced;
        const M3 base_m = f.aff(p) * v->second;
        for (int k = 0; k < 4; ++k) {
            auto key = std::make_tuple(p.vs, p.id, k);
            auto it = placed.find(key);
            uint16_t at;
            if (it != placed.end()) at = it->second;
            else {
                const size_t n = f.m.vsets + vsets.size() / kVsetStride;
                if (n >= 0xffff) return fail("vertex set table overflow");
                at = uint16_t(n);
                const M3 mm = base_m * head.tmpl[k];
                const size_t o = vsets.size();
                vsets.resize(o + kVsetStride);
                for (int vx = 0; vx < 6; ++vx) {
                    const float u = rf.uv(head.vs[k], vx, 0), t = rf.uv(head.vs[k], vx, 1);
                    double x, y;
                    mm.apply(u, t, x, y);
                    put_vertex(vsets, o, vx, x, y, f.rgba(p.vs, vx), u, t);  // helmet's shading in this pose
                }
                placed.emplace(key, at);
            }
            size_t o = parts.size();
            parts.insert(parts.end(), head.rec[k], head.rec[k] + kPartStride);
            parts[o] = p.flags;                     // helmet's flags
            parts[o + 3] = rec[3];                  // helmet's texture child (the body atlas)
            wr<uint16_t>(&parts[o + 4], p.vis);     // helmet's visibility group
            wr<uint16_t>(&parts[o + 8], p.col);     // helmet's colour row in this pose
            wr<uint16_t>(&parts[o + 0xa], at);
        }
    }
    remap[nparts] = uint32_t(parts.size() / kPartStride);
    std::vector<uint32_t> first(ncells), count(ncells);
    for (uint32_t c = 0; c < ncells; ++c) {
        const uint32_t a = f.cell_first(c), n = f.cell_count(c);
        first[c] = remap[a], count[c] = remap[a + n] - remap[a];
    }
    std::vector<uint8_t> out = write_out(f, parts, vsets, first, count, why);
    if (out.empty()) return out;
    s.parts_in = nparts, s.parts_out = uint32_t(parts.size() / kPartStride), s.vsets_in = f.m.vsets;
    s.vsets_out = uint32_t(f.m.vsets + vsets.size() / kVsetStride), s.cells = ncells;
    if (st) *st = s;
    return out;
}

// ---- Wizard: a hood ON, from his own art. He wears it up in cells 1984 (side) and 1936 (front). Every other cell with
// his head gets those pieces, moved and turned with the head; his hair and the bare scalp under it are hidden.
// Vita Wizard00 has the Pro part / cell tables unchanged.
bool wiz_face(uint16_t id) {
    static constexpr uint16_t k[] = {0, 3, 4, 13, 14, 16, 17, 19, 20, 23, 24, 28, 30};
    return in(k, sizeof k / sizeof k[0], id);
}
bool wiz_rear(uint16_t id) { return id == 3 || id == 13 || id == 16; }
bool wiz_covered(uint16_t id) {
    static constexpr uint16_t k[] = {2, 3, 6, 7, 8, 9, 13, 15, 18, 21, 32};
    return (id >= 200 && id < 300) || in(k, sizeof k / sizeof k[0], id);
}
// The hood lying on his shoulders: not there while it is up.
bool wiz_flap(uint16_t id) {
    static constexpr uint16_t k[] = {500, 501, 502, 506, 507, 510, 511, 516, 517, 518, 521, 522, 525, 526, 529, 530,
                                     531, 534, 539, 540, 543, 546, 551, 552, 556, 557, 558, 561, 565, 568, 577};
    return in(k, sizeof k / sizeof k[0], id);
}
// Back views have no head piece, only hair: where each such hair piece leaves the head, in Pro atlas pixels (4096). All 23
// pieces sit at exactly Pro / 4 on the Vita atlas (checked), so the point is scaled by kProToVita.
struct WizRoot { uint16_t id, x, y; };
constexpr WizRoot kWizRoots[] = {
    {206, 1751, 3209}, {207, 1482, 1560}, {216, 107, 2610},  {222, 2700, 1519}, {228, 491, 3804},  {236, 3810, 3368},
    {237, 710, 3944},  {238, 311, 2125},  {239, 1497, 2947}, {240, 1554, 3753}, {241, 1914, 3055}, {242, 1170, 3088},
    {249, 3673, 2413}, {270, 922, 1582},  {274, 3034, 3697}, {276, 1033, 998},  {277, 3065, 1746}, {278, 3104, 2929},
    {279, 310, 1585},  {280, 709, 2768},  {296, 2398, 3120}, {297, 3345, 3313}, {298, 2407, 2575},
};
const WizRoot* wiz_root(uint16_t id) {
    for (const WizRoot& r : kWizRoots)
        if (r.id == id) return &r;
    return nullptr;
}

std::vector<uint8_t> build_wizard_hood(const uint8_t* img, size_t size, const uint8_t* ref, size_t ref_size, uint32_t base,
                                       uint32_t ref_base, HeadgearStats* st, std::string* why) {
    auto fail = [&](const std::string& w) {
        if (why) *why = w;
        return std::vector<uint8_t>{};
    };
    const bool main = stem_is(img, size, "Wizard00.mbs");
    if (!main && !stem_is(img, size, "Wizard00_select.mbs")) return fail("not a Wizard00 sprite bank");
    if (main) ref = img, ref_size = size, ref_base = base;
    if (!stem_is(ref, ref_size, "Wizard00.mbs")) return fail("no Wizard00.mbs to take the hood from");
    Bank f, r;
    if (std::string e = open_bank(f, img, size, base); !e.empty()) return fail(e);
    if (!main)
        if (std::string e = open_bank(r, ref, ref_size, ref_base); !e.empty()) return fail("Wizard00.mbs: " + e);
    const Bank& rf = main ? f : r;
    const uint32_t ncells = f.m.cells, nparts = f.m.parts;

    constexpr uint32_t kSideCell = 1984, kFrontCell = 1936;
    if (rf.m.cells <= kSideCell) return fail("too few cells");
    struct Card {
        Part p;
        const uint8_t* rec;
    };
    struct Set {
        double cx, cy, rot;
        Card tip, inside, rim;
    } side, front;
    auto centre = [](const Bank& x, const Part& p, double& cx, double& cy) {
        cx = cy = 0;
        for (int v = 1; v <= 4; ++v) cx += x.xy(p.vs, v, 0) / 4, cy += x.xy(p.vs, v, 1) / 4;
    };
    auto rot_of = [](const Bank& x, const Part& p) {
        const M3 a = x.aff(p);
        return std::atan2(a.m[1][0], a.m[0][0]);
    };
    auto card = [&](uint32_t cell, uint16_t id, Card& c) {
        for (uint32_t k = 0; k < rf.cell_count(cell); ++k) {
            const uint32_t i = rf.cell_first(cell) + k;
            const Part p = rf.part(i);
            if (p.id != id || (p.flags & 4)) continue;
            c.p = p, c.rec = rf.rec(i);
            return true;
        }
        return false;
    };
    auto make = [&](uint32_t cell, uint16_t head, uint16_t rim, Set& s) {
        Part h;
        if (!rf.find(cell, head, h) || (h.flags & 4)) return false;
        centre(rf, h, s.cx, s.cy);
        s.rot = rot_of(rf, h);
        return card(cell, 575, s.tip) && card(cell, 574, s.inside) && card(cell, rim, s.rim);
    };
    if (!make(kSideCell, 22, 573, side) || !make(kFrontCell, 20, 576, front)) return fail("hood cells 1984 / 1936 do not match");

    // His head wobbles on its own beside the body (up to about 25 units when running). A hood stuck to the head shows that,
    // so per animation track the head's offset from the body is smoothed, and the hood takes the smoothed offset: it keeps
    // with the body, the face moves a little inside it. Body = what the cloak and robe pieces shared by neighbouring cells do.
    struct Follow { double dx = 0, dy = 0, dth = 0; int n = 0; };
    std::vector<Follow> follow(ncells);
    {
        constexpr int kWindow = 5;
        constexpr double kMaxMove = 12, kMaxTurn = 0.2;
        const uint32_t tracks = rd<uint16_t>(f.m.b + kOffTracks), frames = rd<uint16_t>(f.m.b + kOffFrames);
        const uint32_t ft_off = f.m.off[kSecFrame], tt_off = f.m.off[kSecTrack];
        if ((frames && (!ft_off || ft_off + size_t(frames) * kFrameStride > f.m.size)) ||
            (tracks && (!tt_off || tt_off + size_t(tracks) * kTrackStride > f.m.size)))
            return fail("frame / track table out of bounds");
        const uint8_t* ft = f.m.b + ft_off;
        const uint8_t* tt = f.m.b + tt_off;
        struct Pt { uint32_t cell; double x, y, rot; };
        std::vector<Pt> seg;
        auto flush = [&] {
            const int n = int(seg.size());
            if (n >= 5)
                for (int i = 0; i < n; ++i) {
                    double sx = 0, sy = 0, sr = 0;
                    int c = 0;
                    for (int k = std::max(0, i - kWindow); k <= std::min(n - 1, i + kWindow); ++k) sx += seg[k].x, sy += seg[k].y, sr += seg[k].rot, ++c;
                    Follow& o = follow[seg[i].cell];
                    o.dx += sx / c - seg[i].x, o.dy += sy / c - seg[i].y, o.dth += sr / c - seg[i].rot, ++o.n;
                }
            seg.clear();
        };
        for (uint32_t t = 0; t < tracks; ++t) {
            const uint32_t first = rd<uint16_t>(tt + size_t(t) * kTrackStride), count = rd<uint16_t>(tt + size_t(t) * kTrackStride + 2);
            std::map<uint16_t, std::pair<double, double>> prev;
            double px = 0, py = 0, last_x = 0, last_y = 0, last_rot = 0;
            bool have = false, last_front = false;
            for (uint32_t k = 0; k < count && first + k < frames; ++k) {
                const uint32_t cell = rd<uint16_t>(ft + size_t(first + k) * kFrameStride);
                if (cell >= ncells) { flush(); have = false; continue; }
                Part face{};
                bool found = false;
                std::map<uint16_t, std::pair<double, double>> now;
                for (uint32_t j = 0; j < f.cell_count(cell); ++j) {
                    const Part p = f.part(f.cell_first(cell) + j);
                    if (p.flags & 6) continue;
                    if (wiz_face(p.id) && (!found || (wiz_rear(face.id) && !wiz_rear(p.id)))) face = p, found = true;
                    if ((p.id >= 500 && p.id < 600 && !wiz_flap(p.id)) || (p.id >= 1000 && p.id < 1100)) {
                        double cx, cy;
                        centre(f, p, cx, cy);
                        now[p.id] = {cx, cy};
                    }
                }
                if (!found || wiz_rear(face.id)) { flush(); have = false; continue; }
                double hx, hy;
                centre(f, face, hx, hy);
                double rot = rot_of(f, face);
                const bool is_front = face.id == 19 || face.id == 20;
                double mx = 0, my = 0;
                int common = 0;
                for (const auto& e : now) {
                    auto it = prev.find(e.first);
                    if (it != prev.end()) mx += e.second.first - it->second.first, my += e.second.second - it->second.second, ++common;
                }
                // A new view of the head or no piece in common: this stretch of the body path ends here.
                if (have && (!common || is_front != last_front || std::hypot(hx - last_x, hy - last_y) > 40)) { flush(); have = false; }
                if (!have) px = py = 0;
                else {
                    px += mx / common, py += my / common;
                    while (rot - last_rot > 3.14159265) rot -= 6.2831853;
                    while (rot - last_rot < -3.14159265) rot += 6.2831853;
                }
                seg.push_back({cell, hx - px, hy - py, rot});
                prev.swap(now);
                last_x = hx, last_y = hy, last_rot = rot, last_front = is_front, have = true;
            }
            flush();
        }
        for (Follow& o : follow)
            if (o.n) {
                o.dx /= o.n, o.dy /= o.n, o.dth /= o.n;
                const double len = std::hypot(o.dx, o.dy);
                if (len > kMaxMove) o.dx *= kMaxMove / len, o.dy *= kMaxMove / len;
                o.dth = std::max(-kMaxTurn, std::min(kMaxTurn, o.dth));
            }
    }

    // Back views (only hair, or the back of the head): how much such a piece is turned from its usual angle says how the body
    // leans (lying flat in some attacks). Usual angle = the median over every cell that draws it.
    std::map<uint16_t, double> hair_rot;
    {
        std::map<uint16_t, std::vector<double>> seen;
        for (uint32_t c = 0; c < ncells; ++c)
            for (uint32_t k = 0; k < f.cell_count(c); ++k) {
                const Part p = f.part(f.cell_first(c) + k);
                if (!(p.flags & 6) && (wiz_root(p.id) || wiz_rear(p.id))) seen[p.id].push_back(rot_of(f, p));
            }
        for (auto& e : seen) {
            std::vector<double>& v = e.second;
            for (double& a : v) {
                while (a - v[0] > 3.14159265) a -= 6.2831853;
                while (a - v[0] < -3.14159265) a += 6.2831853;
            }
            std::nth_element(v.begin(), v.begin() + v.size() / 2, v.end());
            hair_rot[e.first] = v[v.size() / 2];
        }
    }

    std::vector<uint8_t> parts(f.rec(0), f.rec(0) + size_t(nparts) * kPartStride), vsets;
    std::vector<uint32_t> new_first(ncells), new_count(ncells);
    std::map<std::tuple<uint32_t, bool, int>, uint16_t> placed;  // (head id and vertex set, front view, piece) -> new set
    HeadgearStats s;
    for (uint32_t c = 0; c < ncells; ++c) {
        const uint32_t first = f.cell_first(c), n = f.cell_count(c);
        new_first[c] = first, new_count[c] = n;
        bool wearing = false;
        bool flap = false, collar = false;
        int fk = -1, hair_k = -1;
        for (uint32_t k = 0; k < n; ++k) {
            const Part p = f.part(first + k);
            if (p.flags & 6) continue;
            wearing |= p.id == 573 || p.id == 575 || p.id == 576;
            flap |= wiz_flap(p.id);
            collar |= p.id == 563 || p.id == 564;
            // hair anchor: a fully drawn piece, not a fading after-image copy (col != 0), when there is one
            if (wiz_root(p.id) && (hair_k < 0 || (f.part(first + uint32_t(hair_k)).col != 0 && p.col == 0))) hair_k = int(k);
            if (wiz_face(p.id) && (fk < 0 || (wiz_rear(f.part(first + uint32_t(fk)).id) && !wiz_rear(p.id)))) fk = int(k);
        }
        if (wearing) continue;
        if (fk < 0 && hair_k < 0) {  // a body layer with no head: only the fallen hood goes
            if (!flap) continue;
            new_first[c] = uint32_t(parts.size() / kPartStride);
            for (uint32_t k = 0; k < n; ++k) {
                const uint8_t* rec = f.rec(first + k);
                const size_t o = parts.size();
                parts.insert(parts.end(), rec, rec + kPartStride);
                if (wiz_flap(f.part(first + k).id)) parts[o] |= 2, ++s.hidden;
            }
            continue;
        }
        const uint32_t anchor_k = uint32_t(fk >= 0 ? fk : hair_k);
        const Part face = f.part(first + anchor_k);
        const uint8_t* face_rec = f.rec(first + anchor_k);
        const bool is_front = fk >= 0 && (face.id == 19 || face.id == 20);
        const Set& set = is_front ? front : side;
        double hx, hy, th;
        auto lean = [&](const Part& p) {
            auto it = hair_rot.find(p.id);
            if (it == hair_rot.end()) return 0.0;
            double d = rot_of(f, p) - it->second;
            while (d > 3.14159265) d -= 6.2831853;
            while (d < -3.14159265) d += 6.2831853;
            return d;
        };
        if (fk >= 0 && !wiz_rear(face.id)) {
            centre(f, face, hx, hy);
            th = rot_of(f, face) - set.rot;
        } else if (fk >= 0) {  // back of the head: its own angle is not the face's, so nearly upright plus its lean
            centre(f, face, hx, hy);
            th = -0.1745 - set.rot + lean(face);
        } else {
            const WizRoot* root = wiz_root(face.id);
            f.aff(face).apply(root->x * kProToVita, root->y * kProToVita, hx, hy);
            hy -= 6;
            th = -0.1745 - set.rot + lean(face);  // the head is hidden: nearly upright, turned as far as the hair leans
        }
        const Follow& fol = follow[c];
        const bool followed = fk >= 0 && fol.n && (std::abs(fol.dx) > 0.01 || std::abs(fol.dy) > 0.01 || std::abs(fol.dth) > 0.001);
        if (followed) hx += fol.dx, hy += fol.dy, th += fol.dth;
        const double cs = std::cos(th), sn = std::sin(th);
        const bool keep_hair = face.id == 14 && !collar;  // knocked back: the head is far off, the hair joins it to the body
        bool bad = false;
        auto emit = [&](const Card& cd, int which, double ox = 0, double oy = 0) {
            auto key = std::make_tuple((uint32_t(face.id) << 16) | face.vs, is_front, which);
            auto it = followed ? placed.end() : placed.find(key);  // a followed hood is this cell's own
            uint16_t at;
            if (it != placed.end()) at = it->second;
            else {
                const size_t idx = f.m.vsets + vsets.size() / kVsetStride;
                if (idx >= 0xffff) { bad = true; return; }
                at = uint16_t(idx);
                const size_t o = vsets.size();
                vsets.resize(o + kVsetStride);
                // Side view: the tail turns down behind the collar.
                double vx[6], vy[6];
                const bool tail = !is_front && which == 0;
                for (int v = 0; v < 6; ++v) {
                    vx[v] = rf.xy(cd.p.vs, v, 0), vy[v] = rf.xy(cd.p.vs, v, 1);
                    if (!tail) continue;
                    constexpr double kPivX = 18, kPivY = -103, kCos = 0.819648, kSin = 0.572867, kScale = 0.9;
                    const double tx = vx[v] - kPivX, ty = vy[v] - kPivY;
                    vx[v] = kPivX + kScale * (kCos * tx + kSin * ty);
                    vy[v] = kPivY + kScale * (-kSin * tx + kCos * ty);
                }
                for (int v = 0; v < 6; ++v) {
                    const double dx = vx[v] - set.cx;
                    const double dy = vy[v] - set.cy;
                    put_vertex(vsets, o, v, (cs * dx - sn * dy) + hx + ox, (sn * dx + cs * dy) + hy + oy,
                               f.rgba(face.vs, v),  // the face's shading in this pose
                               rf.uv(cd.p.vs, v, 0), rf.uv(cd.p.vs, v, 1));
                }
                if (!followed) placed.emplace(key, at);
            }
            const size_t o = parts.size();
            parts.insert(parts.end(), cd.rec, cd.rec + kPartStride);
            parts[o] = face.flags;
            parts[o + 3] = face_rec[3];
            wr<uint16_t>(&parts[o + 4], face.vis);
            wr<uint16_t>(&parts[o + 8], face.col);
            wr<uint16_t>(&parts[o + 0xa], at);
        };
        new_first[c] = uint32_t(parts.size() / kPartStride);
        const bool rear = fk < 0 || wiz_rear(face.id);
        std::vector<uint8_t> head;  // his head and hair, drawn after the hood's back pieces
        auto copy = [&](uint32_t pi, std::vector<uint8_t>& to) {
            const uint8_t* rec = f.rec(pi);
            const size_t o = to.size();
            to.insert(to.end(), rec, rec + kPartStride);
            const uint16_t id = f.part(pi).id;
            if (wiz_flap(id) || (!keep_hair && wiz_covered(id))) to[o] |= 2, ++s.hidden;
        };
        // Draw order ("tail + hood over cloak"): body before the head, liner, head, rest of the body (cloak, robe), tail, rim.
        auto is_head = [](uint16_t id) { return id < 100 || (id >= 200 && id < 300); };
        int head_k = -1;
        for (uint32_t k = 0; k < n; ++k) {
            const Part p = f.part(first + k);
            if (!is_head(p.id)) continue;
            copy(first + k, head);
            if (head_k < 0 && !(p.flags & 6)) head_k = int(k);
        }
        for (uint32_t k = 0; k < n; ++k) {
            if (int(k) == head_k) {
                if (!rear) emit(set.inside, 1);
                parts.insert(parts.end(), head.begin(), head.end());
            }
            if (!is_head(f.part(first + k).id)) copy(first + k, parts);
        }
        // Straight from behind (back of the head, id 3): the side hood bulges backwards from the face, so it is centred
        // on the head instead.
        const double bx = face.id == 3 ? 18 : 0, by = face.id == 3 ? 8 : 0;
        emit(set.tip, 0, bx, by);
        emit(set.rim, 2, bx, by);
        if (bad) return fail("vertex set table overflow");
        new_count[c] = uint32_t(parts.size() / kPartStride) - new_first[c];
        ++s.worn_cells;
    }

    std::vector<uint8_t> out = write_out(f, parts, vsets, new_first, new_count, why);
    if (out.empty()) return out;
    s.parts_in = nparts, s.parts_out = uint32_t(parts.size() / kPartStride), s.vsets_in = f.m.vsets;
    s.vsets_out = uint32_t(f.m.vsets + vsets.size() / kVsetStride), s.cells = ncells;
    if (st) *st = s;
    return out;
}

}  // namespace

bool vita_is_fighter(const uint8_t* img, size_t size) {
    return stem_is(img, size, "Fighter00.mbs") || stem_is(img, size, "Fighter00_select.mbs");
}

bool vita_is_wizard(const uint8_t* img, size_t size) {
    return stem_is(img, size, "Wizard00.mbs") || stem_is(img, size, "Wizard00_select.mbs");
}

std::vector<uint8_t> vita_helmet_off(const uint8_t* img, size_t size, std::string* why, const uint8_t* ref, size_t ref_size,
                                     uint32_t guest_base, uint32_t ref_guest_base, HeadgearStats* st) noexcept {
    try {
        return build_helmet_off(img, size, ref, ref_size, guest_base, ref_guest_base, st, why);
    } catch (const std::exception& e) {
        if (why) *why = e.what();
        return {};
    }
}

std::vector<uint8_t> vita_wizard_hood(const uint8_t* img, size_t size, std::string* why, const uint8_t* ref, size_t ref_size,
                                      uint32_t guest_base, uint32_t ref_guest_base, HeadgearStats* st) noexcept {
    try {
        return build_wizard_hood(img, size, ref, ref_size, guest_base, ref_guest_base, st, why);
    } catch (const std::exception& e) {
        if (why) *why = e.what();
        return {};
    }
}

}  // namespace customize
