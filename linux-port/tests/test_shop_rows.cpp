// 6-row shop frame (formats/mbs_shop_rows.h) on a small synthetic Menu bank; DCP_TEST_MENU_MBS=<path> also runs it on a
// real stage/Menu_US.mbs (not shipped).
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include "formats/mbs.h"
#include "formats/mbs_shop_rows.h"

using namespace dcp::formats;

static int g_fail = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); ++g_fail; } } while (0)

template <class T> static void put(std::vector<uint8_t>& v, size_t at, T x) { std::memcpy(&v[at], &x, sizeof x); }
template <class T> static T get(const std::vector<uint8_t>& v, size_t at) { T x; std::memcpy(&x, &v[at], sizeof x); return x; }

struct Bank {
    std::vector<uint8_t> color, uv, pos, part, cell, transform, frame, motion, track;
    uint16_t add_transform(float y) {
        size_t o = transform.size();
        transform.resize(o + 36);
        put<float>(transform, o + 4, y), put<float>(transform, o + 24, 1.f), put<float>(transform, o + 28, 1.f);
        put<uint32_t>(transform, o + 32, 0xffffffffu);
        return uint16_t(o / 36);
    }
    uint16_t add_cell(std::vector<std::pair<uint16_t, uint16_t>> id_col) {  // parts {id, colour set}
        size_t o = cell.size();
        cell.resize(o + 28);
        put<uint32_t>(cell, o + 0x10, uint32_t(part.size() / 16));
        put<uint16_t>(cell, o + 0x16, uint16_t(id_col.size()));
        for (auto [id, col] : id_col) {
            size_t p = part.size();
            part.resize(p + 16);
            put<uint16_t>(part, p, id), part[p + 5] = 1, put<uint16_t>(part, p + 0xc, col);
        }
        return uint16_t(o / 28);
    }
    uint16_t add_frame(uint16_t c, uint16_t t) {
        size_t o = frame.size();
        frame.resize(o + 32);
        put<uint16_t>(frame, o, c), put<uint16_t>(frame, o + 4, t), put<uint16_t>(frame, o + 6, 1);
        return uint16_t(o / 32);
    }
    void add_track(std::vector<std::pair<uint16_t, uint16_t>> cell_tr, uint8_t channel) {
        size_t o = track.size();
        track.resize(o + 24);
        put<uint16_t>(track, o, uint16_t(frame.size() / 32)), put<uint16_t>(track, o + 2, uint16_t(cell_tr.size()));
        put<uint32_t>(track, o + 4, uint32_t(cell_tr.size())), track[o + 0x14] = channel;
        for (auto [c, t] : cell_tr) add_frame(c, t);
    }
    void add_motion(const char* name, uint16_t first_track, uint8_t n) {
        size_t o = motion.size();
        motion.resize(o + 48);
        std::strncpy(reinterpret_cast<char*>(&motion[o + 0x10]), name, 23);
        put<uint16_t>(motion, o + 0x28, first_track), motion[o + 0x2a] = n;
    }
    std::vector<uint8_t> file() const {
        // file order: color, uv, pos, cell, transform, frame, part, motion, track (slots b0, b8, c0, e0, e8, f0, d0, f8, 100)
        std::vector<uint8_t> f(0x120, 0);
        std::memcpy(&f[0], "FMBS", 4), put<uint32_t>(f, 8, 0x120), put<uint16_t>(f, 0x14, 0x72), f[0x17] = 2;
        std::strcpy(reinterpret_cast<char*>(&f[0x80]), "Menu_US.mbs");
        auto sec = [&](int slot, const std::vector<uint8_t>& d) {
            while (f.size() % 16) f.push_back(0);
            put<uint64_t>(f, 0xb0 + 8 * slot, f.size());
            f.insert(f.end(), d.begin(), d.end());
        };
        sec(0, color), sec(1, uv), sec(2, pos), sec(6, cell), sec(7, transform), sec(8, frame), sec(4, part), sec(9, motion), sec(10, track);
        while (f.size() % 16) f.push_back(0);
        put<uint32_t>(f, 0x50, uint32_t(part.size() / 16));
        put<uint16_t>(f, 0x54, uint16_t(color.size() / 24)), put<uint16_t>(f, 0x56, uint16_t(uv.size() / 48));
        put<uint16_t>(f, 0x58, uint16_t(pos.size() / 48)), put<uint16_t>(f, 0x5e, uint16_t(transform.size() / 36));
        put<uint16_t>(f, 0x60, uint16_t(frame.size() / 32)), put<uint16_t>(f, 0x62, uint16_t(cell.size() / 28));
        put<uint16_t>(f, 0x64, uint16_t(motion.size() / 48)), put<uint16_t>(f, 0x66, uint16_t(track.size() / 24));
        f.insert(f.end(), {'F', 'E', 'O', 'C', 0, 0, 0, 0, 0x10, 0, 0, 0, 0, 0, 0, 0});
        put<uint32_t>(f, 4, uint32_t(f.size() - 0x130));
        return f;
    }
};

