// dcp_sprite: inspect / verify .mbs sprite banks (paired with .ftx) and .mcb collision files inside a CPK.
#include <algorithm>
#include <cctype>
#include <cstdio>
#include <exception>
#include <filesystem>
#include <set>
#include <string>
#include <vector>

#include "formats/bsb.h"
#include "formats/cpk.h"
#include "formats/ftx.h"
#include "formats/mbs.h"
#include "formats/mbs_helmet_off.h"
#include "formats/mcb.h"

namespace fs = std::filesystem;
using namespace dcp::formats;

namespace {

int usage() {
    std::fprintf(stderr,
                 "usage: dcp_sprite info   <archive.cpk> <mbs-path>\n"
                 "       dcp_sprite verify <archive.cpk>   (every .mbs (+ same-stem .ftx) and .mcb)\n"
                 "       dcp_sprite parts  <archive.cpk> <mbs-path> <out_dir>   (parts/cells/usage csv)\n"
                 "       dcp_sprite bsb-info <archive.cpk> <bsb-path>\n"
                 "       dcp_sprite bsb-verify <archive.cpk>   (every .bsb; art names resolve in the archive)\n"
                 "       dcp_sprite helmet-off <archive.cpk> <out.mbs> [<out_select.mbs>]   (Fighter00 banks without the helmet)\n");
    return 2;
}

std::string lower(std::string s) {
    for (auto& c : s) c = char(std::tolower((unsigned char)c));
    return s;
}
bool has_ext(const std::string& n, const char* e) { return n.size() > 4 && lower(n.substr(n.size() - 4)) == e; }

// FTX0 child count of the same-stem .ftx, or -1 when there is none.
long ftx_children(const CpkArchive& a, const std::string& mbs_path) {
    std::string want = lower(mbs_path.substr(0, mbs_path.size() - 4) + ".ftx");
    for (const auto& e : a.entries())
        if (lower(e.path()) == want) {
            auto tx = parse_ftx(a.read(e));
            uint32_t n = 0;
            for (const auto& t : tx) n = std::max(n, t.chunk + 1);
            return long(n);
        }
    return -1;
}

int info(const fs::path& cpk, const std::string& path) {
    CpkArchive a{cpk};
    const CpkEntry* e = a.find(path);
    if (!e) { std::fprintf(stderr, "not found: %s\n", path.c_str()); return 1; }
    auto bytes = a.read(*e);
    Mbs m = parse_mbs(bytes);
    std::printf("%s: stem \"%s\" version 0x%x child_slots %u\n", path.c_str(), m.stem.c_str(), m.version, m.child_slots);
    for (int s = 0; s < kMbsSections; ++s)
        std::printf("  %-9s @0x%06llx  %6u x %3u\n", mbs_section_name(MbsSection(s)), (unsigned long long)m.offset[s],
                    m.count[s], kMbsStride[s]);
    for (size_t i = 0; i < m.motions.size(); ++i) {
        const auto& mo = m.motions[i];
        size_t frames = 0;
        for (size_t t = 0; t < mo.track_count; ++t) frames += m.tracks[mo.first_track + t].frame_count;
        std::printf("  motion %3zu %-24s tracks %2u frames %4zu%s\n", i, mo.name.c_str(), mo.track_count, frames,
                    mo.flags & 1 ? " (disabled)" : "");
    }
    std::set<int> used;
    for (const auto& p : m.parts)
        if (!p.untextured()) used.insert(p.texture);
    std::string u;
    for (int t : used) u += " " + std::to_string(t);
    long tc = ftx_children(a, path);
    std::printf("textures used:%s; paired ftx children: %ld; violations: %zu\n", u.c_str(), tc,
                tc < 0 ? 0 : mbs_texture_violations(m, size_t(tc)));
    return 0;
}

// Element-texture research: every part record (piece id, atlas UV rect, local position rect) and, per motion, which
// piece ids its frames draw. Writes <out>/parts.csv, <out>/usage.csv and <out>/cells.csv.
int parts_dump(const fs::path& cpk, const std::string& path, const fs::path& out) {
    CpkArchive a{cpk};
    const CpkEntry* e = a.find(path);
    if (!e) { std::fprintf(stderr, "not found: %s\n", path.c_str()); return 1; }
    auto bytes = a.read(*e);
    Mbs m = parse_mbs(bytes);
    fs::create_directories(out);
    auto rect = [](const MbsVec2Set& s, float r[4]) {
        r[0] = r[1] = 1e30f; r[2] = r[3] = -1e30f;
        for (int k = 1; k <= 4; ++k) {
            r[0] = std::min(r[0], s.v[k][0]); r[1] = std::min(r[1], s.v[k][1]);
            r[2] = std::max(r[2], s.v[k][0]); r[3] = std::max(r[3], s.v[k][1]);
        }
    };
    FILE* f = std::fopen((out / "parts.csv").string().c_str(), "w");
    std::fprintf(f, "index,id,texture,flags,blend,vis_mask,b4,u0,v0,u1,v1,x0,y0,x1,y1\n");
    for (size_t i = 0; i < m.parts.size(); ++i) {
        const auto& p = m.parts[i];
        float uv[4] = {0, 0, 0, 0}, ps[4];
        if (!p.untextured() && p.uv < m.uvs.size()) rect(m.uvs[p.uv], uv);
        rect(m.positions[p.pos], ps);
        std::fprintf(f, "%zu,%u,%u,%u,%u,%u,%u,%.6f,%.6f,%.6f,%.6f,%.2f,%.2f,%.2f,%.2f\n", i, p.id, p.texture, p.flags,
                     p.blend, p.vis_mask, p.b4, uv[0], uv[1], uv[2], uv[3], ps[0], ps[1], ps[2], ps[3]);
    }
    std::fclose(f);
    f = std::fopen((out / "cells.csv").string().c_str(), "w");
    std::fprintf(f, "cell,first_part,part_count,flags\n");
    for (size_t i = 0; i < m.cells.size(); ++i)
        std::fprintf(f, "%zu,%u,%u,%u\n", i, m.cells[i].first_part, m.cells[i].part_count, m.cells[i].flags);
    std::fclose(f);
    f = std::fopen((out / "usage.csv").string().c_str(), "w");
    std::fprintf(f, "motion,name,track,channel,frame,cell,part_index,id\n");
    for (size_t mi = 0; mi < m.motions.size(); ++mi) {
        const auto& mo = m.motions[mi];
        for (size_t t = 0; t < mo.track_count; ++t) {
            const auto& tr = m.tracks[mo.first_track + t];
            for (size_t fr = 0; fr < tr.frame_count; ++fr) {
                const auto& frm = m.frames[tr.first_frame + fr];
                if (frm.cell >= m.cells.size()) continue;
                const auto& c = m.cells[frm.cell];
                for (uint32_t k = 0; k < c.part_count; ++k)
                    std::fprintf(f, "%zu,%s,%zu,%u,%zu,%u,%u,%u\n", mi, mo.name.c_str(), t, tr.channel, fr, frm.cell,
                                 c.first_part + k, m.parts[c.first_part + k].id);
            }
        }
    }
    std::fclose(f);
    std::printf("%zu parts, %zu cells, %zu motions -> %s\n", m.parts.size(), m.cells.size(), m.motions.size(),
                out.string().c_str());
    return 0;
}

int verify(const fs::path& cpk) {
    CpkArchive a{cpk};
    size_t mbs = 0, mcb = 0, motions = 0, parts = 0, paired = 0, viol = 0, viol_files = 0, bad = 0, mcb_recs = 0, mcb_short = 0;
    int max_tex = -1;
    size_t nz[kMbsSections] = {};
    for (const auto& e : a.entries()) {
        bool is_b = has_ext(e.name, ".mbs"), is_c = has_ext(e.name, ".mcb");
        if (!is_b && !is_c) continue;
        std::string path = e.path();
        try {
            auto bytes = a.read(e);
            if (is_c) {
                ++mcb;
                auto c = parse_mcb(bytes);
                mcb_recs += c.records.size();
                if (c.missing) ++mcb_short;
                continue;
            }
            ++mbs;
            Mbs m = parse_mbs(bytes);
            motions += m.motions.size();
            parts += m.parts.size();
            for (int s = 0; s < kMbsSections; ++s)
                if (m.count[s]) ++nz[s];
            for (const auto& p : m.parts)
                if (!p.untextured()) max_tex = std::max(max_tex, int(p.texture));
            long tc = ftx_children(a, path);
            if (tc >= 0) {
                ++paired;
                if (size_t v = mbs_texture_violations(m, size_t(tc))) {
                    viol += v;
                    ++viol_files;
                    std::fprintf(stderr, "TEX %s: %zu parts index >= %ld children\n", path.c_str(), v, tc);
                }
            }
        } catch (const std::exception& ex) {
            ++bad;
            std::fprintf(stderr, "FAIL %s: %s\n", path.c_str(), ex.what());
        }
    }
    std::printf("%zu mbs (%zu with ftx), %zu motions, %zu parts, max texture index %d, %zu texture violations in %zu files; "
                "non-empty quad3d=%zu aux=%zu s108=%zu s110=%zu s118=%zu; %zu mcb, %zu records, %zu with count > records; %zu failures\n",
                mbs, paired, motions, parts, max_tex, viol, viol_files, nz[int(MbsSection::Quad3D)],
                nz[int(MbsSection::Aux)], nz[int(MbsSection::Ev108)], nz[int(MbsSection::S110)],
                nz[int(MbsSection::S118)], mcb, mcb_recs, mcb_short, bad);
    return bad ? 1 : 0;
}

int bsb_info(const fs::path& cpk, const std::string& path) {
    CpkArchive a{cpk};
    const CpkEntry* e = a.find(path);
    if (!e) { std::fprintf(stderr, "not found: %s\n", path.c_str()); return 1; }
    auto bytes = a.read(*e);
    Bsb s = parse_bsb(bytes);
    std::printf("%s: version 0x%x bounds %d,%d..%d,%d names %zu items %zu\n", path.c_str(), s.version, s.bounds[0],
                s.bounds[1], s.bounds[2], s.bounds[3], s.names.size(), s.items.size());
    for (size_t i = 0; i < s.names.size(); ++i) std::printf("  name %3zu %s\n", i, s.names[i].c_str());
    for (const auto& it : s.items)
        if (it.has_mone)
            std::printf("  %*smone %-20s pos %6d %6d %6d scale %.2f %.2f layer %d motion %d mbs %s\n", it.depth, "", it.name.c_str(),
                        it.x, it.y, it.z, it.scale_x, it.scale_y, it.mone.layer, it.mone.motion,
                        s.name(it.mone.mbs) ? s.name(it.mone.mbs)->c_str() : "-");
    return 0;
}

int bsb_verify(const fs::path& cpk) {
    CpkArchive a{cpk};
    std::set<std::string> paths;
    for (const auto& e : a.entries()) paths.insert(lower(e.path()));
    size_t files = 0, items = 0, mones = 0, art = 0, missing = 0, bad = 0;
    for (const auto& e : a.entries()) {
        if (!has_ext(e.name, ".bsb")) continue;
        ++files;
        try {
            Bsb s = parse_bsb(a.read(e));
            items += s.items.size();
            for (const auto& it : s.items) {
                if (!it.has_mone) continue;
                ++mones;
                if (!s.name(it.mone.mbs)) continue;
                ++art;
                for (int32_t k : {it.mone.mbs, it.mone.ftx})
                    if (s.name(k) && !paths.count(lower(*s.name(k)))) {
                        if (++missing <= 5) std::fprintf(stderr, "MISSING %s: %s\n", e.path().c_str(), s.name(k)->c_str());
                    }
            }
        } catch (const std::exception& ex) {
            ++bad;
            std::fprintf(stderr, "FAIL %s: %s\n", e.path().c_str(), ex.what());
        }
    }
    std::printf("%zu bsb, %zu items, %zu art items (%zu with names), %zu unresolved art names; %zu failures\n", files, items,
                mones, art, missing, bad);
    return bad ? 1 : 0;
}

// Experimental (element-textures fork): writes the helmet-off rebuilds of player/Fighter00.mbs and
// player/Fighter00_select.mbs (character-select preview bank) for offline checks.
int helmet_off(const fs::path& cpk, const fs::path& out, const fs::path& out_select) {
    CpkArchive a{cpk};
    const CpkEntry* e = a.find("player/Fighter00.mbs");
    if (!e) { std::fprintf(stderr, "not found: player/Fighter00.mbs\n"); return 1; }
    auto main_bytes = a.read(*e);
    auto one = [&](const std::vector<uint8_t>& bytes, const fs::path& to) {
        HelmetOffStats st;
        std::string why;
        auto img = mbs_helmet_off(bytes.data(), bytes.size(), &st, &why, main_bytes.data(), main_bytes.size());
        if (img.empty()) { std::fprintf(stderr, "helmet-off: %s\n", why.c_str()); return 1; }
        FILE* f = std::fopen(to.string().c_str(), "wb");
        if (!f) return 1;
        std::fwrite(img.data(), 1, img.size(), f);
        std::fclose(f);
        std::printf("helmet-off %s: parts %u -> %u, positions %u -> %u, cells %u (%u wear the helmet), %u helmet parts -> "
                    "head, %u hidden; %zu bytes\n", to.filename().string().c_str(), st.parts_in, st.parts_out, st.pos_in,
                    st.pos_out, st.cells, st.worn_cells, st.replaced, st.hidden, img.size());
        Mbs m = parse_mbs(img);  // the rebuilt file still parses
        std::printf("reparsed: %zu parts, %zu cells\n", m.parts.size(), m.cells.size());
        return 0;
    };
    if (int r = one(main_bytes, out)) return r;
    if (out_select.empty()) return 0;
    const CpkEntry* es = a.find("player/Fighter00_select.mbs");
    if (!es) { std::fprintf(stderr, "not found: player/Fighter00_select.mbs\n"); return 1; }
    return one(a.read(*es), out_select);
}

// Experimental (element-textures fork): writes the Wizard hood-up rebuild of player/Wizard00.mbs for offline checks.
int wizard_hood(const fs::path& cpk, const fs::path& out) {
    CpkArchive a{cpk};
    const CpkEntry* e = a.find("player/Wizard00.mbs");
    if (!e) { std::fprintf(stderr, "not found: player/Wizard00.mbs\n"); return 1; }
    auto bytes = a.read(*e);
    HelmetOffStats st;
    std::string why;
    auto img = mbs_wizard_hood(bytes.data(), bytes.size(), &st, &why, bytes.data(), bytes.size());
    if (img.empty()) { std::fprintf(stderr, "wizard-hood: %s\n", why.c_str()); return 1; }
    FILE* f = std::fopen(out.string().c_str(), "wb");
    if (!f) return 1;
    std::fwrite(img.data(), 1, img.size(), f);
    std::fclose(f);
    std::printf("wizard-hood: parts %u -> %u, positions %u -> %u, %u cells hooded, %u hidden; %zu bytes\n", st.parts_in,
                st.parts_out, st.pos_in, st.pos_out, st.worn_cells, st.hidden, img.size());
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 3) return usage();
    std::string cmd = argv[1];
    try {
        if (cmd == "bsb-verify") return bsb_verify(fs::path(argv[2]));
        if (cmd == "bsb-info" && argc >= 4) return bsb_info(fs::path(argv[2]), argv[3]);
        if (cmd == "verify") return verify(fs::path(argv[2]));
        if (cmd == "info" && argc >= 4) return info(fs::path(argv[2]), argv[3]);
        if (cmd == "helmet-off" && argc >= 4)
            return helmet_off(fs::path(argv[2]), fs::path(argv[3]), argc >= 5 ? fs::path(argv[4]) : fs::path());
        if (cmd == "wizard-hood" && argc >= 4) return wizard_hood(fs::path(argv[2]), fs::path(argv[3]));
        if (cmd == "parts" && argc >= 5) return parts_dump(fs::path(argv[2]), argv[3], fs::path(argv[4]));
        return usage();
    } catch (const std::exception& ex) {
        std::fprintf(stderr, "error: %s\n", ex.what());
        return 1;
    }
}
