// Fighter helmet-off MBS rebuild, see mbs_helmet_off.h. Method and numbers come from our own offline prototype;
// the transforms are rebuilt here from the loaded file.
#include "mbs_helmet_off.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <exception>
#include <filesystem>
#include <map>
#include <tuple>

#include "cpk.h"

namespace dcp::formats {
namespace {

constexpr size_t kHdr = 0x120;
constexpr int kSlotUv = 1, kSlotPos = 2, kSlotPart = 4, kSlotCell = 6;
constexpr size_t kUvStride = 48, kPosStride = 48, kPartStride = 16, kCellStride = 28;
constexpr double kAtlas = 4096;  // atlas 0 (body) is 4096 x 4096; UVs are normalized

// Bare-head template: IDLE_A cell 190 (standing, hair down), pieces in its draw order.
constexpr uint32_t kTemplateCell = 190, kHelmetIdleCell = 309;
constexpr uint16_t kTemplateIds[4] = {1203, 1201, 1200, 1202};
constexpr uint16_t kFace = 1200, kGorget = 1040, kHelmetFront = 1100;
// Arm overlay cells (track 1 of IDLE_A / S_IDLE_A) that hold the helmet in the hand: not worn although they have
// enough body parts and no bare head.
constexpr uint32_t kHeldOverlay[] = {251, 252, 253, 286, 287, 288};
constexpr uint16_t kEyes[] = {1104, 1106, 1111, 1116, 1117};          // visor inserts
constexpr uint16_t kLoose[] = {1118, 1130, 1132, 1134, 1135};         // in the hand / on the ground / flying

// Per helmet view: offset of the head in that view's atlas texture space relative to view 1100 (texture px).
// x / y base = visor skin centroid shift (or helmet metal centroid where no skin shows) from the prototype; the y
// value includes the tuning (+ = lower) that puts the chin on the collar like the real bare-head IDLE_A cells:
// 1100 +6, 1101 +11, 1102 +18, 1103 +6, 1105 +4, 1107 +6, 1110 0, 1113 0, 1115 +14, 1120 +28, 1122 +4, 1127 +4.
struct View { uint16_t id; double dx, dy; };
constexpr View kViews[] = {
    {1100, 0.000, 6.000},       {1101, 588.432, 297.883},   {1102, 906.548, -842.031},  {1103, -303.944, 568.794},
    {1105, -2351.242, 1008.153}, {1107, -472.123, 824.543}, {1110, 712.378, 762.236},   {1113, 378.204, 583.837},
    {1115, 209.474, -583.973},  {1120, 1072.875, 755.776},  {1122, -683.459, -560.330}, {1127, -260.112, 289.552},
};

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

struct Part {
    uint16_t id;
    uint8_t flags;
    uint16_t vis, uv, col, pos;
};

struct File {
    const uint8_t* b = nullptr;
    size_t size = 0;
    uint64_t off[14] = {};
    uint32_t parts = 0, cells = 0, uvs = 0, pos = 0;

    const uint8_t* sec(int s) const { return b + off[s]; }
    Part part(uint32_t i) const {
        const uint8_t* p = sec(kSlotPart) + size_t(i) * kPartStride;
        return {rd<uint16_t>(p), p[5], rd<uint16_t>(p + 8), rd<uint16_t>(p + 0xa), rd<uint16_t>(p + 0xc), rd<uint16_t>(p + 0xe)};
    }
    uint32_t cell_first(uint32_t c) const { return rd<uint32_t>(sec(kSlotCell) + size_t(c) * kCellStride + 0x10); }
    uint16_t cell_count(uint32_t c) const { return rd<uint16_t>(sec(kSlotCell) + size_t(c) * kCellStride + 0x16); }
    float uv(uint16_t r, int v, int k) const { return rd<float>(sec(kSlotUv) + r * kUvStride + v * 8 + k * 4); }
    float xy(uint16_t r, int v, int k) const { return rd<float>(sec(kSlotPos) + r * kPosStride + v * 8 + k * 4); }