static void check_result(const std::vector<uint8_t>& out, const ShopRows& r, const char* what) {
    Mbs m;
    try {
        m = parse_mbs(out);
    } catch (const std::exception& e) {
        std::printf("FAIL %s: rebuilt bank does not parse: %s\n", what, e.what());
        ++g_fail;
        return;
    }
    CHECK(r.open >= 0 && r.idle == r.open + 1 && r.close == r.open + 2 && size_t(r.close) < m.motions.size());
    if (g_fail) return;
    const char* names[3] = {"SHOP6_0", "SHOP6_1", "SHOP6_2"};
    for (int i = 0; i < 3; ++i) {
        const MbsMotion& mo = m.motions[size_t(r.open + i)];
        CHECK(mo.name == names[i] && mo.track_count == 7);
    }
    // the idle banner: one part more than the shop's, the 7th track one plate step below the 6th
    const MbsMotion& idle = m.motions[size_t(r.idle)];
    const MbsCell& banner = m.cells[m.frames[m.tracks[idle.first_track].first_frame].cell];
    const MbsTrack& t6 = m.tracks[idle.first_track + 5], t7 = m.tracks[idle.first_track + 6];
    const float y6 = m.transforms[m.frames[t6.first_frame + t6.frame_count - 1].transform].pos[1];
    const float y7 = m.transforms[m.frames[t7.first_frame + t7.frame_count - 1].transform].pos[1];
    const float y5 = m.transforms[m.frames[m.tracks[idle.first_track + 4].first_frame].transform].pos[1];
    CHECK(y7 - y6 == y6 - y5);
    CHECK(t7.channel == t6.channel + 1);
    std::printf("%s: banner %u parts, plates ... %.0f %.0f, motions %d..%d, %zu bytes\n", what, banner.part_count, y6, y7,
                r.open, r.close, out.size());
}

