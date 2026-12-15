// See look.h. Element tables and mask rules: PC port/src/render/element_swap.cpp
// (keep the two in step; ids are our part ids).
#include "customize/look.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <map>

#include "customize/vita_atlas.h"
#include "customize/vita_mbs.h"

namespace customize {
namespace {

struct Range { int lo, hi; };
struct Element { const char* name; std::vector<Range> ids; };

const std::vector<Element> kFighter = {
    {"head", {{1100, 1135}, {1200, 1235}}},
    {"torso", {{0, 82}, {1000, 1051}}},
    {"shoulders", {{700, 914}}},
    {"arms", {{500, 633}, {2000, 2103}}},
    {"legs", {{100, 419}}},
    {"skin", {}},
};
const std::vector<Element> kElf = {
    {"hair", {{0, 125}}},
    {"cloak", {{1500, 1747}}},
    {"tunic", {{1000, 1115}, {500, 500}, {520, 520}, {529, 529}, {543, 543}, {557, 558}, {572, 572}, {590, 590}, {611, 612}, {625, 625}, {643, 643}, {651, 651}, {665, 667}, {680, 681}, {707, 707}, {719, 719}, {732, 732}, {745, 746}, {760, 761}, {785, 785}, {792, 792}, {865, 867}, {875, 875}, {889, 889}}},
    {"arms", {{502, 502}, {505, 507}, {509, 509}, {522, 522}, {546, 546}, {549, 549}, {561, 561}, {564, 564}, {574, 574}, {577, 577}, {585, 589}, {592, 592}, {598, 598}, {614, 614}, {617, 617}, {626, 627}, {636, 636}, {646, 646}, {654, 654}, {668, 668}, {671, 671}, {684, 684}, {687, 687}, {694, 696}, {712, 712}, {722, 722}, {735, 735}, {749, 749}, {752, 752}, {764, 764}, {775, 775}, {778, 778}, {788, 788}, {795, 795}, {798, 798}, {809, 810}, {815, 815}, {837, 837}, {847, 847}, {850, 850}, {878, 878}, {890, 892}, {900, 903}, {950, 950}, {952, 954}, {956, 956}, {958, 959}}},
    {"legs", {{508, 508}, {510, 519}, {523, 528}, {530, 533}, {536, 536}, {539, 542}, {550, 556}, {565, 567}, {569, 571}, {579, 584}, {600, 608}, {610, 610}, {618, 624}, {628, 633}, {637, 642}, {647, 649}, {658, 664}, {672, 677}, {679, 679}, {688, 689}, {691, 692}, {700, 705}, {713, 718}, {725, 731}, {738, 744}, {753, 759}, {767, 774}, {779, 784}, {790, 791}, {799, 805}, {816, 822}, {826, 832}, {838, 844}, {851, 856}, {860, 864}, {869, 874}, {880, 888}}},
    {"skin", {{501, 501}, {503, 504}, {521, 521}, {544, 545}, {547, 548}, {559, 560}, {573, 573}, {575, 576}, {591, 591}, {593, 593}, {596, 597}, {609, 609}, {613, 613}, {615, 615}, {635, 635}, {644, 645}, {655, 656}, {669, 670}, {682, 683}, {685, 686}, {706, 706}, {708, 709}, {711, 711}, {720, 721}, {723, 723}, {733, 734}, {736, 737}, {747, 748}, {750, 751}, {762, 763}, {765, 766}, {776, 777}, {786, 787}, {789, 789}, {793, 794}, {796, 797}, {811, 812}, {833, 836}, {845, 846}, {848, 849}, {857, 858}, {876, 877}}},
};
const std::vector<int> kDwarfHelmet = {2, 5, 6, 11, 12, 15, 16, 23, 31, 35, 38, 42, 52, 56, 58, 60, 62, 66, 67, 72};
const std::vector<Element> kDwarf = {
    {"fur", {{0, 0}, {7, 7}, {20, 20}, {22, 22}, {30, 30}, {32, 32}, {34, 34}, {36, 36}, {40, 40}, {50, 50}, {54, 54}, {61, 61}, {68, 68}, {69, 69}, {70, 70}}},
    {"helmet", {}},
    {"wings", {{1, 1}, {3, 3}, {10, 10}, {13, 13}, {14, 14}, {17, 17}, {24, 24}, {37, 37}, {41, 41}, {44, 44}, {51, 51}, {53, 53}, {71, 71}, {73, 73}}},
    {"armour", {}},
    {"cloth", {}},
    {"skin", {{2, 2}, {5, 5}, {6, 6}, {11, 11}, {12, 12}, {15, 15}, {16, 16}, {23, 23}, {31, 31}, {35, 35}, {38, 38}, {42, 42}, {52, 52}, {56, 56}, {58, 58}, {60, 60}, {62, 62}, {66, 66}, {67, 67}, {72, 72}, {100, 4108}}},
};
const std::vector<Element> kSorceress = {
    {"hair", {{1, 62}, {78, 79}, {100, 199}, {200, 212}}},
    {"hat", {{66, 66}, {70, 77}, {80, 99}, {1610, 1616}}},
    {"top", {{1007, 1008}, {1010, 1013}, {1015, 1018}, {1020, 1023}, {1025, 1027}, {1030, 1038}, {1040, 1043}, {1045, 1045}, {1047, 1052}, {1054, 1056}, {1058, 1062}, {1064, 1068}, {1070, 1075}, {1077, 1082}, {1084, 1086}, {1090, 1097}, {1200, 1399}, {1600, 1604}}},
    {"skirt", {{500, 799}, {1000, 1003}, {1009, 1009}, {1014, 1014}, {1019, 1019}, {1024, 1024}, {1039, 1039}, {1044, 1044}, {1046, 1046}, {1053, 1053}, {1057, 1057}, {1076, 1076}, {1083, 1083}, {1087, 1087}}},
    {"shoes", {{1400, 1537}}},
    {"skin", {}},
};
const std::vector<Element> kAmazon = {
    {"hair", {{10, 13}, {30, 31}, {51, 52}, {70, 71}, {90, 90}, {100, 359}}},
    {"feather", {{360, 373}}},
    {"bikini", {}},
    {"boots", {}},
    {"tattoo", {}},
    {"skin", {{0, 3}, {20, 22}, {41, 48}, {61, 62}, {81, 82}, {380, 380}, {400, 4999}}},
};
const std::vector<Element> kWizard = {
    {"hair", {{0, 32}, {200, 299}}},
    {"cape", {{500, 599}}},
    {"robe", {{1000, 1099}, {1200, 1299}, {1500, 1599}, {2500, 2699}}},
    {"belt", {}},
    {"boots", {}},
    {"trousers", {{2000, 2099}}},
};

struct ClassRow { const char* name; const std::vector<Element>* elements; int skin_split; };
// skin_split: skin shares pieces with other elements, mixed per pixel: 1 Elf, 2 Sorceress, 3 Dwarf, 4 Amazon, 5 Wizard
const ClassRow kClasses[6] = {{"Fighter", &kFighter, 0}, {"Amazon", &kAmazon, 4}, {"Elf", &kElf, 1},
                              {"Dwarf", &kDwarf, 3},     {"Sorceress", &kSorceress, 2}, {"Wizard", &kWizard, 5}};

std::vector<int> ids_of(const Element& el) {
    std::vector<int> ids;
    for (auto r : el.ids)
        for (int i = r.lo; i <= r.hi; ++i) ids.push_back(i);
    return ids;
}

}  // namespace

struct Piece { int x0, y0, x1, y1; };  // child-0 atlas pixel rect (exclusive)
struct Atlas { int w = 0, h = 0; Bc fmt = Bc::Dxt5; std::vector<uint8_t> data; };  // linear blocks

struct ClassLook {
    int game_class = 0;
    ClassRow row{};
    std::map<int, Piece> pieces;
    Atlas src[5];
    bool colour_tried[5] = {};
    uint32_t base_off = 0, base_size = 0;
    bool masks_tried = false;
    std::vector<uint16_t> layers[5];  // per 4x4 block, a bit per pixel. Dwarf: armour, cloth, helmet. Amazon: bikini, boots, tattoo, hair, feather. Wizard: belt, gloves+book, boots
    std::vector<uint16_t> skin;       // Elf / Sorceress skin pixels
    std::vector<uint16_t> owned[kCustomElements];  // per 4x4 block, the pixels of each element's pieces
    bool owners_built = false;