    // Texture pixel -> position: affine least-squares fit over the 4 fan corners (v1..v4).
    M3 aff(const Part& p) const {
        double ata[3][3] = {}, atq[3][2] = {};
        for (int v = 1; v <= 4; ++v) {
            double a[3] = {uv(p.uv, v, 0) * kAtlas, uv(p.uv, v, 1) * kAtlas, 1.0};
            double q[2] = {xy(p.pos, v, 0), xy(p.pos, v, 1)};
            for (int i = 0; i < 3; ++i) {
                for (int j = 0; j < 3; ++j) ata[i][j] += a[i] * a[j];
                for (int k = 0; k < 2; ++k) atq[i][k] += a[i] * q[k];
            }
        }
        // Solve ata * X = atq (3x3, Cramer).
        auto det3 = [](double m[3][3]) {
            return m[0][0] * (m[1][1] * m[2][2] - m[1][2] * m[2][1]) - m[0][1] * (m[1][0] * m[2][2] - m[1][2] * m[2][0]) +
                   m[0][2] * (m[1][0] * m[2][1] - m[1][1] * m[2][0]);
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
};

bool in(const uint16_t* a, size_t n, uint16_t v) {
    for (size_t i = 0; i < n; ++i)
        if (a[i] == v) return true;
    return false;
}

size_t align16(size_t v) { return (v + 15) & ~size_t(15); }

bool stem_is(const uint8_t* img, size_t size, const char* stem) {
    return img && size >= kHdr && std::memcmp(img, "FMBS", 4) == 0 &&
           std::strncmp(reinterpret_cast<const char*>(img + 0x80), stem, 0x20) == 0;
}

const char* open(File& f, const uint8_t* img, size_t size) {
    if (rd<uint16_t>(img + 0x14) != 0x72 || (img[0x17] & 1)) return "unexpected version / big-endian";
    f.b = img, f.size = size;
    const bool relocated = img[0x17] & 4;
    for (int s = 0; s < 14; ++s) {
        uint64_t v = rd<uint64_t>(img + 0xb0 + 8 * s);
        if (v && relocated) v -= reinterpret_cast<uint64_t>(img);
        if (v >= size) return "section outside the file";
        f.off[s] = v;
    }
    f.parts = rd<uint32_t>(img + 0x50), f.uvs = rd<uint16_t>(img + 0x56), f.pos = rd<uint16_t>(img + 0x58);
    f.cells = rd<uint16_t>(img + 0x62);
    if (!f.off[kSlotPart] || !f.off[kSlotPos] || !f.off[kSlotCell] || !f.off[kSlotUv] ||
        f.off[kSlotPart] + size_t(f.parts) * kPartStride > size || f.off[kSlotPos] + size_t(f.pos) * kPosStride > size ||
        f.off[kSlotCell] + size_t(f.cells) * kCellStride > size || f.off[kSlotUv] + size_t(f.uvs) * kUvStride > size)
        return "section sizes do not fit";
    for (uint32_t c = 0; c < f.cells; ++c)
        if (size_t(f.cell_first(c)) + f.cell_count(c) > f.parts) return "cell part run outside the part table";
    for (uint32_t i = 0; i < f.parts; ++i) {
        Part p = f.part(i);
        if (p.uv >= f.uvs || p.pos >= f.pos) return "part index out of range";
    }
    return nullptr;
}

// Template + calibration from Fighter00.mbs (view 1100 against the bare-head idle, aligned on the gorget).
struct Head {
    const uint8_t* rec[4];        // template part records (cell 190)
    uint16_t uv[4];
    M3 tmpl[4];                   // piece texture -> face texture
    std::map<uint16_t, M3> view;  // face texture -> helmet view texture
};

const char* calibrate(const File& f, Head& h) {
    if (f.cells <= kHelmetIdleCell) return "too few cells";
    Part tp[4], face, g190, g309, h309;
    for (int k = 0; k < 4; ++k)
        if (!f.find(kTemplateCell, kTemplateIds[k], tp[k])) return "template cell 190 has no bare head";
    if (!f.find(kTemplateCell, kFace, face) || !f.find(kTemplateCell, kGorget, g190) ||
        !f.find(kHelmetIdleCell, kGorget, g309) || !f.find(kHelmetIdleCell, kHelmetFront, h309))
        return "calibration cells 190 / 309 do not match";
    int k = 0;  // draw order in cell 190 must be 1203, 1201, 1200, 1202
    for (uint32_t i = 0; i < f.cell_count(kTemplateCell); ++i) {
        const uint8_t* rec = f.sec(kSlotPart) + size_t(f.cell_first(kTemplateCell) + i) * kPartStride;
        uint16_t id = rd<uint16_t>(rec);
        if (id < 1200 || id >= 1300) continue;
        if (k >= 4 || id != kTemplateIds[k]) return "template order differs";
        h.rec[k++] = rec;
    }
    if (k != 4) return "template piece count differs";
    M3 af = f.aff(face), iaf, ig190, ih309;
    if (!inverse(af, iaf) || !inverse(f.aff(g190), ig190) || !inverse(f.aff(h309), ih309)) return "singular fit";
    const M3 r1100 = ih309 * f.aff(g309) * ig190 * af;
    for (int j = 0; j < 4; ++j) h.tmpl[j] = iaf * f.aff(tp[j]), h.uv[j] = tp[j].uv;
    for (const View& v : kViews) {
        M3 t;
        t.m[0][2] = v.dx, t.m[1][2] = v.dy;
        h.view[v.id] = t * r1100;
    }
    return nullptr;
}

std::vector<uint8_t> build(const uint8_t* img, size_t size, const uint8_t* ref, size_t ref_size, HelmetOffStats* st,
                           std::string* why) {
    auto fail = [&](const char* w) {
        if (why) *why = w;
        return std::vector<uint8_t>{};
    };
    const bool main = stem_is(img, size, "Fighter00.mbs");
    if (!main && !stem_is(img, size, "Fighter00_select.mbs")) return fail("not a Fighter00 sprite bank");
    if (main) ref = img, ref_size = size;
    if (!stem_is(ref, ref_size, "Fighter00.mbs")) return fail("no Fighter00.mbs to take the bare head from");
    File f, r;
    if (const char* e = open(f, img, size)) return fail(e);
    if (const char* e = main ? nullptr : open(r, ref, ref_size)) return fail(e);
    const File& rf = main ? f : r;
    Head head;
    if (const char* e = calibrate(rf, head)) return fail(e);

    // UVs: the main file has the head pieces; the select bank (same atlas layout) gets their 4 records appended.
    std::vector<uint8_t> uvs;
    uint16_t head_uv[4];
    for (int k = 0; k < 4; ++k) head_uv[k] = head.uv[k];
    if (!main) {
        if (f.uvs + 4 > 0xffff) return fail("uv table overflow");
        uvs.assign(f.sec(kSlotUv), f.sec(kSlotUv) + size_t(f.uvs) * kUvStride);
        for (int k = 0; k < 4; ++k) {
            const uint8_t* u = rf.sec(kSlotUv) + size_t(head.uv[k]) * kUvStride;
            uvs.insert(uvs.end(), u, u + kUvStride);
            head_uv[k] = uint16_t(f.uvs + k);
        }
    }

    // Which cells wear the helmet.
    std::vector<uint8_t> worn(f.cells, 0);
    HelmetOffStats s;
    for (uint32_t c = 0; c < f.cells; ++c) {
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
    std::vector<int32_t> cell_of(f.parts, -1);
    for (uint32_t c = 0; c < f.cells; ++c)
        for (uint32_t k = 0; k < f.cell_count(c); ++k) cell_of[f.cell_first(c) + k] = int32_t(c);

    // New part table (original order, each helmet part -> 4) and new position records.
    std::vector<uint8_t> parts, pos(f.sec(kSlotPos), f.sec(kSlotPos) + size_t(f.pos) * kPosStride);
    parts.reserve((size_t(f.parts) + 6000) * kPartStride);
    std::vector<uint32_t> remap(size_t(f.parts) + 1);
    std::map<std::tuple<uint16_t, uint16_t, int>, uint16_t> placed;  // (helmet pos record, view, piece) -> new pos
    std::vector<uint8_t> worn_counted(f.cells, 0);
    for (uint32_t i = 0; i < f.parts; ++i) {
        remap[i] = uint32_t(parts.size() / kPartStride);
        const uint8_t* rec = f.sec(kSlotPart) + size_t(i) * kPartStride;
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
                parts[at + 5] |= 2;  // hidden (DrawCmd_Execute 0x5a9745 skips it)
            }
            ++s.hidden;
            continue;
        }
        if (!worn_counted[c]) worn_counted[c] = 1, ++s.worn_cells;
        ++s.replaced;
        const M3 base = f.aff(p) * v->second;
        for (int k = 0; k < 4; ++k) {
            auto key = std::make_tuple(p.pos, p.id, k);
            auto it = placed.find(key);
            uint16_t at;
            if (it != placed.end()) at = it->second;
            else {
                size_t n = pos.size() / kPosStride;
                if (n > 0xffff) return fail("position table overflow");
                at = uint16_t(n);
                const M3 m = base * head.tmpl[k];
                pos.resize(pos.size() + kPosStride);
                uint8_t* o = &pos[n * kPosStride];
                for (int vx = 0; vx < 6; ++vx) {
                    double x, y;
                    m.apply(rf.uv(head.uv[k], vx, 0) * kAtlas, rf.uv(head.uv[k], vx, 1) * kAtlas, x, y);
                    wr<float>(o + vx * 8, float(x)), wr<float>(o + vx * 8 + 4, float(y));
                }
                placed.emplace(key, at);
            }
            size_t o = parts.size();
            parts.insert(parts.end(), head.rec[k], head.rec[k] + kPartStride);
            parts[o + 5] = p.flags;                // helmet's sampler / flags
            parts[o + 7] = rec[7];                 // helmet's texture slot (the body atlas)
            wr<uint16_t>(&parts[o + 8], p.vis);    // helmet's visibility group
            wr<uint16_t>(&parts[o + 0xa], head_uv[k]);
            wr<uint16_t>(&parts[o + 0xc], p.col);  // helmet's shading row in this pose
            wr<uint16_t>(&parts[o + 0xe], at);
        }
    }
    remap[f.parts] = uint32_t(parts.size() / kPartStride);
    const size_t new_parts = parts.size() / kPartStride, new_pos = pos.size() / kPosStride;
    if (new_pos > 0xffff) return fail("position table overflow");

    // Output: the input (unrelocated) + new PosSet + new Part table (+ new UvSet) + footer.
    const size_t pos_at = align16(size), part_at = align16(pos_at + pos.size()), uv_at = align16(part_at + parts.size());
    const size_t foot_at = align16(uv_at + uvs.size());
    std::vector<uint8_t> out(foot_at + 0x10, 0);
    std::memcpy(out.data(), img, size);
    for (int s2 = 0; s2 < 14; ++s2) wr<uint64_t>(&out[0xb0 + 8 * s2], f.off[s2]);
    out[0x17] &= uint8_t(~4);
    std::memcpy(&out[pos_at], pos.data(), pos.size());
    std::memcpy(&out[part_at], parts.data(), parts.size());
    if (!uvs.empty()) {
        std::memcpy(&out[uv_at], uvs.data(), uvs.size());
        wr<uint64_t>(&out[0xb0 + 8 * kSlotUv], uv_at);
        wr<uint16_t>(&out[0x56], uint16_t(uvs.size() / kUvStride));
    }
    std::memcpy(&out[foot_at], "FEOC\0\0\0\0\x10\0\0\0\0\0\0\0", 0x10);
    wr<uint64_t>(&out[0xb0 + 8 * kSlotPos], pos_at);
    wr<uint64_t>(&out[0xb0 + 8 * kSlotPart], part_at);
    wr<uint16_t>(&out[0x58], uint16_t(new_pos));
    wr<uint32_t>(&out[0x50], uint32_t(new_parts));
    wr<uint32_t>(&out[4], uint32_t(out.size() - kHdr - 0x10));
    uint8_t* cells = &out[f.off[kSlotCell]];
    for (uint32_t c = 0; c < f.cells; ++c) {
        uint32_t first = f.cell_first(c), n = f.cell_count(c);
        uint32_t nf = remap[first], nn = remap[first + n] - nf;
        if (nn > 0xffff) return fail("cell part count overflow");
        wr<uint32_t>(cells + size_t(c) * kCellStride + 0x10, nf);
        wr<uint16_t>(cells + size_t(c) * kCellStride + 0x16, uint16_t(nn));
    }
    s.parts_in = f.parts, s.parts_out = uint32_t(new_parts), s.pos_in = f.pos, s.pos_out = uint32_t(new_pos);
    s.cells = f.cells;
    if (st) *st = s;
    return out;
}

// Elf hood ids
constexpr uint16_t kElfHood[] = {1500,1501,1504,1538,1539,1540,1541,1543,1551,1552,1553,1562,1563,1564,1568,1571,1578,1580,1581,1590,1591,1595,1597,1598,1614,1616,1617,1626,1627,1630,1631,1632,1633,1635,1636,1637,1643,1644,1673,1674,1680,1681,1683,1684,1710,1711,1713,1714,1715,1722,1723,1724,1726,1730,1731,1733,1734,1735};

// Sorceress hat ids; 78, 79 = back-jump / run-attack trail pictures (hat painted in)
constexpr uint16_t kSorceressHat[] = {66,70,71,72,73,74,75,76,77,78,79,80,81,82,83,84,85,86,87,88,89,90,91,92,93,94,95,96,97,98,99,1610,1611,1612,1613,1614,1615,1616};

// Dwarf helmet wings
constexpr uint16_t kDwarfWings[] = {1,3,10,13,14,17,24,37,41,44,51,53,71,73};
// Amazon head feather
constexpr uint16_t kAmazonFeather[] = {360,361,362,363,365,366,367,368,370,371,372,373};

// Wizard: a hood ON, from his own art. He wears it up in cells 1984 (side) and 1936 (front). Every other cell with his
// head gets those pieces, moved and turned with the head; his hair and the bare scalp under it are hidden.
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
// Back views have no head piece, only hair: where each such hair piece leaves the head, in atlas pixels.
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

std::vector<uint8_t> build_wizard_hood(const uint8_t* img, size_t size, const uint8_t* ref, size_t ref_size,
                                       HelmetOffStats* st, std::string* why) {
    auto fail = [&](const char* w) {
        if (why) *why = w;
        return std::vector<uint8_t>{};
    };
    const bool main = stem_is(img, size, "Wizard00.mbs");
    if (!main && !stem_is(img, size, "Wizard00_select.mbs")) return fail("not a Wizard00 sprite bank");
    if (main) ref = img, ref_size = size;
    if (!stem_is(ref, ref_size, "Wizard00.mbs")) return fail("no Wizard00.mbs to take the hood from");
    File f, r;
    if (const char* e = open(f, img, size)) return fail(e);
    if (const char* e = main ? nullptr : open(r, ref, ref_size)) return fail(e);
    const File& rf = main ? f : r;

    constexpr uint32_t kSideCell = 1984, kFrontCell = 1936;
    if (rf.cells <= kSideCell) return fail("too few cells");
    struct Card {
        Part p;
        const uint8_t* rec;
        uint16_t uv;
    };
    struct Set {
        double cx, cy, rot;
        Card tip, inside, rim;
    } side, front;
    auto centre = [](const File& x, const Part& p, double& cx, double& cy) {
        cx = cy = 0;
        for (int v = 1; v <= 4; ++v) cx += x.xy(p.pos, v, 0) / 4, cy += x.xy(p.pos, v, 1) / 4;
    };
    auto rot_of = [](const File& x, const Part& p) {
        const M3 a = x.aff(p);
        return std::atan2(a.m[1][0], a.m[0][0]);
    };
    std::vector<uint8_t> uvs(f.sec(kSlotUv), f.sec(kSlotUv) + size_t(f.uvs) * kUvStride);
    uint16_t next_uv = uint16_t(f.uvs);
    auto card = [&](uint32_t cell, uint16_t id, Card& c) {
        for (uint32_t k = 0; k < rf.cell_count(cell); ++k) {
            const uint32_t i = rf.cell_first(cell) + k;
            const Part p = rf.part(i);
            if (p.id != id) continue;
            c.p = p, c.rec = rf.sec(kSlotPart) + size_t(i) * kPartStride, c.uv = next_uv++;
            const uint8_t* u = rf.sec(kSlotUv) + size_t(p.uv) * kUvStride;
            uvs.insert(uvs.end(), u, u + kUvStride);
            return true;
        }
        return false;
    };
    auto make = [&](uint32_t cell, uint16_t head, uint16_t rim, Set& s) {
        Part h;
        if (!rf.find(cell, head, h)) return false;
        centre(rf, h, s.cx, s.cy);
        s.rot = rot_of(rf, h);
        if (!card(cell, 575, s.tip) || !card(cell, 574, s.inside) || !card(cell, rim, s.rim)) return false;
        return true;
    };
    if (f.uvs + 8 > 0xffff) return fail("uv table overflow");
    if (!make(kSideCell, 22, 573, side) || !make(kFrontCell, 20, 576, front)) return fail("hood cells 1984 / 1936 do not match");

    // His head wobbles on its own beside the body (up to about 25 units when running). A hood stuck to the head shows that,
    // so per animation track the head's offset from the body is smoothed, and the hood takes the smoothed offset: it keeps
    // with the body, the face moves a little inside it. Body = what the cloak and robe pieces shared by neighbouring cells do.
    struct Follow { double dx = 0, dy = 0, dth = 0; int n = 0; };
    std::vector<Follow> follow(f.cells);
    {
        constexpr uint32_t kFrameStride = 32, kTrackStride = 24;
        constexpr int kWindow = 5;
        constexpr double kMaxMove = 12, kMaxTurn = 0.2;
        const uint32_t tracks = rd<uint16_t>(img + 0x66), frames = rd<uint16_t>(img + 0x60);
        const uint8_t* ft = f.sec(8);
        const uint8_t* tt = f.sec(10);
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
                if (cell >= f.cells) { flush(); have = false; continue; }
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

    // Back views (only hair, or the back of the head): how much such a piece is turned from its usual angle says how the body leans
    // (lying flat in some attacks). Usual angle = the median over every cell that draws it.
    std::map<uint16_t, double> hair_rot;
    {
        std::map<uint16_t, std::vector<double>> seen;
        for (uint32_t c = 0; c < f.cells; ++c)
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

    std::vector<uint8_t> parts(f.sec(kSlotPart), f.sec(kSlotPart) + size_t(f.parts) * kPartStride);
    std::vector<uint8_t> pos(f.sec(kSlotPos), f.sec(kSlotPos) + size_t(f.pos) * kPosStride);
    std::vector<uint32_t> new_first(f.cells), new_count(f.cells);
    std::map<std::tuple<uint32_t, bool, int>, uint16_t> placed;  // (head id and pos record, front view, piece) -> new pos
    HelmetOffStats s;
    for (uint32_t c = 0; c < f.cells; ++c) {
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
                const uint8_t* rec = f.sec(kSlotPart) + size_t(first + k) * kPartStride;
                const size_t o = parts.size();
                parts.insert(parts.end(), rec, rec + kPartStride);
                if (wiz_flap(rd<uint16_t>(rec))) parts[o + 5] |= 2, ++s.hidden;
            }
            continue;
        }
        const uint32_t anchor_k = uint32_t(fk >= 0 ? fk : hair_k);
        const Part face = f.part(first + anchor_k);
        const uint8_t* face_rec = f.sec(kSlotPart) + size_t(first + anchor_k) * kPartStride;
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
            f.aff(face).apply(root->x, root->y, hx, hy);
            hy -= 6;
            th = -0.1745 - set.rot + lean(face);  // the head is hidden: nearly upright, turned as far as the hair leans
        }
        const Follow& fol = follow[c];
        const bool followed = fk >= 0 && fol.n && (std::abs(fol.dx) > 0.01 || std::abs(fol.dy) > 0.01 || std::abs(fol.dth) > 0.001);
        if (followed) hx += fol.dx, hy += fol.dy, th += fol.dth;
        const double cs = std::cos(th), sn = std::sin(th);
        const bool keep_hair = face.id == 14 && !collar;  // knocked back: the head is far off, the hair joins it to the body
        bool bad = false;
        auto emit = [&](const Card& cd, int which, double scale = 1, double ox = 0, double oy = 0) {
            auto key = std::make_tuple((uint32_t(face.id) << 16) | face.pos, is_front, which);
            auto it = followed ? placed.end() : placed.find(key);  // a followed hood is this cell's own
            uint16_t at;
            if (it != placed.end()) at = it->second;
            else {
                const size_t idx = pos.size() / kPosStride;
                if (idx > 0xffff) { bad = true; return; }
                at = uint16_t(idx);
                pos.resize(pos.size() + kPosStride);
                uint8_t* o = &pos[idx * kPosStride];
                // Side view: the tail turns down behind the collar.
                double vx[6], vy[6];
                const bool tail = !is_front && which == 0;
                for (int v = 0; v < 6; ++v) {
                    vx[v] = rf.xy(cd.p.pos, v, 0), vy[v] = rf.xy(cd.p.pos, v, 1);
                    if (!tail) continue;
                    constexpr double kPivX = 18, kPivY = -103, kCos = 0.819648, kSin = 0.572867, kScale = 0.9;
                    const double tx = vx[v] - kPivX, ty = vy[v] - kPivY;
                    vx[v] = kPivX + kScale * (kCos * tx + kSin * ty);
                    vy[v] = kPivY + kScale * (-kSin * tx + kCos * ty);
                }
                for (int v = 0; v < 6; ++v) {
                    const double dx = vx[v] - set.cx;
                    const double dy = vy[v] - set.cy;
                    wr<float>(o + v * 8, float(scale * (cs * dx - sn * dy) + hx + ox));
                    wr<float>(o + v * 8 + 4, float(scale * (sn * dx + cs * dy) + hy + oy));
                }
                if (!followed) placed.emplace(key, at);
            }
            const size_t o = parts.size();
            parts.insert(parts.end(), cd.rec, cd.rec + kPartStride);
            parts[o + 5] = face.flags;
            parts[o + 7] = face_rec[7];
            wr<uint16_t>(&parts[o + 8], face.vis);
            wr<uint16_t>(&parts[o + 0xa], cd.uv);
            wr<uint16_t>(&parts[o + 0xc], face.col);
            wr<uint16_t>(&parts[o + 0xe], at);
        };
        new_first[c] = uint32_t(parts.size() / kPartStride);
        const bool rear = fk < 0 || wiz_rear(face.id);
        std::vector<uint8_t> head;  // his head and hair, drawn after the hood's back pieces
        auto copy = [&](const uint8_t* rec, std::vector<uint8_t>& to) {
            const size_t o = to.size();
            to.insert(to.end(), rec, rec + kPartStride);
            const uint16_t id = rd<uint16_t>(rec);
            if (wiz_flap(id) || (!keep_hair && wiz_covered(id))) to[o + 5] |= 2, ++s.hidden;
        };
        // Draw order ("tail + hood over cloak"): body before the head, liner, head, rest of the body (cloak, robe), tail, rim.
        auto is_head = [](uint16_t id) { return id < 100 || (id >= 200 && id < 300); };
        int head_k = -1;
        for (uint32_t k = 0; k < n; ++k) {
            const uint8_t* rec = f.sec(kSlotPart) + size_t(first + k) * kPartStride;
            if (!is_head(rd<uint16_t>(rec))) continue;
            copy(rec, head);
            if (head_k < 0 && !(rec[5] & 6)) head_k = int(k);
        }
        for (uint32_t k = 0; k < n; ++k) {
            const uint8_t* rec = f.sec(kSlotPart) + size_t(first + k) * kPartStride;
            if (int(k) == head_k) {
                if (!rear) emit(set.inside, 1);
                parts.insert(parts.end(), head.begin(), head.end());
            }
            if (!is_head(rd<uint16_t>(rec))) copy(rec, parts);
        }
        // Straight from behind (back of the head, id 3): the side hood bulges backwards from the face, so it is centred
        // on the head instead.
        const double bx = face.id == 3 ? 18 : 0, by = face.id == 3 ? 8 : 0;
        emit(set.tip, 0, 1, bx, by);
        emit(set.rim, 2, 1, bx, by);
        if (bad) return fail("position table overflow");
        new_count[c] = uint32_t(parts.size() / kPartStride) - new_first[c];
        if (new_count[c] > 0xffff) return fail("cell part count overflow");
        ++s.worn_cells;
    }

