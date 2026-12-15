// Transmogrify (Mobile): pure logic, a copy of PC port/src/hle/weapon_transmog_logic.h (keep the two in step: the online
// bits and the side file are shared with PC). Map: notes/map/vita_transmog_109.md.
#pragma once
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <string>
#include <vector>

namespace hle::transmog_logic {

// Item record (save 0x54 B / runtime 0x7c B, same first 0x54).
constexpr uint32_t kRecId = 0x40, kRecTail = 0x4c;
constexpr uint32_t kIdMask = 0x1ffffff, kKeyIdMask = 0x1fffffff;  // id; id + variant bits (25..28)
// Master item table entry (0x1c B).
constexpr uint32_t kMasterStride = 0x1c, kMasterKind = 0x04, kMasterLook = 0x10, kMasterIcon = 0x14;
constexpr int kMasterCount = 0x294;
constexpr int kShieldKind = 11;

// Record identity = the fields the online serializer sends and play never changes: 8 enchant slots {s16, u32}
// (not the 2-byte paddings), +0x40 bits 0..28 (not the equipped bit), +0x4c..+0x53. Durability +0x44/+0x48 left out.
struct Key {
    uint8_t b[60] = {};
    bool operator<(const Key& o) const { return std::memcmp(b, o.b, sizeof b) < 0; }
    bool operator==(const Key& o) const { return std::memcmp(b, o.b, sizeof b) == 0; }
};

inline uint32_t rd32(const uint8_t* p) { uint32_t v; std::memcpy(&v, p, 4); return v; }

inline Key make_key(const uint8_t* rec) {
    Key k;
    uint8_t* o = k.b;
    for (int s = 0; s < 8; ++s) {
        std::memcpy(o, rec + 8 * s, 2), o += 2;
        std::memcpy(o, rec + 8 * s + 4, 4), o += 4;
    }
    const uint32_t id = rd32(rec + kRecId) & kKeyIdMask;
    std::memcpy(o, &id, 4), o += 4;
    std::memcpy(o, rec + kRecTail, 8);
    return k;
}

inline uint32_t fnv(const uint8_t* p, size_t n, uint32_t h = 2166136261u) {
    for (size_t i = 0; i < n; ++i) h = (h ^ p[i]) * 16777619u;
    return h;
}
inline uint16_t key_hash16(const Key& k) {
    const uint32_t h = fnv(k.b, sizeof k.b);
    return uint16_t(h ^ (h >> 16));
}

inline std::string key_hex(const Key& k) {
    static const char d[] = "0123456789abcdef";
    std::string s;
    for (uint8_t v : k.b) s += d[v >> 4], s += d[v & 15];
    return s;
}
inline bool parse_key(const char* s, Key* k) {
    auto nib = [](char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1; };
    for (size_t i = 0; i < sizeof k->b; ++i) {
        const int hi = nib(s[2 * i]), lo = hi < 0 ? -1 : nib(s[2 * i + 1]);
        if (lo < 0) return false;
        k->b[i] = uint8_t(hi << 4 | lo);
    }
    return true;
}

// Side file line: "uid <hero uid> <key hex> <look>".
inline std::string format_line(int32_t uid, const Key& k, int look) {
    char buf[32];
    std::snprintf(buf, sizeof buf, " %d\n", look);
    return "uid " + std::to_string(uid) + " " + key_hex(k) + buf;
}
inline bool parse_line(const char* line, int32_t* uid, Key* k, int* look) {
    long u;
    char hex[128];
    int l;
    if (line[0] == '#' || std::sscanf(line, "uid %ld %127s %d", &u, hex, &l) != 3) return false;
    if (std::strlen(hex) != 2 * sizeof k->b || !parse_key(hex, k) || l < 0 || l > 255) return false;
    *uid = int32_t(u), *look = l;
    return true;
}

// Weapon kind of a class (info+0xcb / hero+0x27): Fighter 6, Amazon 5, Elf 8, Dwarf 7, Sorceress 9, Wizard 10.
inline int weapon_kind(int game_class) {
    static const int k[6] = {6, 5, 8, 7, 9, 10};
    return game_class >= 0 && game_class < 6 ? k[game_class] : -1;
}
inline int class_kind(int game_class, bool shield) { return shield ? (game_class == 0 ? kShieldKind : -1) : weapon_kind(game_class); }

// View over the master item table (Vita 1.09 0x817d8bac, same layout as PC).
struct Master {
    const uint8_t* base = nullptr;
    int count = 0;
    const uint8_t* at(int id) const { return base && id >= 0 && id < count ? base + size_t(id) * kMasterStride : nullptr; }
    int kind(int id) const { const uint8_t* e = at(id); return e ? int(rd32(e + kMasterKind)) : -1; }
    int look(int id) const { const uint8_t* e = at(id); return e ? int(e[kMasterLook]) : -1; }
    int icon(int id) const { const uint8_t* e = at(id); return e ? int(int32_t(rd32(e + kMasterIcon))) : -1; }
};
inline bool transmog_kind(int kind) { return kind >= 5 && kind <= kShieldKind; }

// An item id of `kind` whose look index is `look` and whose icon is that look's icon, or -1. Looks without an icon
// (the unused ARMS00 files are not in the table at all) are never offered.
inline int representative(const Master& m, int kind, int look) {
    if (!transmog_kind(kind)) return -1;
    for (int id = 0; id < m.count; ++id)
        if (m.kind(id) == kind && m.look(id) == look && m.icon(id) >= 0) return id;
    return -1;
}

struct LookOption {
    int look;     // master +0x10
    int item_id;  // representative id (sprite + icon)
    int icon;     // master +0x14 (UseItem00 motion 0x1b9 + icon)
};
inline std::vector<LookOption> looks_for_kind(const Master& m, int kind) {
    std::vector<LookOption> r;
    if (!transmog_kind(kind)) return r;
    for (int id = 0; id < m.count; ++id) {
        if (m.kind(id) != kind || m.icon(id) < 0) continue;
        const int l = m.look(id);
        bool seen = false;
        for (auto& o : r) seen = seen || o.look == l;
        if (!seen) r.push_back({l, id, m.icon(id)});
    }
    for (size_t i = 1; i < r.size(); ++i)  // by look index
        for (size_t j = i; j > 0 && r[j - 1].look > r[j].look; --j) std::swap(r[j - 1], r[j]);
    return r;
}

// Substitute item id for a record whose target look is `look`: same kind only, -1 when the look is the item's own.
inline int substitute(const Master& m, const uint8_t* rec, int look) {
    const int id = int(rd32(rec + kRecId) & kIdMask), kind = m.kind(id);
    if (!transmog_kind(kind) || look < 0 || m.look(id) == look) return -1;
    return representative(m, kind, look);
}
inline void set_id(uint8_t* rec, int id) {
    const uint32_t v = (rd32(rec + kRecId) & ~kIdMask) | (uint32_t(id) & kIdMask);
    std::memcpy(rec + kRecId, &v, 4);
}

// Online: the hero record padding +0x116..+0x125 is the only free part (+0x126.. holds a 16-byte name by the time the
// slot record is built). It carries Customize's block (custom_colours.cpp): "OCC1" | u32 choice | u32 machine nonce |
// u32 check. Customize uses choice bits 0..18; bits 19..31 carry the target looks of the equipped weapon / shield:
// bits 19..25 weapon look + 1, bits 26..29 shield look - 11 (Fighter 12..19), 0 = none. Builds without transmog
// ignore those bits (custom_colours::unpack); Customize itself only reads the block for colour-5 heroes.
constexpr uint32_t kOccMagic = 0x3143434f;  // "OCC1"
constexpr uint32_t kOccOurBits = 0xfff80000u;
inline uint32_t occ_check(int cls, int32_t uid, uint32_t choice, uint32_t nonce) {  // = custom_colours check_of()
    uint32_t h = 2166136261u;
    for (uint32_t v : {kOccMagic, uint32_t(cls & 0xff), uint32_t(uid), choice, nonce})
        for (int i = 0; i < 4; ++i) h = (h ^ (v >> (8 * i) & 0xff)) * 16777619u;
    return h;
}
struct Occ {
    uint32_t choice = 0, nonce = 0;
};
inline void pack_occ(uint8_t out[16], int cls, int32_t uid, const Occ& o) {
    const uint32_t w[4] = {kOccMagic, o.choice, o.nonce, occ_check(cls, uid, o.choice, o.nonce)};
    std::memcpy(out, w, 16);
}
inline bool unpack_occ(const uint8_t in[16], int cls, int32_t uid, Occ* o) {
    uint32_t w[4];
    std::memcpy(w, in, 16);
    if (w[0] != kOccMagic || w[3] != occ_check(cls, uid, w[1], w[2])) return false;
    o->choice = w[1], o->nonce = w[2];
    return true;
}
// Our bits of a choice word. Looks out of range are dropped (-1 = none).
inline uint32_t looks_to_bits(int weapon_look, int shield_look) {
    uint32_t v = 0;
    if (weapon_look >= 0 && weapon_look < 127) v |= uint32_t(weapon_look + 1) << 19;
    if (shield_look >= 12 && shield_look <= 19) v |= uint32_t(shield_look - 11) << 26;
    return v;
}
inline void bits_to_looks(uint32_t choice, int* weapon_look, int* shield_look) {
    const int w = int(choice >> 19 & 0x7f), s = int(choice >> 26 & 0xf);
    *weapon_look = w ? w - 1 : -1;
    *shield_look = s >= 1 && s <= 8 ? s + 11 : -1;
}

}  // namespace hle::transmog_logic