    int w() const { return src[0].w; }
    int h() const { return src[0].h; }
    // Pixel distances / areas tuned on the PC's 4096 atlases, scaled to this one.
    int px(int n) const { return std::max(1, int(std::lround(n * w() / 4096.0))); }
    size_t area(size_t n) const { return std::max<size_t>(1, size_t(std::llround(double(n) * w() * h() / (4096.0 * 4096.0)))); }
    const Piece* piece(int id) const {
        auto it = pieces.find(id);
        return it == pieces.end() ? nullptr : &it->second;
    }
};

namespace {

std::string load_colour(ClassLook& st, const FileReader& read, int c) {
    if (st.colour_tried[c]) return st.src[c].data.empty() ? "colour not loaded" : "";
    st.colour_tried[c] = true;
    char name[64];
    std::snprintf(name, sizeof name, "player/%s%02d.ftx", st.row.name, c);
    std::vector<uint8_t> f = read(name);
    if (f.empty()) return std::string("no ") + name;
    std::vector<GxtTexture> tex;
    std::string why = gxt_textures(f.data(), f.size(), tex);
    if (!why.empty()) return std::string(name) + ": " + why;
    const GxtTexture& t = tex[0];
    if (c && (int(t.width) != st.src[0].w || int(t.height) != st.src[0].h)) return std::string(name) + ": size differs from colour 00";
    Atlas& a = st.src[c];
    a.w = int(t.width), a.h = int(t.height), a.fmt = t.format;
    a.data.resize(t.data_size);
    unswizzle_blocks(f.data() + t.data_off, a.data.data(), t.width, t.height);
    if (c == 0) st.base_off = t.data_off, st.base_size = t.data_size;
    return "";
}

void decode(const Atlas& a, size_t b, uint8_t out[64]) { bc_decode(a.data.data() + b * 16, a.fmt, out); }

// Masked pixels take the source's colour, on top of what the elements copied.
void apply_blocks(const std::vector<uint16_t>& masks, Atlas& dst, const Atlas& src) {
    if (masks.size() != dst.data.size() / 16 || src.data.size() != dst.data.size()) return;
    for (size_t b = 0; b < masks.size(); ++b) {
        const uint16_t m = masks[b];
        if (!m) continue;
        uint8_t* d = dst.data.data() + b * 16;
        const uint8_t* s = src.data.data() + b * 16;
        if (src.fmt == dst.fmt && !std::memcmp(d, s, 16)) continue;
        if (m == 0xffff) {
            bc_convert(s, src.fmt, dst.fmt, d);
            continue;
        }
        uint8_t have[64], want[64];
        bc_decode(d, dst.fmt, have);
        bc_decode(s, src.fmt, want);
        bool same = true;
        for (int i = 0; i < 16 && same; ++i)
            if (m >> i & 1) same = !std::memcmp(have + i * 4, want + i * 4, 4);
        if (same) continue;
        for (int i = 0; i < 16; ++i)
            if (m >> i & 1) std::memcpy(have + i * 4, want + i * 4, 4);
        uint8_t was[16], enc[16], got[64], keep[64], conv[16];
        std::memcpy(was, d, 16);
        bc_decode(was, dst.fmt, keep);
        bc_encode(have, dst.fmt, enc, was, s);
        bc_decode(enc, dst.fmt, got);
        // A block mixing two looks (skin and eye / hair) may lose detail in one colour line: keep whichever of the
        // re-encoded mix and the two untouched blocks is closest to the wanted pixels (alpha-weighted).
        auto err = [&](const uint8_t* q) {
            long e = 0;
            for (int i = 0; i < 16; ++i) {
                long dd = 0;
                for (int c = 0; c < 3; ++c) dd += long(q[i * 4 + c] - have[i * 4 + c]) * (q[i * 4 + c] - have[i * 4 + c]);
                const long da = long(q[i * 4 + 3]) - have[i * 4 + 3];
                e += dd * (1 + have[i * 4 + 3] / 16) + da * da * 16;
            }
            return e;
        };
        const long e_enc = err(got), e_keep = err(keep), e_want = err(want);
        if (e_enc <= e_keep && e_enc <= e_want) std::memcpy(d, enc, 16);
        else if (e_want < e_keep) bc_convert(s, src.fmt, dst.fmt, conv), std::memcpy(d, conv, 16);
    }
}

// Which element's pieces each atlas pixel belongs to. The atlas packs pieces tight: a 4x4 block at a piece's edge often
// holds pixels of a neighbour piece of another element, so elements are copied per pixel, not per block. A block with
// one element's pixels only (padding around them included) goes whole.
void build_owners(ClassLook& st) {
    st.owners_built = true;
    const int w = st.w(), h = st.h(), bw = w / 4, bh = h / 4;
    const auto& el = *st.row.elements;
    std::vector<int8_t> own(size_t(w) * h, -1);
    size_t clash = 0;
    for (int e = 0; e < kCustomElements && e < int(el.size()); ++e)
        for (int id : ids_of(el[size_t(e)])) {
            const Piece* p = st.piece(id);
            if (!p) continue;
            for (int y = p->y0; y < p->y1; ++y)
                for (int x = p->x0; x < p->x1; ++x) {
                    int8_t& o = own[size_t(y) * w + x];
                    if (o < 0) o = int8_t(e);
                    else if (o != e) ++clash;
                }
        }
    for (auto& m : st.owned) m.assign(size_t(bw) * bh, 0);
    for (int by = 0; by < bh; ++by)
        for (int bx = 0; bx < bw; ++bx) {
            uint16_t bits[kCustomElements] = {};
            int kinds = 0, last = -1;
            for (int i = 0; i < 16; ++i) {
                const int o = own[size_t(by * 4 + i / 4) * w + bx * 4 + i % 4];
                if (o < 0) continue;
                if (!bits[o]) ++kinds, last = o;
                bits[o] |= uint16_t(1u << i);
            }
            const size_t b = size_t(by) * bw + bx;
            if (kinds == 1) st.owned[last][b] = 0xffff;
            else
                for (int e = 0; e < kCustomElements; ++e) st.owned[e][b] = bits[e];
        }
    if (clash) std::fprintf(stderr, "customize: %s: %zu atlas pixels in pieces of two elements\n", st.row.name, clash);
}

// Elf / Sorceress skin (PC build_skin_blocks). Elf: file 1 has orange-brown skin and near-white hair, file 2 pale
// neutral skin. Sorceress: skin is warm in all five files and moves little between them, what she wears does not.
void build_skin_blocks(ClassLook& st) {
    const Atlas &c1 = st.src[1], &c2 = st.src[2];
    const bool elf = st.row.skin_split == 1;
    const int w = st.w(), h = st.h(), bw = w / 4, bh = h / 4;
    enum : uint8_t { kLoose = 1, kStrict = 2, kOrange = 4, kHairlike = 8, kOpaque = 16, kAny = 32, kSkin = 64, kFinal = 128 };
    std::vector<uint8_t> f(size_t(w) * h), done(size_t(bw) * bh), varies(size_t(w) * h), dim(size_t(w) * h);
    const auto& el = *st.row.elements;
    std::vector<int> hair = ids_of(el[0]), legs = ids_of(el[4]);
    const size_t nhair = hair.size();
    hair.insert(hair.end(), legs.begin(), legs.end());
    if (!elf) {
        auto top = ids_of(el[2]);
        hair.insert(hair.end(), top.begin(), top.end());
    }
    for (int id : hair) {
        const Piece* p = st.piece(id);
        if (!p) continue;
        for (int by = p->y0 / 4; by < (p->y1 + 3) / 4 && by < bh; ++by)
            for (int bx = p->x0 / 4; bx < (p->x1 + 3) / 4 && bx < bw; ++bx) {
                const size_t b = size_t(by) * bw + bx;
                if (done[b]) continue;
                done[b] = 1;
                if (!elf) {
                    uint8_t all[5][64];
                    for (int c = 0; c < 5; ++c) decode(st.src[c], b, all[c]);
                    for (int i = 0; i < 16; ++i) {
                        int lo[3] = {255, 255, 255}, hi[3] = {0, 0, 0};
                        bool warm = true;
                        float minsat = 1.f;
                        for (int c = 0; c < 5; ++c) {
                            const uint8_t* q = all[c] + i * 4;
                            warm = warm && q[0] >= q[1] && q[1] >= q[2];
                            minsat = std::min(minsat, q[0] ? float(q[0] - q[2]) / float(q[0]) : 0.f);
                            for (int k = 0; k < 3; ++k) lo[k] = std::min(lo[k], int(q[k])), hi[k] = std::max(hi[k], int(q[k]));
                        }
                        const int spread = hi[0] - lo[0] + hi[1] - lo[1] + hi[2] - lo[2];
                        uint8_t v = all[0][i * 4 + 3] > 0 ? kAny : 0;
                        varies[size_t(by * 4 + i / 4) * w + bx * 4 + i % 4] = spread >= 120;  // hair: its hue moves between files
                        if (v && warm) {
                            if ((minsat > 0.28f && lo[0] > 60 && spread < 170) || (lo[0] > 190 && minsat > 0.08f && spread < 80)) v |= kLoose;
                            if (minsat > 0.33f && lo[0] > 105 && spread < 130) v |= kStrict;
                        }
                        f[size_t(by * 4 + i / 4) * w + bx * 4 + i % 4] = v;
                    }
                    continue;
                }
                uint8_t p1[64], p2[64];
                decode(c1, b, p1), decode(c2, b, p2);
                for (int i = 0; i < 16; ++i) {
                    const int r1 = p1[i * 4], g1 = p1[i * 4 + 1], b1 = p1[i * 4 + 2], al = p1[i * 4 + 3];
                    const int r2 = p2[i * 4], g2 = p2[i * 4 + 1], b2 = p2[i * 4 + 2];
                    uint8_t v = 0;
                    const bool orange = float(r1 - b1) > 0.42f * float(r1);
                    if (orange) v |= kOrange;
                    if (float(r1 - b1) < 0.25f * float(r1) && r1 > 110) v |= kHairlike;
                    if (al > 128) v |= kOpaque;
                    if (al > 0) v |= kAny;
                    if (al > 0 && r1 >= g1 && g1 >= b1 && orange && r1 > 50 && std::max({r2, g2, b2}) - std::min({r2, g2, b2}) < 40) {
                        if (r2 > 90) v |= kLoose;
                        if (r2 > 160) v |= kStrict;
                        if (r2 > 40) dim[size_t(by * 4 + i / 4) * w + bx * 4 + i % 4] = 1;
                    }
                    f[size_t(by * 4 + i / 4) * w + bx * 4 + i % 4] = v;
                }
            }
    }
    // Skin = what grows from the middle of the confident areas.
    const int sr = st.px(3);
    std::vector<int> stack;
    for (int y = sr; y < h - sr; ++y)
        for (int x = sr; x < w - sr; ++x) {
            if (!(f[size_t(y) * w + x] & kStrict)) continue;
            bool seed = true;
            for (int dy = -sr; dy <= sr && seed; ++dy)
                for (int dx = -sr + std::abs(dy); dx <= sr - std::abs(dy); ++dx)
                    if (!(f[size_t(y + dy) * w + x + dx] & kStrict)) { seed = false; break; }
            if (seed) f[size_t(y) * w + x] |= kSkin, stack.push_back(y * w + x);
        }
    // Pixels of pieces hair[from..to) whose colours in the five files move like the reference pixels' do: log ratio to
    // the reference mean per file, spread over the files < 0.17 (skin, shaded: 0.03-0.15; hair / cloth / trim / boots
    // 0.25+).
    std::vector<uint8_t> seen(size_t(bw) * bh);
    auto blocks_of = [&](size_t from, size_t to, auto&& fn) {
        std::fill(seen.begin(), seen.end(), uint8_t(0));
        for (size_t k = from; k < to; ++k) {
            const Piece* pp = st.piece(hair[k]);
            if (!pp) continue;
            const Piece& p = *pp;
            for (int by = p.y0 / 4; by < (p.y1 + 3) / 4 && by < bh; ++by)
                for (int bx = p.x0 / 4; bx < (p.x1 + 3) / 4 && bx < bw; ++bx) {
                    const size_t b = size_t(by) * bw + bx;
                    if (seen[b]) continue;
                    seen[b] = 1;
                    uint8_t all[5][64];
                    for (int c = 0; c < 5; ++c) decode(st.src[c], b, all[c]);
                    fn(bx, by, all);
                }
        }
    };
    auto follow_ref = [&](size_t from, size_t to, auto&& is_ref, auto&& is_cand, auto&& take) {
        double ref[5][3] = {};
        long nref = 0;
        blocks_of(from, to, [&](int bx, int by, const uint8_t (&all)[5][64]) {
            for (int i = 0; i < 16; ++i) {
                if (!is_ref(f[size_t(by * 4 + i / 4) * w + bx * 4 + i % 4])) continue;
                for (int c = 0; c < 5; ++c)
                    for (int k = 0; k < 3; ++k) ref[c][k] += all[c][i * 4 + k];
                ++nref;
            }
        });
        if (nref < 64) return;
        float lr[5][3];
        for (int c = 0; c < 5; ++c)
            for (int k = 0; k < 3; ++k) lr[c][k] = std::log(float(ref[c][k] / double(nref)) + 8.f);
        blocks_of(from, to, [&](int bx, int by, const uint8_t (&all)[5][64]) {
            for (int i = 0; i < 16; ++i) {
                const size_t at = size_t(by * 4 + i / 4) * w + bx * 4 + i % 4;
                if (!is_cand(f[at])) continue;
                float spread = 0.f;
                for (int k = 0; k < 3; ++k) {
                    float d[5], mean = 0.f, var = 0.f;
                    for (int c = 0; c < 5; ++c) d[c] = std::log(float(all[c][i * 4 + k]) + 8.f) - lr[c][k], mean += d[c];
                    mean /= 5.f;
                    for (int c = 0; c < 5; ++c) var += (d[c] - mean) * (d[c] - mean);
                    spread += std::sqrt(var / 5.f);
                }
                if (spread < 3.f * 0.17f) take(at);
            }
        });
    };
    while (!stack.empty()) {
        const int at = stack.back();
        stack.pop_back();
        for (int d : {-1, 1, -w, w}) {
            const int n = at + d;
            if (n < 0 || n >= w * h) continue;
            uint8_t& v = f[size_t(n)];
            if ((v & kLoose) && !(v & kSkin)) v |= kSkin, stack.push_back(n);
        }
    }
    // Elf: the far ear lies in shadow; in file 2 half of it is too dark for the loose test. Skin colours that are only too
    // dark take it when they touch the skin (or the loose ear) of the same head piece, a few pixels at most.
    if (elf) {
        std::vector<uint8_t> head(size_t(w) * h), depth(size_t(w) * h, 255);
        std::vector<int> cur, next;
        for (size_t n = 0; n < nhair; ++n)
            if (const Piece* p = st.piece(hair[n]))
                for (int y = p->y0; y < p->y1; ++y)
                    for (int x = p->x0; x < p->x1; ++x) head[size_t(y) * w + x] = 1;
        for (size_t at = 0; at < head.size(); ++at)
            if (head[at] && (f[at] & (kSkin | kLoose))) depth[at] = 0, cur.push_back(int(at));
        for (int d = 1; d <= st.px(16) && !cur.empty(); ++d, cur.swap(next)) {
            next.clear();
            for (int at : cur)
                for (int o : {-1, 1, -w, w}) {
                    const int n = at + o;
                    if (n < 0 || n >= w * h || !head[size_t(n)] || !dim[size_t(n)] || depth[size_t(n)] != 255) continue;
                    depth[size_t(n)] = uint8_t(d), f[size_t(n)] |= kLoose, next.push_back(n);
                }
        }
    }
    // Head pieces: all-skin pieces whole; in the face, eyes and lines inside the skin go with it, the hair does not.
    std::vector<uint8_t> a, t;
    for (size_t n = 0; n < hair.size(); ++n) {
        const Piece* p = st.piece(hair[n]);
        if (!p) continue;
        const int pw = p->x1 - p->x0, ph = p->y1 - p->y0;
        long opaque = 0, orange = 0, skin = 0;
        for (int y = p->y0; y < p->y1; ++y)
            for (int x = p->x0; x < p->x1; ++x) {
                const uint8_t v = f[size_t(y) * w + x];
                opaque += (v & kOpaque) != 0, orange += (v & kOpaque) && (v & kOrange), skin += (v & kSkin) != 0;
            }
        const bool head = elf && n < nhair;
        if (head && opaque && float(orange) > 0.85f * float(opaque)) {
            for (int y = p->y0; y < p->y1; ++y)
                for (int x = p->x0; x < p->x1; ++x)
                    if (f[size_t(y) * w + x] & kAny) f[size_t(y) * w + x] |= kFinal;
            continue;
        }
        if (head)  // the far ear: hair cuts it off from the face, too dark in file 2 for a seed
            for (int y = p->y0; y < p->y1; ++y)
                for (int x = p->x0; x < p->x1; ++x) {
                    uint8_t& v = f[size_t(y) * w + x];
                    if ((v & kLoose) && !(v & kSkin)) v |= kSkin, ++skin;
                }
        if (!skin) continue;
        // Small mostly-skin pieces (the face strips with the eyes) switch whole: at 1024 px a split smears the eyes. Not
        // the pixels whose colour moves a lot between the files: hair painted on the scalp stays with the Hair row.
        if (!elf && size_t(pw) * ph <= st.area(64 * 64) && opaque && float(skin) > 0.4f * float(opaque)) {
            for (int y = p->y0; y < p->y1; ++y)
                for (int x = p->x0; x < p->x1; ++x)
                    if ((f[size_t(y) * w + x] & kAny) && !varies[size_t(y) * w + x]) f[size_t(y) * w + x] |= kFinal;
            continue;
        }
        for (int y = p->y0; y < p->y1; ++y)
            for (int x = p->x0; x < p->x1; ++x)
                if (f[size_t(y) * w + x] & kSkin) f[size_t(y) * w + x] |= kFinal;
        if (elf && !head) continue;
        const int kR = st.px(elf ? 12 : 2), kPad = kR + 2;
        const int cw = pw + 2 * kPad, ch = ph + 2 * kPad;
        a.assign(size_t(cw) * ch, 0);
        for (int y = 0; y < ph; ++y)
            for (int x = 0; x < pw; ++x) a[size_t(y + kPad) * cw + x + kPad] = (f[size_t(y + p->y0) * w + x + p->x0] & kSkin) != 0;
        for (int pass = 0; pass < 2 * kR; ++pass) {
            const uint8_t grow = pass < kR;
            t = a;
            for (int y = 1; y < ch - 1; ++y)
                for (int x = 1; x < cw - 1; ++x) {
                    const size_t i = size_t(y) * cw + x;
                    if (t[i] != grow && (t[i - 1] == grow || t[i + 1] == grow || t[i - cw] == grow || t[i + cw] == grow)) a[i] = grow;
                }
        }
        for (int y = 0; y < ph; ++y)
            for (int x = 0; x < pw; ++x) {
                uint8_t& v = f[size_t(y + p->y0) * w + x + p->x0];
                if (a[size_t(y + kPad) * cw + x + kPad] && !(v & kHairlike) && (v & kAny)) v |= kFinal;
            }
    }
    // Elf leg pieces: thigh bands too narrow for a seed, and the shaded rim of every band: what moves like the leg skin.
    if (elf)
        follow_ref(nhair, hair.size(), [](uint8_t v) { return (v & kFinal) != 0; },  // hair = hair ids then leg ids
                   [](uint8_t v) { return (v & kAny) && !(v & kFinal); }, [&](size_t at) { f[at] |= kFinal; });
    // The rim of the leg skin: compressed blocks blend the band's edge with the stocking beside it, so it fails the test
    // above and went with the Legs row (a skin outline). A pixel next to the skin goes with it when its colours in the
    // five files are nearer the skin's beside it than the clothing's beside it.
    if (elf) {
        std::map<size_t, std::array<uint8_t, 5 * 64>> cache;
        blocks_of(nhair, hair.size(), [&](int bx, int by, const uint8_t (&all)[5][64]) {
            auto& c = cache[size_t(by) * bw + bx];
            for (int k = 0; k < 5; ++k) std::memcpy(c.data() + k * 64, all[k], 64);
        });
        auto col = [&](int x, int y) -> const uint8_t* {
            auto it = cache.find(size_t(y / 4) * bw + x / 4);
            return it == cache.end() ? nullptr : it->second.data() + ((y % 4) * 4 + x % 4) * 4;
        };
        const int near = st.px(4), win = st.px(24), far = near + 1;
        std::vector<uint8_t> dist(size_t(w) * h, 255), leg(size_t(w) * h, 0);
        std::vector<int> cur, next;
        for (size_t k = nhair; k < hair.size(); ++k)
            if (const Piece* q = st.piece(hair[k]))
                for (int y = q->y0; y < q->y1; ++y)
                    for (int x = q->x0; x < q->x1; ++x) {
                        const size_t at = size_t(y) * w + x;
                        leg[at] = 1;
                        if ((f[at] & kFinal) && dist[at]) dist[at] = 0, cur.push_back(int(at));
                    }
        for (int d = 1; d <= far && !cur.empty(); ++d, cur.swap(next)) {
            next.clear();
            for (int at : cur)
                for (int o : {-1, 1, -w, w}) {
                    const int n = at + o;
                    if (n >= 0 && n < w * h && leg[size_t(n)] && dist[size_t(n)] == 255) dist[size_t(n)] = uint8_t(d), next.push_back(n);
                }
        }
        std::vector<size_t> take;
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < w; ++x) {
                const size_t at = size_t(y) * w + x;
                // At the piece's outline the rim also fades into the transparent border: darker, so compare hues there.
                bool edge = !(f[at] & kOpaque);
                for (int o : {-1, 1, -w, w})
                    edge = edge || (int(at) + o >= 0 && int(at) + o < w * h && !(f[size_t(int(at) + o)] & kOpaque));
                if (dist[at] == 0 || dist[at] > (edge ? 2 * near : near) || !(f[at] & kAny)) continue;
                const uint8_t* me = col(x, y);
                if (!me) continue;
                long sk[5][3] = {}, cl[5][3] = {};
                long ns = 0, nc = 0;
                for (int yy = std::max(0, y - win); yy <= std::min(h - 1, y + win); ++yy)
                    for (int xx = std::max(0, x - win); xx <= std::min(w - 1, x + win); ++xx) {
                        const size_t a2 = size_t(yy) * w + xx;
                        const bool s = dist[a2] == 0, c = leg[a2] && dist[a2] > far && (f[a2] & kOpaque);
                        if (!s && !c) continue;
                        const uint8_t* q = col(xx, yy);
                        if (!q) continue;
                        for (int k = 0; k < 5; ++k)
                            for (int ch = 0; ch < 3; ++ch) (s ? sk : cl)[k][ch] += q[k * 64 + ch];
                        ++(s ? ns : nc);
                    }
                if (!ns || !nc) continue;
                float ds = 0.f, dc = 0.f;
                for (int k = 0; k < 5; ++k) {
                    float ms = 1.f, mc = 1.f, mm = 1.f;
                    if (edge) {
                        ms = mc = mm = 0.f;
                        for (int ch = 0; ch < 3; ++ch)
                            ms += float(sk[k][ch]) / float(ns), mc += float(cl[k][ch]) / float(nc), mm += me[k * 64 + ch];
                        ms = 255.f / std::max(ms, 1.f), mc = 255.f / std::max(mc, 1.f), mm = 255.f / std::max(mm, 1.f);
                    }
                    for (int ch = 0; ch < 3; ++ch) {
                        const float v = me[k * 64 + ch] * mm;
                        ds += std::fabs(v - float(sk[k][ch]) / float(ns) * ms), dc += std::fabs(v - float(cl[k][ch]) / float(nc) * mc);
                    }
                }
                if (ds < dc) take.push_back(at);
            }
        for (size_t at : take) f[at] |= kFinal;
    }
    st.skin.assign(size_t(bw) * bh, 0);
    for (int by = 0; by < bh; ++by)
        for (int bx = 0; bx < bw; ++bx) {
            uint16_t m = 0;
            for (int i = 0; i < 16; ++i)
                if (f[size_t(by * 4 + i / 4) * w + bx * 4 + i % 4] & kFinal) m |= uint16_t(1u << i);
            st.skin[size_t(by) * bw + bx] = m;
        }
}

// Dwarf (PC build_dwarf_layers): flesh is dark brown in file 2 and pale in file 3, metal keeps its brightness between
// those two; the shoulder cloth is red in file 1 and green in file 4. Metal has to survive an erosion in a sizeable patch.
void build_dwarf_layers(ClassLook& st) {
    const int w = st.w(), h = st.h(), bw = w / 4, bh = h / 4;
    enum : uint8_t { kMetal = 1, kCloth = 2 };
    std::vector<uint8_t> f(size_t(w) * h), done(size_t(bw) * bh);
    const std::vector<int> all = ids_of((*st.row.elements)[5]);
    for (int id : all) {
        const Piece* p = st.piece(id);
        if (!p) continue;
        for (int by = p->y0 / 4; by < (p->y1 + 3) / 4 && by < bh; ++by)
            for (int bx = p->x0 / 4; bx < (p->x1 + 3) / 4 && bx < bw; ++bx) {
                const size_t b = size_t(by) * bw + bx;
                if (done[b]) continue;
                done[b] = 1;
                uint8_t q[5][64];
                for (int c = 0; c < 5; ++c) decode(st.src[c], b, q[c]);
                for (int i = 0; i < 16; ++i) {
                    const uint8_t *c0 = q[0] + i * 4, *c1 = q[1] + i * 4, *c2 = q[2] + i * 4, *c3 = q[3] + i * 4, *c4 = q[4] + i * 4;
                    if (!c0[3]) continue;
                    uint8_t v = 0;
                    if (c1[0] > c1[1] + 25 && c1[0] > c1[2] + 25 && c4[1] > c4[0] + 5) v = kCloth;
                    else {
                        const int v2 = std::max({c2[0], c2[1], c2[2]}), v3 = std::max({c3[0], c3[1], c3[2]});
                        const bool flesh = c3[0] > c3[2] && c2[0] > c2[2] && v3 >= 50 && v3 * 2 >= v2 * 3;
                        if (!flesh) v = kMetal;
                    }
                    f[size_t(by * 4 + i / 4) * w + bx * 4 + i % 4] = v;
                }
            }
    }
    std::vector<int> front, next;
    for (int i = 0; i < w * h; ++i)
        if (f[size_t(i)] == kCloth) front.push_back(i);
    for (int step = 0; step < st.px(24) && !front.empty(); ++step) {
        next.clear();
        for (int at : front)
            for (int d : {-1, 1, -w, w}) {
                const int n = at + d;
                if (n >= 0 && n < w * h && f[size_t(n)] == kMetal) f[size_t(n)] = kCloth, next.push_back(n);
            }
        front.swap(next);
    }
    {
        const std::vector<uint8_t> raw = f;
        std::vector<uint8_t> a(size_t(w) * h), b(size_t(w) * h);
        for (size_t i = 0; i < a.size(); ++i) a[i] = f[i] == kMetal;
        for (int pass = 0; pass < 2; ++pass) {  // 2 px also at 1024: DXT noise leaves wider crease blotches than on PC
            std::fill(b.begin(), b.end(), 0);
            for (int y = 1; y < h - 1; ++y)
                for (int x = 1; x < w - 1; ++x) {
                    const size_t i = size_t(y) * w + x;
                    b[i] = a[i] && a[i - 1] && a[i + 1] && a[i - w] && a[i + w];
                }
            a.swap(b);
        }
        std::vector<int> stack, patch, keep;
        const size_t min_patch = st.area(300);
        for (int i = 0; i < w * h; ++i) {
            if (a[size_t(i)] != 1) continue;
            patch.clear();
            stack.assign(1, i);
            a[size_t(i)] = 2;
            while (!stack.empty()) {
                const int at = stack.back();
                stack.pop_back();
                patch.push_back(at);
                for (int d : {-1, 1, -w, w}) {
                    const int n = at + d;
                    if (n >= 0 && n < w * h && a[size_t(n)] == 1) a[size_t(n)] = 2, stack.push_back(n);
                }
            }
            if (patch.size() >= min_patch) keep.insert(keep.end(), patch.begin(), patch.end());
        }
        std::fill(b.begin(), b.end(), 0);
        for (int at : keep) b[size_t(at)] = 1;
        for (int step = 0; step < st.px(6) && !keep.empty(); ++step) {
            next.clear();
            for (int at : keep)
                for (int d : {-1, 1, -w, w}) {
                    const int n = at + d;
                    if (n >= 0 && n < w * h && !b[size_t(n)] && raw[size_t(n)] == kMetal) b[size_t(n)] = 1, next.push_back(n);
                }
            keep.swap(next);
        }
        for (size_t i = 0; i < f.size(); ++i)
            if (f[i] == kMetal && !b[i]) f[i] = 0;
        for (int id : kDwarfHelmet) {
            const Piece* p = st.piece(id);
            if (!p) continue;
            for (int y = p->y0; y < p->y1; ++y)
                for (int x = p->x0; x < p->x1; ++x) f[size_t(y) * w + x] = raw[size_t(y) * w + x];
        }
    }
    for (int k = 0; k < 3; ++k) st.layers[k].assign(size_t(bw) * bh, 0);
    auto mark = [&](const Piece& p, uint8_t what, std::vector<uint16_t>& out) {
        for (int y = p.y0; y < p.y1; ++y)
            for (int x = p.x0; x < p.x1; ++x)
                if (f[size_t(y) * w + x] == what) out[size_t(y / 4) * bw + x / 4] |= uint16_t(1u << ((y & 3) * 4 + (x & 3)));
    };
    for (int id : all) {
        const Piece* p = st.piece(id);
        if (!p) continue;
        if (std::find(kDwarfHelmet.begin(), kDwarfHelmet.end(), id) != kDwarfHelmet.end()) {
            mark(*p, kMetal, st.layers[2]);
        } else {
            mark(*p, kMetal, st.layers[0]);
            mark(*p, kCloth, st.layers[1]);
        }
    }
}

// Wizard (PC build_wizard_layers): the belt is warm in file 0 and pale in file 1, where the robe is red. Gloves and book
// are pale in file 1. Boots are warm in file 0, where the trousers are white.
void build_wizard_layers(ClassLook& st) {
    const int w = st.w(), h = st.h(), bw = w / 4, bh = h / 4;
    enum : uint8_t { kBeltLike = 1, kPale = 2, kBootLike = 4 };
    std::vector<uint8_t> f(size_t(w) * h), done(size_t(bw) * bh);
    auto classify = [&](const Piece& p) {
        for (int by = p.y0 / 4; by < (p.y1 + 3) / 4 && by < bh; ++by)
            for (int bx = p.x0 / 4; bx < (p.x1 + 3) / 4 && bx < bw; ++bx) {
                const size_t b = size_t(by) * bw + bx;
                if (done[b]) continue;
                done[b] = 1;
                uint8_t q0[64], q1[64];
                decode(st.src[0], b, q0), decode(st.src[1], b, q1);
                for (int i = 0; i < 16; ++i) {
                    const uint8_t *c0 = q0 + i * 4, *c1 = q1 + i * 4;
                    if (!c0[3]) continue;
                    const float r0 = c0[0], r1 = c1[0];
                    const float s0 = (r0 - c0[2]) / std::max(r0, 1.f), s1 = (r1 - c1[2]) / std::max(r1, 1.f);
                    uint8_t v = 0;
                    if (s0 > 0.35f && s1 < 0.40f && r0 > 90) v |= kBeltLike;
                    if (s1 < 0.28f && r1 > 130) v |= kPale;
                    if (s0 > 0.30f) v |= kBootLike;
                    f[size_t(by * 4 + i / 4) * w + bx * 4 + i % 4] = v;
                }
            }
    };
    auto each = [&](int lo, int hi, auto fn) {
        for (int id = lo; id <= hi; ++id)
            if (const Piece* p = st.piece(id)) fn(*p);
    };
    each(1000, 1099, classify), each(1200, 1299, classify), each(1500, 1599, classify), each(2000, 2099, classify);
    for (int k = 0; k < 3; ++k) st.layers[k].assign(size_t(bw) * bh, 0);
    auto marker = [&](uint8_t what, std::vector<uint16_t>& out) {
        return [&, what](const Piece& p) {
            for (int y = p.y0; y < p.y1; ++y)
                for (int x = p.x0; x < p.x1; ++x)
                    if (f[size_t(y) * w + x] & what) out[size_t(y / 4) * bw + x / 4] |= uint16_t(1u << ((y & 3) * 4 + (x & 3)));
        };
    };
    each(1000, 1099, marker(kBeltLike, st.layers[0]));
    each(1200, 1299, marker(kPale, st.layers[1]));
    each(1500, 1599, marker(kPale, st.layers[1]));
    each(2000, 2099, marker(kBootLike, st.layers[2]));
}

// Amazon (PC build_amazon_layers): what she wears changes hue between the five files in ways her skin never does.
void build_amazon_layers(ClassLook& st) {
    const int w = st.w(), h = st.h(), bw = w / 4, bh = h / 4;
    enum : uint8_t { kSkin = 1, kBikini = 2, kBoots = 3, kTattoo = 4, kHairy = 5, kSolid = 6, kBand = 7, kBodyHair = 8 };
    std::vector<uint8_t> body(size_t(w) * h), head(size_t(w) * h), solid(size_t(w) * h), done(size_t(bw) * bh);
    std::vector<uint8_t> v0px(size_t(w) * h), v1px(size_t(w) * h), plate(size_t(w) * h);
    std::vector<int8_t> tint4(size_t(w) * h);  // b - r in file 4: gloves go blue-green there, boots stay neutral or warm
    auto warm = [](const uint8_t* p) { return p[0] > 28 && p[0] > 1.08f * p[1] && p[1] > 1.08f * p[2]; };
    auto classify = [&](const Piece& p) {
        for (int by = p.y0 / 4; by < (p.y1 + 3) / 4 && by < bh; ++by)
            for (int bx = p.x0 / 4; bx < (p.x1 + 3) / 4 && bx < bw; ++bx) {
                const size_t b = size_t(by) * bw + bx;
                if (done[b]) continue;
                done[b] = 1;
                uint8_t q[5][64];
                for (int c = 0; c < 5; ++c) decode(st.src[c], b, q[c]);
                for (int i = 0; i < 16; ++i) {
                    const uint8_t *c0 = q[0] + i * 4, *c1 = q[1] + i * 4, *c3 = q[3] + i * 4, *c4 = q[4] + i * 4;
                    if (!c0[3]) continue;
                    const size_t at = size_t(by * 4 + i / 4) * w + bx * 4 + i % 4;
                    const float r1 = c1[0], g1 = c1[1], b1 = c1[2], r0 = c0[0], g0 = c0[1], b0 = c0[2];
                    const bool cold1 = b1 >= r1 * 0.95f;
                    const bool black1 = std::max({r1, g1, b1}) < 70 && r1 - b1 < r1 * 0.45f;
                    const bool green4 = c4[1] >= c4[0] * 0.98f;
                    const bool purple3 = c3[2] > c3[1] * 1.25f;
                    const bool gold0 = g0 > r0 * 0.72f && b0 < g0 * 0.55f && r0 > 110;
                    const bool band = r1 - b1 < 0.30f * r1 && c4[0] - c4[2] < 0.30f * c4[0] && c3[0] - c3[2] > 0.45f * c3[0] && r1 > 90;
                    uint8_t v = kSkin;
                    if (band) v = kBand;
                    else if (cold1 || black1 || green4 || purple3 || gold0) v = (r0 > 2 * g0 && r0 > 60) ? kBikini : kBoots;
                    else if (b1 > 0.72f * std::max(g1, 1.f) && g0 < 0.70f * std::max(r0, 1.f)) v = kTattoo;
                    body[at] = v;
                    v0px[at] = uint8_t(std::max({r0, g0, b0})), v1px[at] = uint8_t(std::max({r1, g1, b1}));
                    const bool neutral1 = std::fabs(r1 - b1) < 0.3f * r1 + 1;
                    plate[at] = uint8_t((v1px[at] > 110 && neutral1) | (v1px[at] > 70 && neutral1) << 1);
                    tint4[at] = int8_t(std::clamp(int(c4[2]) - int(c4[0]), -127, 127));
                    bool face = true;
                    for (int c = 0; c < 5; ++c) face = face && warm(q[c] + i * 4);
                    head[at] = face ? kSkin : kHairy;
                    solid[at] = kSolid;
                }
            }
    };
    auto is_head = [](int id) { return id < 100; };
    const auto& el = *st.row.elements;
    const std::vector<int> hair_ids = ids_of(el[0]), feather_ids = ids_of(el[1]), skin_ids = ids_of(el[5]);
    for (const auto* list : {&hair_ids, &feather_ids, &skin_ids})
        for (int id : *list)
            if (const Piece* p = st.piece(id)) classify(*p);
    {
        std::vector<uint8_t> next;
        for (int step = 0; step < st.px(2); ++step) {
            next = body;
            for (int y = 1; y < h - 1; ++y)
                for (int x = 1; x < w - 1; ++x) {
                    const size_t at = size_t(y) * w + x;
                    if (body[at] && body[at] != kBand && (body[at - 1] == kBand || body[at + 1] == kBand || body[at - w] == kBand || body[at + w] == kBand)) next[at] = kBand;
                }
            body.swap(next);
        }
    }
    {
        std::vector<uint8_t> grown(body), next;
        for (int step = 0; step < st.px(2); ++step) {
            next = grown;
            for (int y = 1; y < h - 1; ++y)
                for (int x = 1; x < w - 1; ++x) {
                    const size_t at = size_t(y) * w + x;
                    if (grown[at] == kSkin && (grown[at - 1] == kTattoo || grown[at + 1] == kTattoo || grown[at - w] == kTattoo || grown[at + w] == kTattoo)) next[at] = kTattoo;
                }
            grown.swap(next);
        }
        for (int step = 0; step < st.px(2); ++step) {
            next = grown;
            for (int y = 1; y < h - 1; ++y)
                for (int x = 1; x < w - 1; ++x) {
                    const size_t at = size_t(y) * w + x;
                    if (grown[at] == kTattoo && body[at] != kTattoo && (grown[at - 1] == kSkin || grown[at + 1] == kSkin || grown[at - w] == kSkin || grown[at + w] == kSkin)) next[at] = kSkin;
                }
            grown.swap(next);
        }
        body.swap(grown);
    }
    {
        std::vector<uint8_t> in_body(size_t(w) * h);
        for (int id : skin_ids) {
            const Piece* p = st.piece(id);
            if (!p || is_head(id)) continue;
            for (int y = p->y0; y < p->y1; ++y) std::fill_n(&in_body[size_t(y) * w + p->x0], p->x1 - p->x0, uint8_t(1));
        }
        std::vector<uint8_t> seen(size_t(w) * h);
        std::vector<int> stack, patch;
        const int ring_r = st.px(2);
        const size_t n_hair = st.area(1500), n_boots = st.area(5500);
        auto outfit = [&](int at) { return in_body[size_t(at)] && (body[size_t(at)] == kBikini || body[size_t(at)] == kBoots); };
        for (int i = 0; i < w * h; ++i) {
            if (seen[size_t(i)] || !outfit(i)) continue;
            patch.clear();
            stack.assign(1, i);
            seen[size_t(i)] = 1;
            size_t red = 0, plates = 0, bright = 0;
            uint64_t sum0 = 0, sum1 = 0;
            int64_t tint = 0;
            bool ring = false;
            while (!stack.empty()) {
                const int at = stack.back();
                stack.pop_back();
                patch.push_back(at);
                red += body[size_t(at)] == kBikini, plates += plate[size_t(at)] & 1, bright += plate[size_t(at)] >> 1;
                tint += tint4[size_t(at)];
                sum0 += v0px[size_t(at)], sum1 += v1px[size_t(at)];
                const int ax = at % w, ay = at / w;
                for (int dy = -ring_r; dy <= ring_r && !ring; ++dy)
                    for (int dx = -ring_r; dx <= ring_r && !ring; ++dx) {
                        const int x = ax + dx, y = ay + dy;
                        ring = x >= 0 && x < w && y >= 0 && y < h && body[size_t(y) * w + x] == kBand;
                    }
                for (int d : {-1, 1, -w, w}) {
                    const int n = at + d;
                    if (n >= 0 && n < w * h && !seen[size_t(n)] && outfit(n)) seen[size_t(n)] = 1, stack.push_back(n);
                }
            }
            const size_t n = patch.size();
            uint8_t what = kBikini;
            if (!ring && red * 25 <= n) {
                if (n >= n_hair && sum0 > 140 * n && sum1 > 140 * n) what = kBodyHair;
                else if (n >= n_boots || (n >= n_hair && (plates * 100 > n * 3 || (bright * 500 >= n && (tint * 2 < int64_t(5 * n) || (tint * 2 < int64_t(9 * n) && sum0 < 45 * n)))))) what = kBoots;
            }
            for (int at : patch) body[size_t(at)] = what;
        }
    }
    for (int k = 0; k < 5; ++k) st.layers[k].assign(size_t(bw) * bh, 0);
    auto mark = [&](const Piece& p, const std::vector<uint8_t>& f, uint8_t what, std::vector<uint16_t>& out) {
        for (int y = p.y0; y < p.y1; ++y)
            for (int x = p.x0; x < p.x1; ++x)
                if (f[size_t(y) * w + x] == what) out[size_t(y / 4) * bw + x / 4] |= uint16_t(1u << ((y & 3) * 4 + (x & 3)));
    };
    for (int id : skin_ids) {
        const Piece* p = st.piece(id);
        if (!p) continue;
        if (is_head(id)) {
            mark(*p, head, kHairy, st.layers[3]);
            continue;
        }
        mark(*p, body, kBikini, st.layers[0]);
        mark(*p, body, kBoots, st.layers[1]);
        mark(*p, body, kBodyHair, st.layers[3]);
        mark(*p, body, kBand, st.layers[0]);
        mark(*p, body, kTattoo, st.layers[2]);
    }
    for (int id : hair_ids)
        if (const Piece* p = st.piece(id)) mark(*p, solid, kSolid, st.layers[3]);
    for (int id : feather_ids)
        if (const Piece* p = st.piece(id)) mark(*p, solid, kSolid, st.layers[4]);
}

}  // namespace