    const size_t pos_at = align16(size), part_at = align16(pos_at + pos.size()), uv_at = align16(part_at + parts.size());
    const size_t foot_at = align16(uv_at + uvs.size());
    std::vector<uint8_t> out(foot_at + 0x10, 0);
    std::memcpy(out.data(), img, size);
    for (int s2 = 0; s2 < 14; ++s2) wr<uint64_t>(&out[0xb0 + 8 * s2], f.off[s2]);
    out[0x17] &= uint8_t(~4);
    std::memcpy(&out[pos_at], pos.data(), pos.size());
    std::memcpy(&out[part_at], parts.data(), parts.size());
    std::memcpy(&out[uv_at], uvs.data(), uvs.size());
    std::memcpy(&out[foot_at], "FEOC\0\0\0\0\x10\0\0\0\0\0\0\0", 0x10);
    wr<uint64_t>(&out[0xb0 + 8 * kSlotUv], uv_at);
    wr<uint16_t>(&out[0x56], uint16_t(uvs.size() / kUvStride));
    wr<uint64_t>(&out[0xb0 + 8 * kSlotPos], pos_at);
    wr<uint64_t>(&out[0xb0 + 8 * kSlotPart], part_at);
    wr<uint16_t>(&out[0x58], uint16_t(pos.size() / kPosStride));
    wr<uint32_t>(&out[0x50], uint32_t(parts.size() / kPartStride));
    wr<uint32_t>(&out[4], uint32_t(out.size() - kHdr - 0x10));
    uint8_t* cells = &out[f.off[kSlotCell]];
    for (uint32_t c = 0; c < f.cells; ++c) {
        wr<uint32_t>(cells + size_t(c) * kCellStride + 0x10, new_first[c]);
        wr<uint16_t>(cells + size_t(c) * kCellStride + 0x16, uint16_t(new_count[c]));
    }
    s.parts_in = f.parts, s.parts_out = uint32_t(parts.size() / kPartStride), s.pos_in = f.pos;
    s.pos_out = uint32_t(pos.size() / kPosStride), s.cells = f.cells;
    if (st) *st = s;
    return out;
}

std::vector<uint8_t> build_hood_off(const uint8_t* img, size_t size, HelmetOffStats* st, std::string* why) {
    auto fail = [&](const char* w) {
        if (why) *why = w;
        return std::vector<uint8_t>{};
    };
    const bool elf = mbs_is_elf(img, size);
    const bool dwarf = mbs_is_dwarf(img, size);
    const bool amazon = mbs_is_amazon(img, size);
    if (!elf && !dwarf && !amazon && !mbs_is_sorceress(img, size)) return fail("not an Elf00, Sorceress00, Dwarf00 or Amazon00 sprite bank");
    File f;
    if (const char* e = open(f, img, size)) return fail(e);
    std::vector<uint8_t> out(img, img + size);
    for (int s2 = 0; s2 < 14; ++s2) wr<uint64_t>(&out[0xb0 + 8 * s2], f.off[s2]);
    out[0x17] &= uint8_t(~4);
    HelmetOffStats s;
    uint8_t* parts = &out[f.off[kSlotPart]];
    for (uint32_t i = 0; i < f.parts; ++i) {
        uint8_t* rec = parts + size_t(i) * kPartStride;
        const uint16_t id = rd<uint16_t>(rec);
        if (elf ? in(kElfHood, sizeof kElfHood / sizeof kElfHood[0], id)
                : amazon ? in(kAmazonFeather, sizeof kAmazonFeather / sizeof kAmazonFeather[0], id)
                : dwarf ? in(kDwarfWings, sizeof kDwarfWings / sizeof kDwarfWings[0], id)
                        : in(kSorceressHat, sizeof kSorceressHat / sizeof kSorceressHat[0], id))
            rec[5] |= 2, ++s.hidden;
    }
    s.parts_in = s.parts_out = f.parts, s.pos_in = s.pos_out = f.pos, s.cells = f.cells;
    if (st) *st = s;
    return out;
}

}  // namespace

bool mbs_is_dwarf(const uint8_t* img, size_t size) {
    return stem_is(img, size, "Dwarf00.mbs") || stem_is(img, size, "Dwarf00_select.mbs");
}

bool mbs_is_wizard(const uint8_t* img, size_t size) {
    return stem_is(img, size, "Wizard00.mbs") || stem_is(img, size, "Wizard00_select.mbs");
}

bool mbs_is_wizard_main(const uint8_t* img, size_t size) { return stem_is(img, size, "Wizard00.mbs"); }

std::vector<uint8_t> mbs_wizard_hood(const uint8_t* img, size_t size, HelmetOffStats* st, std::string* why,
                                     const uint8_t* ref, size_t ref_size) noexcept {
    try {
        return build_wizard_hood(img, size, ref, ref_size, st, why);
    } catch (const std::exception& e) {
        if (why) *why = e.what();
        return {};
    }
}

bool mbs_is_amazon(const uint8_t* img, size_t size) {
    return stem_is(img, size, "Amazon00.mbs") || stem_is(img, size, "Amazon00_select.mbs");
}

bool mbs_is_sorceress(const uint8_t* img, size_t size) {
    return stem_is(img, size, "Sorceress00.mbs") || stem_is(img, size, "Sorceress00_select.mbs");
}

bool mbs_is_elf(const uint8_t* img, size_t size) {
    return stem_is(img, size, "Elf00.mbs") || stem_is(img, size, "Elf00_select.mbs");
}

std::vector<uint8_t> mbs_hood_off(const uint8_t* img, size_t size, HelmetOffStats* st, std::string* why) noexcept {
    try {
        return build_hood_off(img, size, st, why);
    } catch (const std::exception& e) {
        if (why) *why = e.what();
        return {};
    }
}

bool mbs_is_fighter(const uint8_t* img, size_t size) {
    return stem_is(img, size, "Fighter00.mbs") || stem_is(img, size, "Fighter00_select.mbs");
}

bool mbs_is_fighter_main(const uint8_t* img, size_t size) { return stem_is(img, size, "Fighter00.mbs"); }

std::vector<uint8_t> mbs_helmet_off(const uint8_t* img, size_t size, HelmetOffStats* st, std::string* why,
                                    const uint8_t* ref, size_t ref_size) noexcept {
    try {
        return build(img, size, ref, ref_size, st, why);
    } catch (const std::exception& e) {
        if (why) *why = e.what();
        return {};
    }
}

bool cpk_read_file(const std::string& cpk, const std::string& path, std::vector<uint8_t>* out) noexcept {
    try {
        CpkArchive a{std::filesystem::path(cpk)};
        const CpkEntry* e = a.find(path);
        if (!e) return false;
        *out = a.read(*e);
        return true;
    } catch (const std::exception&) {
        return false;
    }
}

}  // namespace dcp::formats
