// Weapon transmog logic (hle/weapon_transmog_logic.h): record keys, side file lines, master-table looks, online block.
#include <cstdio>
#include <cstring>
#include <vector>

#include "hle/weapon_transmog_logic.h"

using namespace dcp::weapon_transmog::logic;

static int g_fail = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); ++g_fail; } } while (0)

static void put32(uint8_t* p, uint32_t v) { std::memcpy(p, &v, 4); }

// A save-format record: id, enchant slot 0, tail bytes; paddings / durability filled with `junk`.
static std::vector<uint8_t> record(uint32_t id, uint8_t junk) {
    std::vector<uint8_t> r(0x54, 0);
    for (int s = 0; s < 8; ++s) {
        const uint16_t none = 0xffff;
        std::memcpy(&r[8 * s], &none, 2);
        r[8 * s + 2] = r[8 * s + 3] = junk;
    }
    const uint16_t ench = 0x12;
    std::memcpy(&r[0], &ench, 2);
    put32(&r[4], 7);
    put32(&r[0x40], id | 0x20000000u);
    put32(&r[0x44], 0x186a0u - junk), put32(&r[0x48], 0x186a0u);
    for (int i = 0x4c; i < 0x54; ++i) r[i] = uint8_t(i);
    return r;
}

int main() {
    // keys ignore paddings, durability and the equipped bit; see id, enchants and tail bytes
    auto a = record(100, 0xcc), b = record(100, 0x00);
    CHECK(make_key(a.data()) == make_key(b.data()));
    put32(&b[0x40], 100 | 0x40000000u | 0x20000000u);  // equipped
    CHECK(make_key(a.data()) == make_key(b.data()));
    put32(&b[0x40], 101 | 0x20000000u);
    CHECK(!(make_key(a.data()) == make_key(b.data())));
    b = record(100, 0);
    b[0x4f] ^= 1;
    CHECK(!(make_key(a.data()) == make_key(b.data())));
    b = record(100, 0);
    put32(&b[4], 8);  // enchant value
    CHECK(!(make_key(a.data()) == make_key(b.data())));
    b = record(100, 0);
    put32(&b[0x40], 100 | 0x22000000u);  // variant bits are part of the identity
    CHECK(!(make_key(a.data()) == make_key(b.data())));

    // side file lines round-trip
    const Key k = make_key(a.data());
    const std::string line = format_line(29, k, 7);
    int32_t uid = 0;
    Key k2;
    int look = -1;
    CHECK(parse_line(line.c_str(), &uid, &k2, &look) && uid == 29 && look == 7 && k2 == k);
    CHECK(key_hex(k).size() == 120);
    CHECK(!parse_line("# comment", &uid, &k2, &look));
    CHECK(!parse_line("uid 1 abcd 5", &uid, &k2, &look));
    CHECK(!parse_line(("uid 1 " + key_hex(k) + " 300").c_str(), &uid, &k2, &look));

    // master table: kind 6 (Fighter) looks 4..6 with icons, kind 11 shield, one entry without an icon
    std::vector<uint8_t> t(10 * kMasterStride, 0);
    auto entry = [&](int id, uint32_t kind, uint8_t lk, int32_t icon) {
        uint8_t* e = &t[size_t(id) * kMasterStride];
        put32(e, uint32_t(id)), put32(e + kMasterKind, kind), e[kMasterLook] = lk, put32(e + kMasterIcon, uint32_t(icon));
    };
    entry(0, 1, 0, 200);   // consumable
    entry(1, 6, 5, 1);
    entry(2, 6, 4, 0);
    entry(3, 6, 5, 1);     // second id of look 5
    entry(4, 6, 6, 2);
    entry(5, 11, 12, 8);
    entry(6, 11, 13, 9);
    entry(7, 6, 9, -1);    // no icon: never offered
    entry(8, 5, 20, 16);   // Amazon
    entry(9, 6, 4, 0);
    const Master m{t.data(), 10};
    auto looks = looks_for_kind(m, class_kind(0, false));
    CHECK(looks.size() == 3);
    CHECK(looks.size() == 3 && looks[0].look == 4 && looks[0].item_id == 2 && looks[1].look == 5 && looks[1].item_id == 1 &&
          looks[2].look == 6 && looks[2].icon == 2);
    CHECK(looks_for_kind(m, class_kind(0, true)).size() == 2);
    CHECK(looks_for_kind(m, class_kind(1, true)).empty());  // only the Fighter has a shield
    CHECK(looks_for_kind(m, 1).empty());
    CHECK(representative(m, 6, 9) == -1);
    CHECK(representative(m, 6, 20) == -1);  // another class's look
    CHECK(representative(m, 5, 20) == 8);

    auto w = record(2, 0);  // Fighter weapon, look 4
    CHECK(substitute(m, w.data(), 6) == 4);
    CHECK(substitute(m, w.data(), 4) == -1);  // own look
    CHECK(substitute(m, w.data(), 12) == -1);  // shield look on a weapon
    CHECK(substitute(m, w.data(), 20) == -1);  // Amazon look on a Fighter weapon
    auto c = w;
    set_id(c.data(), 4);
    CHECK((rd32(&c[0x40]) & kIdMask) == 4 && (rd32(&c[0x40]) & ~kIdMask) == (rd32(&w[0x40]) & ~kIdMask));

    // online: our bits in Customize's OCC1 block
    uint32_t bits = looks_to_bits(9, 15);
    CHECK((bits & ~kOccOurBits) == 0);
    int wl = 0, sl = 0;
    bits_to_looks(bits | 0x7ffff, &wl, &sl);  // Customize's own bits do not disturb ours
    CHECK(wl == 9 && sl == 15);
    bits_to_looks(0x0b08c, &wl, &sl);  // a plain Customize choice: no looks
    CHECK(wl == -1 && sl == -1);
    bits_to_looks(looks_to_bits(60, -1), &wl, &sl);
    CHECK(wl == 60 && sl == -1);
    bits_to_looks(looks_to_bits(-1, 11), &wl, &sl);  // not a shield look
    CHECK(wl == -1 && sl == -1);
    bits_to_looks(looks_to_bits(0, 19), &wl, &sl);
    CHECK(wl == 0 && sl == 19);
    // check formula = custom_colours check_of (FNV-1a over magic, class, uid, choice, nonce)
    Occ o;
    o.choice = 0x0b08c | looks_to_bits(9, -1), o.nonce = 0x1234;
    uint8_t pad[16];
    pack_occ(pad, 0, 29, o);
    CHECK(std::memcmp(pad, "OCC1", 4) == 0);
    Occ got;
    CHECK(unpack_occ(pad, 0, 29, &got) && got.choice == o.choice && got.nonce == 0x1234);
    CHECK(!unpack_occ(pad, 1, 29, &got));  // other class
    CHECK(!unpack_occ(pad, 0, 30, &got));  // other hero
    pad[5] ^= 1;
    CHECK(!unpack_occ(pad, 0, 29, &got));
    uint8_t cc[16];
    std::memset(cc, 0xcc, 16);  // save padding
    CHECK(!unpack_occ(cc, 0, 29, &got));
    // Customize's check of a block written by an older build still validates with our bits added and re-checked
    uint32_t h = 2166136261u;
    for (uint32_t v : {0x3143434fu, 0u, 29u, o.choice ^ 0u, 0x1234u})
        for (int i = 0; i < 4; ++i) h = (h ^ (v >> (8 * i) & 0xff)) * 16777619u;
    CHECK(h == occ_check(0, 29, o.choice, 0x1234));

    std::printf(g_fail ? "test_transmog: %d failure(s)\n" : "test_transmog: ok\n", g_fail);
    return g_fail ? 1 : 0;
}
