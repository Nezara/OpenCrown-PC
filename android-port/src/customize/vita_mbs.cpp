// See vita_mbs.h.
#include "customize/vita_mbs.h"

#include <cctype>
#include <cmath>
#include <cstring>
#include <map>
#include <set>
#include <tuple>

#include "hle/customize_pieces.h"

namespace customize {
namespace {

template <class T> T rd(const uint8_t* p) {
    T v;
    std::memcpy(&v, p, sizeof v);
    return v;
}

}  // namespace

uint16_t VitaMbs::part_vset(uint32_t i) const { return rd<uint16_t>(part(i) + 0xa); }
uint32_t VitaMbs::cell_first(uint32_t c) const { return rd<uint32_t>(b + off[kSecCell] + size_t(c) * kCellStride + 0x10); }
uint16_t VitaMbs::cell_count(uint32_t c) const { return rd<uint16_t>(b + off[kSecCell] + size_t(c) * kCellStride + 0x16); }
float VitaMbs::vert(uint16_t vs, int v, int k) const {
    return rd<float>(b + off[kSecVset] + size_t(vs) * kVsetStride + size_t(v) * kVertStride + size_t(k) * 4);
}
std::string VitaMbs::stem() const {
    const char* s = reinterpret_cast<const char*>(b + 0xb4);
    return std::string(s, strnlen(s, 0x20));
}

bool vita_mbs_is(const uint8_t* b, size_t size) {
    return size >= VitaMbs::kHeader && std::memcmp(b, "FMBS", 4) == 0 && rd<uint16_t>(b + 0x14) == 0x6e;
}

std::string vita_mbs_open(VitaMbs& m, const uint8_t* b, size_t size) {
    if (!vita_mbs_is(b, size)) return "not an FMBS 0x6e bank";
    m = VitaMbs{};
    m.b = b, m.size = size;
    for (int s = 0; s < 13; ++s) m.off[s] = rd<uint32_t>(b + 0x80 + 4 * s);
    m.parts = rd<uint32_t>(b + 0x50);
    m.cells = rd<uint16_t>(b + 0x64);
    m.vsets = rd<uint16_t>(b + 0x6e);
    auto fits = [&](int s, size_t n, size_t stride) { return m.off[s] >= VitaMbs::kHeader && m.off[s] + n * stride <= size; };
    if (!fits(VitaMbs::kSecPart, m.parts, VitaMbs::kPartStride)) return "part table out of bounds";
    if (!fits(VitaMbs::kSecCell, m.cells, VitaMbs::kCellStride)) return "cell table out of bounds";
    if (!fits(VitaMbs::kSecVset, m.vsets, VitaMbs::kVsetStride)) return "vertex table out of bounds";
    for (uint32_t c = 0; c < m.cells; ++c)
        if (uint64_t(m.cell_first(c)) + m.cell_count(c) > m.parts) return "cell beyond the part table";
    for (uint32_t i = 0; i < m.parts; ++i)
        if (m.part_vset(i) >= m.vsets && !(m.part_flags(i) & 4)) return "part beyond the vertex table";
    return "";
}

bool Rect::operator<(const Rect& o) const { return std::tie(child, x0, y0, x1, y1) < std::tie(o.child, o.x0, o.y0, o.x1, o.y1); }
bool Rect::operator==(const Rect& o) const { return std::tie(child, x0, y0, x1, y1) == std::tie(o.child, o.x0, o.y0, o.x1, o.y1); }

Rect part_rect(const VitaMbs& m, uint32_t i) {
    if (m.part_flags(i) & 4) return {-1, 0, 0, 0, 0};
    const uint16_t vs = m.part_vset(i);
    float u0 = 1e9f, v0 = 1e9f, u1 = -1e9f, v1 = -1e9f;
    for (int v = 1; v <= 4; ++v) {
        const float u = m.vert(vs, v, 3), w = m.vert(vs, v, 4);
        u0 = std::fmin(u0, u), v0 = std::fmin(v0, w), u1 = std::fmax(u1, u), v1 = std::fmax(v1, w);
    }
    return {m.part_child(i), int(std::lround(u0)), int(std::lround(v0)), int(std::lround(u1)), int(std::lround(v1))};
}

std::string vita_mbs_piece_ids(const VitaMbs& m, std::vector<uint16_t>& ids) {
    const std::string stem = m.stem();
    const hle::customize::PieceTable* t = nullptr;
    auto same = [](const char* a, const std::string& b) {
        size_t i = 0;
        for (; a[i] && i < b.size(); ++i)
            if (std::tolower(static_cast<unsigned char>(a[i])) != std::tolower(static_cast<unsigned char>(b[i]))) return false;
        return !a[i] && i == b.size();
    };
    for (const auto& x : hle::customize::kPieceTables)
        if (same(x.bank, stem)) t = &x;
    if (!t) return "no piece table for " + stem;
    std::map<Rect, uint32_t> index;
    std::vector<Rect> order;
    std::vector<uint32_t> piece_of(m.parts, UINT32_MAX);
    for (uint32_t i = 0; i < m.parts; ++i) {
        const Rect r = part_rect(m, i);
        if (r.child < 0) continue;
        auto [it, fresh] = index.emplace(r, uint32_t(order.size()));
        if (fresh) order.push_back(r);
        piece_of[i] = it->second;
    }
    uint32_t h = 2166136261u;
    for (const Rect& r : order)
        for (int v : {r.child, r.x0, r.y0, r.x1, r.y1})
            for (int s = 0; s < 16; s += 8) h = (h ^ ((uint32_t(v) >> s) & 0xff)) * 16777619u;
    if (order.size() != t->count || h != t->hash)
        return stem + ": pieces differ from the 1.09 dump this table was made from (" + std::to_string(order.size()) + " pieces)";
    ids.assign(m.parts, kNoPiece);
    for (uint32_t i = 0; i < m.parts; ++i)
        if (piece_of[i] != UINT32_MAX) ids[i] = t->ids[piece_of[i]];
    return "";
}

}  // namespace customize