const char* class_name(int game_class) { return game_class >= 0 && game_class < 6 ? kClasses[game_class].name : "?"; }

uint32_t plan_key(const int8_t plan[kCustomElements]) {
    uint32_t k = 0;
    for (int e = 0; e < kCustomElements; ++e) k |= uint32_t(std::clamp(int(plan[e]), 0, 4)) << (3 * e);
    return k;
}

LookBuilder::LookBuilder(FileReader read) : read_(std::move(read)) {}
LookBuilder::~LookBuilder() = default;

std::string LookBuilder::load_class(int game_class) {
    if (game_class < 0 || game_class > 5) return "bad class";
    if (cls_[game_class]) return "";
    auto st = std::make_unique<ClassLook>();
    st->game_class = game_class;
    st->row = kClasses[game_class];
    const std::string bank_name = std::string("player/") + st->row.name + "00.mbs";
    std::vector<uint8_t> bank = read_(bank_name);
    if (bank.empty()) return "no " + bank_name;
    VitaMbs m;
    std::string why = vita_mbs_open(m, bank.data(), bank.size());
    std::vector<uint16_t> ids;
    if (why.empty()) why = vita_mbs_piece_ids(m, ids);
    if (!why.empty()) return why;
    why = load_colour(*st, read_, 0);
    if (!why.empty()) return why;
    const int W = st->w(), H = st->h();
    for (uint32_t i = 0; i < m.parts; ++i) {
        if (ids[i] == kNoPiece || m.part_child(i) != 0 || st->pieces.count(ids[i])) continue;
        const uint16_t vs = m.part_vset(i);
        float u0 = 1e9f, v0 = 1e9f, u1 = -1e9f, v1 = -1e9f;
        for (int v = 1; v <= 4; ++v) {
            const float u = m.vert(vs, v, 3), t = m.vert(vs, v, 4);
            u0 = std::min(u0, u), v0 = std::min(v0, t), u1 = std::max(u1, u), v1 = std::max(v1, t);
        }
        st->pieces[ids[i]] = {std::clamp(int(std::floor(u0)), 0, W), std::clamp(int(std::floor(v0)), 0, H),
                              std::clamp(int(std::ceil(u1)), 0, W), std::clamp(int(std::ceil(v1)), 0, H)};
    }
    cls_[game_class] = std::move(st);
    return "";
}