int main() {
    Bank b;
    b.color.resize(24 * 4), b.uv.resize(48), b.pos.resize(48);
    const uint16_t t0 = b.add_transform(0);
    uint16_t tp[6];
    for (int i = 0; i < 6; ++i) tp[i] = b.add_transform(-130.f + 50.f * float(i));
    // shop: base 10, emblem pair 214, two bullets 30; open cell same ids; close = faded colours (0 -> 2, 1 -> 3). The
    // Inn's emblem pair (210, 210) is a repeat too: the extra part must be a bullet, not the emblem's second part.
    const uint16_t shopA = b.add_cell({{10, 0}, {214, 1}, {214, 1}, {30, 1}, {30, 1}});
    const uint16_t shopB = b.add_cell({{10, 0}, {214, 1}, {214, 1}, {30, 0}, {30, 0}});
    const uint16_t shopC = b.add_cell({{10, 2}, {214, 3}, {214, 3}, {30, 3}, {30, 3}});
    const uint16_t innA = b.add_cell({{10, 0}, {210, 1}, {210, 1}, {30, 1}, {30, 1}, {30, 1}});
    const uint16_t innB = b.add_cell({{10, 0}, {210, 1}, {210, 1}, {30, 0}, {30, 0}, {30, 0}});
    const uint16_t plate = b.add_cell({{99, 1}});
    const uint16_t blank = b.add_cell({{0, 0}});
    auto plates = [&](int n, uint8_t ch) {
        for (int i = 0; i < n; ++i) b.add_track({{plate, tp[i]}}, uint8_t(ch + i));
    };
    uint16_t nt = 0;
    auto motion = [&](const char* name, std::vector<std::pair<uint16_t, uint16_t>> banner, int rows, uint8_t ch) {
        const uint16_t first = uint16_t(b.track.size() / 24);
        b.add_track(banner, ch);
        plates(rows, uint8_t(ch + 1));
        b.add_motion(name, first, uint8_t(rows + 1));
        ++nt;
    };
    motion("INN_0", {{blank, t0}, {innB, t0}, {innA, t0}}, 6, 0);
    motion("INN_1", {{innA, t0}}, 6, 0);
    motion("INN_2", {{innA, t0}, {innA, t0}, {innB, t0}}, 6, 0);
    motion("SHOP_0", {{blank, t0}, {shopB, t0}, {shopA, t0}}, 5, 5);
    motion("SHOP_1", {{shopA, t0}}, 5, 5);
    motion("SHOP_2", {{shopA, t0}, {shopA, t0}, {shopC, t0}}, 5, 5);
    const std::vector<uint8_t> in = b.file();
    try {
        parse_mbs(in);
    } catch (const std::exception& e) {
        std::printf("FAIL synthetic bank does not parse: %s\n", e.what());
        return 1;
    }
    CHECK(mbs_is_menu(in.data(), in.size()));
    ShopRows r;
    std::string why;
    std::vector<uint8_t> out = mbs_shop_six_rows(in.data(), in.size(), &r, &why);
    CHECK(!out.empty());
    if (out.empty()) std::printf("  why: %s\n", why.c_str());
    else {
        check_result(out, r, "synthetic");
        Mbs m = parse_mbs(out);
        // open cell = the Inn's open banner with the shop emblem; close cell = the Inn banner, colours faded, shop's emblem
        const MbsCell& a = m.cells[m.frames[m.tracks[m.motions[size_t(r.idle)].first_track].first_frame].cell];
        CHECK(a.part_count == 6 && m.parts[a.first_part + 1].id == 214 && m.parts[a.first_part + 2].id == 214 &&
              m.parts[a.first_part + 3].id == 30 && m.parts[a.first_part + 5].id == 30);
        const MbsTrack& close0 = m.tracks[m.motions[size_t(r.close)].first_track];
        const MbsCell& c = m.cells[m.frames[close0.first_frame + 2].cell];
        CHECK(c.part_count == 6 && m.parts[c.first_part].color == 2 && m.parts[c.first_part + 5].color == 3 &&
              m.parts[c.first_part + 1].id == 214 && m.parts[c.first_part + 2].id == 214);
        const MbsTrack& open0 = m.tracks[m.motions[size_t(r.open)].first_track];
        CHECK(m.frames[open0.first_frame].cell == blank && m.cells[m.frames[open0.first_frame + 1].cell].part_count == 6);
        // the original motions are untouched
        CHECK(m.motions[3].name == "SHOP_0" && m.motions[3].track_count == 6 &&
              m.frames[m.tracks[m.motions[4].first_track].first_frame].cell == shopA);
        // a second pass refuses
        ShopRows r2;
        CHECK(mbs_shop_six_rows(out.data(), out.size(), &r2, &why).empty());
    }
    // relocated input (section offsets as pointers) gives the same result
    std::vector<uint8_t> rel = in;
    for (int s = 0; s < 14; ++s) {
        uint64_t v;
        std::memcpy(&v, &rel[0xb0 + 8 * s], 8);
        if (v) v += reinterpret_cast<uint64_t>(rel.data()), std::memcpy(&rel[0xb0 + 8 * s], &v, 8);
    }
    rel[0x17] |= 4;
    CHECK(mbs_shop_six_rows(rel.data(), rel.size(), &r, &why) == out);
    // a bank without the shop motions is left alone
    Bank e = b;
    e.motion.resize(48 * 3);
    std::vector<uint8_t> none = e.file();
    CHECK(mbs_shop_six_rows(none.data(), none.size(), &r, &why).empty());

    if (const char* p = std::getenv("DCP_TEST_MENU_MBS"); p && *p) {
        std::ifstream f(p, std::ios::binary);
        std::vector<uint8_t> real((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
        ShopRows rr;
        std::vector<uint8_t> o = mbs_shop_six_rows(real.data(), real.size(), &rr, &why);
        CHECK(!o.empty());
        if (o.empty()) std::printf("  real: %s\n", why.c_str());
        else check_result(o, rr, p);
    }
    std::printf(g_fail ? "%d failure(s)\n" : "shop rows: all passed\n", g_fail);
    return g_fail ? 1 : 0;
}
