// Customize dev check over the user's own Vita dump: every player sprite bank resolves to our piece ids.
// usage: customize_check <cpk> [<cpk> ...]   (first archive that has a file wins, like the app0 stack)
//
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include "customize/cpk.h"
#include "customize/look.h"
#include "customize/vita_atlas.h"
#include "customize/vita_helmet_off.h"
#include "customize/vita_mbs.h"

int main(int argc, char** argv) {
    if (argc < 2) { std::fprintf(stderr, "usage: customize_check <cpk> [<cpk> ...]\n"); return 2; }
    std::vector<std::unique_ptr<customize::CpkArchive>> cpks;
    for (int i = 1; i < argc; ++i) cpks.push_back(std::make_unique<customize::CpkArchive>(argv[i]));
    // CUSTOMIZE_EXTRACT="<path in archive>=<out file>": write one file and stop (offline renders).
    if (const char* ex = std::getenv("CUSTOMIZE_EXTRACT")) {
        const std::string s = ex;
        const size_t eq = s.find('=');
        for (auto& c : cpks)
            if (const auto* e = c->find(s.substr(0, eq))) {
                const auto d = c->read(*e);
                customize::VitaMbs m;
                std::vector<uint16_t> ids;
                if (customize::vita_mbs_open(m, d.data(), d.size()).empty() && customize::vita_mbs_piece_ids(m, ids).empty())
                    if (FILE* f = std::fopen((s.substr(eq + 1) + ".ids").c_str(), "w")) {
                        for (uint16_t id : ids) std::fprintf(f, "%d\n", id == customize::kNoPiece ? -1 : int(id));
                        std::fclose(f);
                    }
                if (FILE* f = std::fopen(s.substr(eq + 1).c_str(), "wb")) std::fwrite(d.data(), 1, d.size(), f), std::fclose(f);
                std::printf("extracted %zu bytes\n", d.size());
                return 0;
            }
        std::printf("not found\n");
        return 1;
    }
    int bad = 0;
    for (const char* cls : {"Fighter", "Elf", "Sorceress", "Dwarf", "Amazon", "Wizard"})
        for (const char* suf : {"00", "00_select"}) {
            const std::string path = std::string("player/") + cls + suf + ".mbs";
            std::vector<uint8_t> data;
            size_t from = 0;
            for (size_t k = 0; k < cpks.size() && data.empty(); ++k)
                if (const auto* e = cpks[k]->find(path)) data = cpks[k]->read(*e), from = k + 1;
            if (data.empty()) { std::printf("%-26s missing\n", path.c_str()); ++bad; continue; }
            customize::VitaMbs m;
            std::string why = customize::vita_mbs_open(m, data.data(), data.size());
            std::vector<uint16_t> ids;
            if (why.empty()) why = customize::vita_mbs_piece_ids(m, ids);
            if (!why.empty()) { std::printf("%-26s FAIL %s\n", path.c_str(), why.c_str()); ++bad; continue; }
            std::set<uint16_t> distinct(ids.begin(), ids.end());
            distinct.erase(customize::kNoPiece);
            std::printf("%-26s ok (archive %zu): %u parts, %u cells, %u vertex sets, %zu piece ids\n", path.c_str(), from, m.parts,
                        m.cells, m.vsets, distinct.size());
        }
    std::printf(bad ? "%d bank(s) failed\n" : "all banks resolved\n", bad);

    // Headgear: CUSTOMIZE_HEADGEAR="<dir>" rebuilds Fighter00 / Wizard00 (+ _select, main bank as ref) and writes
    // <dir>/<name>.mbs (original) and <dir>/<name>_hg.mbs (rebuilt) for offline renders.
    if (const char* hg = std::getenv("CUSTOMIZE_HEADGEAR")) {
        auto read = [&](const std::string& name) {
            for (auto& c : cpks)
                if (const auto* e = c->find(name)) return c->read(*e);
            return std::vector<uint8_t>{};
        };
        auto put = [&](const std::string& name, const std::vector<uint8_t>& d) {
            if (FILE* f = std::fopen((std::string(hg) + "/" + name).c_str(), "wb")) std::fwrite(d.data(), 1, d.size(), f), std::fclose(f);
        };
        for (const char* cls : {"Fighter", "Wizard"}) {
            const std::vector<uint8_t> main_bank = read(std::string("player/") + cls + "00.mbs");
            for (const char* suf : {"00", "00_select"}) {
                const std::string name = std::string(cls) + suf;
                const std::vector<uint8_t> d = suf[2] ? read("player/" + name + ".mbs") : main_bank;
                const uint8_t* ref = suf[2] ? main_bank.data() : nullptr;
                const size_t ref_size = suf[2] ? main_bank.size() : 0;
                std::string why;
                customize::HeadgearStats st;
                auto t0 = std::chrono::steady_clock::now();
                const std::vector<uint8_t> out = cls[0] == 'F'
                    ? customize::vita_helmet_off(d.data(), d.size(), &why, ref, ref_size, 0, 0, &st)
                    : customize::vita_wizard_hood(d.data(), d.size(), &why, ref, ref_size, 0, 0, &st);
                const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
                if (out.empty()) { std::printf("headgear %-18s FAIL %s\n", name.c_str(), why.c_str()); ++bad; continue; }
                // Same bank as the game leaves it after relocation (section offsets + guest address, byte 0x17 bit 0x04).
                auto relocate = [](std::vector<uint8_t> b, uint32_t base) {
                    for (int s = 0; s < 13; ++s) {
                        uint32_t v;
                        std::memcpy(&v, &b[0x80 + 4 * s], 4);
                        if (v) v += base, std::memcpy(&b[0x80 + 4 * s], &v, 4);
                    }
                    b[0x17] |= 4;
                    return b;
                };
                const std::vector<uint8_t> rd = relocate(d, 0x81000000u), rref = ref ? relocate(main_bank, 0x82000000u) : std::vector<uint8_t>{};
                std::string why2;
                const std::vector<uint8_t> out2 = cls[0] == 'F'
                    ? customize::vita_helmet_off(rd.data(), rd.size(), &why2, ref ? rref.data() : nullptr, ref_size, 0x81000000u, 0x82000000u)
                    : customize::vita_wizard_hood(rd.data(), rd.size(), &why2, ref ? rref.data() : nullptr, ref_size, 0x81000000u, 0x82000000u);
                if (out2 != out) { std::printf("headgear %-18s relocated input gives another result (%s)\n", name.c_str(), why2.c_str()); ++bad; }
                customize::VitaMbs m;
                const std::string check = customize::vita_mbs_open(m, out.data(), out.size());
                std::printf("headgear %-18s %.0f ms, %zu -> %zu bytes, parts %u -> %u, vertex sets %u -> %u, cells %u, worn %u, "
                            "replaced %u, hidden %u, reopen %s\n",
                            name.c_str(), ms, d.size(), out.size(), st.parts_in, st.parts_out, st.vsets_in, st.vsets_out, st.cells,
                            st.worn_cells, st.replaced, st.hidden, check.empty() ? "ok" : check.c_str());
                if (!check.empty()) ++bad;
                put(name + ".mbs", d);
                put(name + "_hg.mbs", out);
            }
        }
    }

    // Colour atlases: parse, swizzle round trip, colour 01..04 alpha agrees with 00 (same layout), BC round trip.
    const char* dump = std::getenv("CUSTOMIZE_PPM");  // optional: write <dir>/<Class>01.ppm (linear decode) to look at
    int bad_ftx = 0;
    for (const char* cls : {"Fighter", "Elf", "Sorceress", "Dwarf", "Amazon", "Wizard"}) {
        std::vector<uint8_t> base_rgba;
        for (int c = 0; c <= 4; ++c) {
            char path[64];
            std::snprintf(path, sizeof path, "player/%s%02d.ftx", cls, c);
            std::vector<uint8_t> data;
            for (size_t k = 0; k < cpks.size() && data.empty(); ++k)
                if (const auto* e = cpks[k]->find(path)) data = cpks[k]->read(*e);
            std::vector<customize::GxtTexture> tex;
            std::string why = data.empty() ? "missing" : customize::gxt_textures(data.data(), data.size(), tex);
            if (!why.empty()) { std::printf("%-22s FAIL %s\n", path, why.c_str()); ++bad_ftx; continue; }
            const auto& t = tex[0];
            std::vector<uint8_t> lin(t.data_size), back(t.data_size);
            customize::unswizzle_blocks(data.data() + t.data_off, lin.data(), t.width, t.height);
            customize::swizzle_blocks(lin.data(), back.data(), t.width, t.height);
            const bool round = std::memcmp(back.data(), data.data() + t.data_off, t.data_size) == 0;
            std::vector<uint8_t> rgba(size_t(t.width) * t.height * 4);
            const uint32_t gw = t.width / 4;
            double err = 0;
            size_t agree = 0, px = 0;
            for (size_t b = 0; b < lin.size() / 16; ++b) {
                uint8_t p16[64], enc[16], dec[64];
                customize::bc_decode(&lin[b * 16], t.format, p16);
                customize::bc_encode(p16, customize::Bc::Dxt5, enc);
                customize::bc_decode(enc, customize::Bc::Dxt5, dec);
                for (int i = 0; i < 64; ++i) err += std::abs(int(dec[i]) - int(p16[i]));
                const size_t bx = b % gw, by = b / gw;
                for (int i = 0; i < 16; ++i) std::memcpy(&rgba[((by * 4 + i / 4) * t.width + bx * 4 + i % 4) * 4], p16 + i * 4, 4);
            }
            if (c == 0) base_rgba = rgba;
            else if (base_rgba.size() == rgba.size())
                for (size_t i = 3; i < rgba.size(); i += 4, ++px) agree += (rgba[i] > 127) == (base_rgba[i] > 127);
            std::printf("%-22s %u tex, %ux%u %s, swizzle round trip %s, DXT5 re-encode mean err %.2f", path, unsigned(tex.size()),
                        t.width, t.height, t.format == customize::Bc::Dxt3 ? "DXT3" : "DXT5", round ? "ok" : "BAD",
                        err / double(rgba.size()));
            if (px) std::printf(", alpha vs 00 %.2f %%", 100.0 * double(agree) / double(px));
            std::printf("\n");
            if (!round) ++bad_ftx;
            if (dump && c == 1) {
                const std::string out = std::string(dump) + "/" + cls + "01.ppm";
                if (FILE* f = std::fopen(out.c_str(), "wb")) {
                    std::fprintf(f, "P6 %u %u 255\n", t.width, t.height);
                    for (size_t i = 0; i < rgba.size(); i += 4) {
                        const unsigned a = rgba[i + 3];
                        const uint8_t p3[3] = {uint8_t(rgba[i] * a / 255), uint8_t(rgba[i + 1] * a / 255), uint8_t(rgba[i + 2] * a / 255)};
                        std::fwrite(p3, 1, 3, f);
                    }
                    std::fclose(f);
                }
            }
        }
    }
    std::printf(bad_ftx ? "%d atlas(es) failed\n" : "all atlases ok\n", bad_ftx);

    // Looks: CUSTOMIZE_LOOK="<class 0..5>:<p0>,<p1>,...,<p5>" (+ CUSTOMIZE_PPM dir) builds one and writes look.ppm.
    if (const char* spec = std::getenv("CUSTOMIZE_LOOK")) {
        auto reader = [&](const std::string& name) {
            for (auto& c : cpks)
                if (const auto* e = c->find(name)) return c->read(*e);
            return std::vector<uint8_t>{};
        };
        customize::LookBuilder lb(reader);
        int cls = spec[0] - '0';
        int8_t plan[customize::kCustomElements] = {};
        for (int e = 0; e < customize::kCustomElements && std::strlen(spec) > size_t(2 + 2 * e); ++e) plan[e] = int8_t(spec[2 + 2 * e] - '0');
        auto t0 = std::chrono::steady_clock::now();
        std::string why = lb.load_class(cls);
        auto t1 = std::chrono::steady_clock::now();
        customize::BuiltLook look;
        if (why.empty()) why = lb.build(cls, plan, look);
        auto t2 = std::chrono::steady_clock::now();
        auto ms = [](auto a, auto b) { return std::chrono::duration<double, std::milli>(b - a).count(); };
        if (!why.empty()) { std::printf("look FAIL %s\n", why.c_str()); return 1; }
        customize::BuiltLook again;
        auto t3 = std::chrono::steady_clock::now();
        lb.build(cls, plan, again);
        auto t4 = std::chrono::steady_clock::now();
        std::printf("look %s key %05x: load %.0f ms, first build %.0f ms, second build %.0f ms, %zu pieces, %zu bytes\n",
                    customize::class_name(cls), customize::plan_key(plan), ms(t0, t1), ms(t1, t2), ms(t3, t4), look.pieces, look.swizzled.size());
        if (dump) {
            uint32_t off = 0, size = 0;
            lb.base_texture(cls, off, size);
            const bool dxt5 = cls != 0 && cls != 3;
            std::vector<uint8_t> lin(look.swizzled.size());
            customize::unswizzle_blocks(look.swizzled.data(), lin.data(), 1024, 1024);
            const std::string out = std::string(dump) + "/look.rgba";
            if (FILE* f = std::fopen(out.c_str(), "wb")) {
                std::vector<uint8_t> rgb(1024 * 1024 * 4);
                for (size_t b = 0; b < lin.size() / 16; ++b) {
                    uint8_t p16[64];
                    customize::bc_decode(&lin[b * 16], dxt5 ? customize::Bc::Dxt5 : customize::Bc::Dxt3, p16);
                    const size_t bx = b % 256, by = b / 256;
                    for (int i = 0; i < 16; ++i)
                        std::memcpy(&rgb[((by * 4 + i / 4) * 1024 + bx * 4 + i % 4) * 4], p16 + i * 4, 4);
                }
                std::fwrite(rgb.data(), 1, rgb.size(), f);
                std::fclose(f);
            }
        }
    }
    return bad || bad_ftx ? 1 : 0;
}