void LookBuilder::unload_class(int game_class) {
    if (game_class >= 0 && game_class < 6) cls_[game_class].reset();
}

bool LookBuilder::base_texture(int game_class, uint32_t& off, uint32_t& size) const {
    if (game_class < 0 || game_class > 5 || !cls_[game_class]) return false;
    off = cls_[game_class]->base_off, size = cls_[game_class]->base_size;
    return true;
}

std::string LookBuilder::build(int game_class, const int8_t plan[kCustomElements], BuiltLook& out) {
    if (game_class < 0 || game_class > 5 || !cls_[game_class]) return "class not loaded";
    ClassLook& st = *cls_[game_class];
    Atlas look = st.src[0];
    out.pieces = 0;
    bool any = false;
    for (int e = 0; e < kCustomElements; ++e) {
        const int c = plan[e];
        any |= c != 0;
        if (c <= 0 || c > 4) continue;
        if (!load_colour(st, read_, c).empty()) continue;
        if (!st.owners_built) build_owners(st);
        apply_blocks(st.owned[e], look, st.src[c]);
        for (int id : ids_of((*st.row.elements)[size_t(e)])) out.pieces += st.piece(id) != nullptr;
    }
    const int split = st.row.skin_split;
    if (split && any) {
        bool all = true;
        const int need = split == 5 ? 2 : 5;
        for (int c = 0; c < need; ++c) all = load_colour(st, read_, c).empty() && all;
        if (all && !st.masks_tried) {
            st.masks_tried = true;
            if (split == 5) build_wizard_layers(st);
            else if (split == 4) build_amazon_layers(st);
            else if (split == 3) build_dwarf_layers(st);
            else build_skin_blocks(st);
        }
        auto over = [&](const std::vector<uint16_t>& masks, int colour) {
            colour = std::clamp(colour, 0, 4);
            if (load_colour(st, read_, colour).empty()) apply_blocks(masks, look, st.src[colour]);
        };
        if (split == 5) over(st.layers[0], plan[3]), over(st.layers[1], plan[5]), over(st.layers[2], plan[4]);
        else if (split == 4)
            over(st.layers[0], plan[2]), over(st.layers[1], plan[3]), over(st.layers[2], plan[4]), over(st.layers[3], plan[0]),
                over(st.layers[4], plan[1]);
        else if (split == 3) over(st.layers[0], plan[3]), over(st.layers[1], plan[4]), over(st.layers[2], plan[1]);
        else over(st.skin, plan[5]);
    }
    out.swizzled.resize(look.data.size());
    swizzle_blocks(look.data.data(), out.swizzled.data(), uint32_t(look.w), uint32_t(look.h));
    return "";
}

}  // namespace customize
