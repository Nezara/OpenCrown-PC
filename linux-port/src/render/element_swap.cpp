#include "element_swap.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <deque>
#include <set>
#include <thread>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <vector>

#include "formats/cpk.h"
#include "render/bc7_codec.h"
#include "formats/ftx.h"
#include "formats/mbs.h"

namespace dcp::render {
namespace {

struct Range { int lo, hi; };
struct Element { const char* name; std::vector<Range> ids; };

// Piece-id ranges by element (from our own labelling passes; ids are the sprite's part ids). The
// first kCustomElements entries of a class are its Customize rows, in order.
const std::vector<Element> kFighter = {
    {"head", {{1100, 1135}, {1200, 1235}}},
    {"torso", {{0, 82}, {1000, 1051}}},
    {"shoulders", {{700, 914}}},
    {"arms", {{500, 633}, {2000, 2103}}},
    {"legs", {{100, 419}}},
    {"skin", {}},  // no bare skin of its own: the face shares its pieces with the hair (Head row)
    {"sword", {{3000, 3232}}},
    {"shield", {{4000, 4048}}},
};
const std::vector<Element> kElf = {
    {"hair", {{0, 125}}},
    {"cloak", {{1500, 1747}}},
    {"tunic", {{1000, 1115}, {500, 500}, {520, 520}, {529, 529}, {543, 543}, {557, 558}, {572, 572}, {590, 590}, {611, 612}, {625, 625}, {643, 643}, {651, 651}, {665, 667}, {680, 681}, {707, 707}, {719, 719}, {732, 732}, {745, 746}, {760, 761}, {785, 785}, {792, 792}, {865, 867}, {875, 875}, {889, 889}}},
    {"arms", {{502, 502}, {505, 507}, {509, 509}, {522, 522}, {546, 546}, {549, 549}, {561, 561}, {564, 564}, {574, 574}, {577, 577}, {585, 589}, {592, 592}, {598, 598}, {614, 614}, {617, 617}, {626, 627}, {636, 636}, {646, 646}, {654, 654}, {668, 668}, {671, 671}, {684, 684}, {687, 687}, {694, 696}, {712, 712}, {722, 722}, {735, 735}, {749, 749}, {752, 752}, {764, 764}, {775, 775}, {778, 778}, {788, 788}, {795, 795}, {798, 798}, {809, 810}, {815, 815}, {837, 837}, {847, 847}, {850, 850}, {878, 878}, {890, 892}, {900, 903}, {950, 950}, {952, 954}, {956, 956}, {958, 959}}},
    {"legs", {{508, 508}, {510, 519}, {523, 528}, {530, 533}, {536, 536}, {539, 542}, {550, 556}, {565, 567}, {569, 571}, {579, 584}, {600, 608}, {610, 610}, {618, 624}, {628, 633}, {637, 642}, {647, 649}, {658, 664}, {672, 677}, {679, 679}, {688, 689}, {691, 692}, {700, 705}, {713, 718}, {725, 731}, {738, 744}, {753, 759}, {767, 774}, {779, 784}, {790, 791}, {799, 805}, {816, 822}, {826, 832}, {838, 844}, {851, 856}, {860, 864}, {869, 874}, {880, 888}}},
    {"skin", {{501, 501}, {503, 504}, {521, 521}, {544, 545}, {547, 548}, {559, 560}, {573, 573}, {575, 576}, {591, 591}, {593, 593}, {596, 597}, {609, 609}, {613, 613}, {615, 615}, {635, 635}, {644, 645}, {655, 656}, {669, 670}, {682, 683}, {685, 686}, {706, 706}, {708, 709}, {711, 711}, {720, 721}, {723, 723}, {733, 734}, {736, 737}, {747, 748}, {750, 751}, {762, 763}, {765, 766}, {776, 777}, {786, 787}, {789, 789}, {793, 794}, {796, 797}, {811, 812}, {833, 836}, {845, 846}, {848, 849}, {857, 858}, {876, 877}}},
};

// Dwarf: everything he wears shares pieces with his skin. The Skin element copies whole pieces, then the masks of
// build_dwarf_layers put back armour (element 3), cloth (4) and the helmet around his face (1).
const std::vector<int> kDwarfHelmet = {2,5,6,11,12,15,16,23,31,35,38,42,52,56,58,60,62,66,67,72};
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

// Amazon: skin, tattoo, bikini and boots share pieces. Skin copies whole pieces, then build_amazon_layers puts back
// bikini (2), boots and gloves (3), tattoo (4), the hair around her face and the whole hair and feather pieces.
const std::vector<Element> kAmazon = {
    {"hair", {{10, 13}, {30, 31}, {51, 52}, {70, 71}, {90, 90}, {100, 359}}},
    {"feather", {{360, 373}}},
    {"bikini", {}},
    {"boots", {}},
    {"tattoo", {}},
    {"skin", {{0, 3}, {20, 22}, {41, 48}, {61, 62}, {81, 82}, {380, 380}, {400, 4999}}},
};

// Wizard: the Cape holds the hood. Belt, gloves and book, boots are masks over their pieces (build_wizard_layers).
const std::vector<Element> kWizard = {
    {"hair", {{0, 32}, {200, 299}}},
    {"cape", {{500, 599}}},
    {"robe", {{1000, 1099}, {1200, 1299}, {1500, 1599}, {2500, 2699}}},
    {"belt", {}},
    {"boots", {}},
    {"trousers", {{2000, 2099}}},
};

struct Piece { int texture; int x0, y0, x1, y1; };  // atlas pixel rect (exclusive)
struct Atlas { int w = 0, h = 0; std::vector<uint8_t> data; };
struct Diff { size_t off; uint8_t orig[16]; };      // a 16-byte block the tag changed (linear offset)

uint64_t hash(const uint8_t* p, size_t n) {
    uint64_t h = 0xcbf29ce484222325ull;
    const uint64_t* q = reinterpret_cast<const uint64_t*>(p);
    for (size_t i = 0; i < n / 8; ++i) h = (h ^ q[i]) * 0x100000001b3ull;
    return h ^ n;
}

struct ClassState {
    int game_class;
    const char* name;
    const std::vector<Element>* elements;
    bool tried = false, ok = false;                        // class data loaded (sprite pieces + tagged hashes)
    std::map<int, Piece> pieces;                           // part id -> rect
    std::map<int, std::pair<int, int>> sizes;              // child -> (w, h)
    std::map<uint64_t, int> tagged;                        // hash of a tagged colour-00 atlas -> child
    std::map<int, std::vector<Diff>> tag_diffs;            // child -> blocks to restore
    struct TagAt { int w, h; size_t off; };                // where the tag lands in a linear atlas (the tiling decides)
    std::vector<TagAt> tag_at;
    std::map<std::pair<int, int>, Atlas> sources;          // (colour, child) -> linear BC7
    std::map<int, bool> colour_tried;
    int8_t plan[kCustomElements] = {};                     // edit-screen preview plan (g.look_mu, not mu)
    int skin_split = 0;                                    // skin shares pieces with other elements, mixed per pixel: 1 Elf, 2 Sorceress, 3 Dwarf, 4 Amazon, 5 Wizard
    std::map<int, std::vector<uint16_t>> layers[5];        // child -> blocks. Dwarf: armour, cloth, helmet. Amazon: bikini, boots, tattoo, hair, feather
    std::map<int, std::vector<uint16_t>> skin_blocks;      // child -> per 4x4 block, a bit for each skin pixel
    std::map<int, bool> skin_tried;
    std::map<int, std::vector<std::vector<uint16_t>>> owned;  // child -> per element, per 4x4 block, the pixels of its pieces
    std::atomic<bool> ready{false};                        // = ok, readable without mu (tag_at / tagged / tag_diffs / sizes are fixed once set)
    std::mutex mu;                                         // the class data above; held by a worker for a whole build
};

// One finished look: every tagged atlas of the class, linear BC7, built from colour 00 + the plan. The atlases never
// change once built, so the cache hands out a pointer and the copy into a texture happens outside the lock.
using Atlases = std::map<int, std::vector<uint8_t>>;  // child -> data
struct Look {
    std::shared_ptr<const Atlases> atlases;
    uint64_t used = 0;
};
using Job = std::pair<int, uint32_t>;  // class, plan key
constexpr size_t kMaxLooks = 6;     // LRU cap (a Fighter look is ~3 atlases, up to 16 MiB each)
constexpr size_t kMaxPreviews = 2;  // edit-screen preview looks (the newest one stands in while the next builds)

struct State {
    std::mutex mu;      // init + the DCP_ELEMENT_SWAP dev data
    std::mutex cpk_mu;  // one file handle: reads from both workers take turns per file
    std::string app0;
    std::unique_ptr<formats::CpkArchive> cpk;
    ClassState cls[6] = {{0, "Fighter", &kFighter}, {4, "Sorceress", &kSorceress, false, false, {}, {}, {}, {}, {}, {}, {}, {}, 2},
                         {3, "Dwarf", &kDwarf, false, false, {}, {}, {}, {}, {}, {}, {}, {}, 3}, {2, "Elf", &kElf, false, false, {}, {}, {}, {}, {}, {}, {}, {}, 1},
                         {1, "Amazon", &kAmazon, false, false, {}, {}, {}, {}, {}, {}, {}, {}, 4},
                         {5, "Wizard", &kWizard, false, false, {}, {}, {}, {}, {}, {}, {}, {}, 5}};
    std::atomic<uint64_t> gen{1};
    // Looks. look_mu guards everything below and the classes' preview plans; it is only ever held for lookups and
    // pointer swaps (the render and game threads take it), never across a build (a build holds its class's mu).
    std::mutex look_mu;
    std::condition_variable look_cv;     // look worker: players' looks (element_swap_prepare)
    std::deque<Job> queue;
    std::set<Job> queued, built;
    std::set<Job> missed;                // uploaded as stock (not in the cache): bump the generation when built
    std::map<Job, Look> looks;
    std::condition_variable preview_cv;  // preview worker: the edit-screen look, latest plan per class wins
    std::map<int, uint32_t> preview_req;
    std::map<Job, Look> pviews;
    std::map<int, std::chrono::steady_clock::time_point> plan_t;  // class -> last preview plan change (for the log)
    Job test_job{-1, 0};                                          // dev DCP_LOOK_TEST_QUEUE (gets DCP_LOOK_HOLD_MS)
    uint64_t clock = 0;
    bool worker = false, preview_worker = false;
    // dev plan (DCP_ELEMENT_SWAP, Fighter) for the real colour atlases
    bool env_on = false;
    std::map<uint64_t, std::pair<int, int>> by_hash;         // linear-data hash -> (colour, child)
    std::vector<std::pair<int, std::vector<int>>> env_plan;  // (source colour, piece ids)
} g;

// A lock taken on the render or game thread: logs any wait over 5 ms (neither may ever wait on a build).
std::unique_lock<std::mutex> timed_lock(std::mutex& m, const char* thread, const char* where) {
    auto t0 = std::chrono::steady_clock::now();
    std::unique_lock<std::mutex> lk(m);
    const double w = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    if (w > 5) std::fprintf(stderr, "element_swap: %s waited %.0f ms for a lock (%s)\n", thread, w, where);
    return lk;
}

ClassState* class_state(int game_class) {
    for (auto& c : g.cls)
        if (c.game_class == game_class) return &c;
    return nullptr;
}

std::vector<int> ids_of(const Element& el) {
    std::vector<int> ids;
    for (auto r : el.ids)
        for (int i = r.lo; i <= r.hi; ++i) ids.push_back(i);
    return ids;
}

formats::CpkArchive& cpk() {
    if (!g.cpk) g.cpk = std::make_unique<formats::CpkArchive>(std::filesystem::path(g.app0) / "DRACRO.CPK");
    return *g.cpk;
}

std::vector<uint8_t> read_file(const std::string& name) {
    std::lock_guard<std::mutex> lk(g.cpk_mu);
    const formats::CpkEntry* e = cpk().find(name);
    if (!e) throw std::runtime_error("no " + name);
    return cpk().read(*e);
}

std::string ftx_name(const ClassState& st, int colour) {
    char name[64];
    std::snprintf(name, sizeof name, "player/%s%02d.ftx", st.name, colour);
    return name;
}

// Sprite pieces, atlas sizes and the tagged colour-00 hashes. st.mu held. Throws on bad data.
void load_class(ClassState& st) {
    auto mb = read_file(std::string("player/") + st.name + "00.mbs");
    formats::Mbs m = formats::parse_mbs(mb);
    auto f00 = read_file(ftx_name(st, 0));
    std::vector<uint8_t> tagged_file = f00;
    for (const auto& t : formats::parse_ftx(tagged_file))  // tag exactly as hle/custom_colours does in game memory
        if (t.pixels.size() >= 16) std::memcpy(const_cast<uint8_t*>(t.pixels.data()), kCustomTag, 16);
    auto plain = formats::parse_ftx(f00), tagged = formats::parse_ftx(tagged_file);
    for (size_t i = 0; i < plain.size() && i < tagged.size(); ++i) {
        const auto& t = plain[i];
        if (t.index != 0) continue;
        auto lin = formats::ftx_detile(t), tl = formats::ftx_detile(tagged[i]);
        if (lin.size() != tl.size() || tl.size() < 16) continue;
        int child = int(t.chunk);
        auto& d = st.tag_diffs[child];
        size_t at = SIZE_MAX;
        for (size_t off = 0; off + 16 <= lin.size(); off += 16)
            if (std::memcmp(lin.data() + off, tl.data() + off, 16)) {
                Diff x{off, {}};
                std::memcpy(x.orig, lin.data() + off, 16);
                d.push_back(x);
                if (std::memcmp(tl.data() + off, kCustomTag, 16) == 0) at = off;
            }
        if (at == SIZE_MAX) {
            std::fprintf(stderr, "element_swap: %s child %d: tag not found after detiling; skipped\n", st.name, child);
            continue;
        }
        st.tagged[hash(tl.data(), tl.size())] = child;
        st.tag_at.push_back({int(t.tex.width()), int(t.tex.height()), at});
        std::fprintf(stderr, "element_swap: %s child %d %ux%u tile %u: tag at linear 0x%zx\n", st.name, child,
                     t.tex.width(), t.tex.height(), t.tex.tile_index(), at);
        st.sizes[child] = {int(t.tex.width()), int(t.tex.height())};
    }
    for (const auto& p : m.parts) {
        if (p.untextured() || st.pieces.count(p.id) || p.uv >= m.uvs.size()) continue;
        auto sz = st.sizes.find(p.texture);
        if (sz == st.sizes.end()) continue;
        float u0 = 1e9f, v0 = 1e9f, u1 = -1e9f, v1 = -1e9f;
        for (int k = 1; k <= 4; ++k) {
            u0 = std::min(u0, m.uvs[p.uv].v[k][0]), v0 = std::min(v0, m.uvs[p.uv].v[k][1]);
            u1 = std::max(u1, m.uvs[p.uv].v[k][0]), v1 = std::max(v1, m.uvs[p.uv].v[k][1]);
        }
        int W = sz->second.first, H = sz->second.second;
        st.pieces[p.id] = {p.texture, std::clamp(int(std::floor(u0 * W)), 0, W), std::clamp(int(std::floor(v0 * H)), 0, H),
                          std::clamp(int(std::ceil(u1 * W)), 0, W), std::clamp(int(std::ceil(v1 * H)), 0, H)};
    }
}

bool ensure_class(ClassState& st) {
    if (st.tried) return st.ok;
    st.tried = true;
    auto t0 = std::chrono::steady_clock::now();
    try {
        load_class(st);
        st.ok = !st.tagged.empty();
        st.ready.store(st.ok);
        if (st.ok) ++g.gen;  // re-upload what came up before the tables (element_swap_apply blanked its tag block)
    } catch (const std::exception& ex) {
        std::fprintf(stderr, "element_swap: Customize disabled: %s\n", ex.what());
        st.ok = false;
    }
    double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    std::fprintf(stderr, "element_swap: %s Customize data %s in %.0f ms (%zu tagged atlases, %zu pieces)\n", st.name,
                 st.ok ? "ready" : "NOT ready", ms, st.tagged.size(), st.pieces.size());
    return st.ok;
}

// Linear atlases of one colour file (all children). st.mu held.
void ensure_colour(ClassState& st, int c) {
    if (st.colour_tried[c]) return;
    st.colour_tried[c] = true;
    try {
        auto t0 = std::chrono::steady_clock::now();
        auto f = read_file(ftx_name(st, c));
        const double read_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        for (const auto& t : formats::parse_ftx(f)) {
            if (t.index != 0) continue;
            Atlas a{int(t.tex.width()), int(t.tex.height()), formats::ftx_detile(t)};
            st.sources[{c, int(t.chunk)}] = std::move(a);
        }
        std::fprintf(stderr, "element_swap: %s colour %02d loaded: read %.0f ms, parse + detile %.0f ms\n", st.name, c, read_ms,
                     std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count() - read_ms);
    } catch (const std::exception& ex) {
        std::fprintf(stderr, "element_swap: colour %02d not loaded: %s\n", c, ex.what());
    }
}

size_t copy_pieces(ClassState& st, uint8_t* data, size_t size, int width, int height, int child, const Atlas& src,
                   const std::vector<int>& ids) {
    if (src.w != width || src.h != height || src.data.size() != size) return 0;
    const size_t row = size_t(width / 4) * 16;  // BC7: 16 bytes per 4x4 block
    size_t copied = 0;
    for (int id : ids) {
        auto pc = st.pieces.find(id);
        if (pc == st.pieces.end() || pc->second.texture != child) continue;
        const Piece& p = pc->second;
        int bx0 = p.x0 / 4, by0 = p.y0 / 4, bx1 = (p.x1 + 3) / 4, by1 = (p.y1 + 3) / 4;
        for (int by = by0; by < by1; ++by) {
            size_t off = size_t(by) * row + size_t(bx0) * 16, n = size_t(bx1 - bx0) * 16;
            if (off + n > size) break;
            std::memcpy(data + off, src.data.data() + off, n);
        }
        ++copied;
    }
    return copied;
}

// Skin shares sprite pieces with hair and clothes; the colour files together tell the skin pixels apart. Found from the
// player's own files, nothing stored. Elf: file 1 has orange-brown skin and near-white hair, file 2 pale neutral skin.
// Sorceress: skin is warm in all five files and moves little between them, what she wears does not.
void build_skin_blocks(ClassState& st, int child) {
    if (st.skin_tried[child]) return;
    st.skin_tried[child] = true;
    const Atlas* src[5] = {};
    for (int c = 0; c < 5; ++c) {
        ensure_colour(st, c);
        auto it = st.sources.find({c, child});
        if (it == st.sources.end()) return;
        src[c] = &it->second;
        if (it->second.w != src[0]->w || it->second.h != src[0]->h || it->second.data.size() != src[0]->data.size()) return;
    }
    const Atlas& c1 = *src[1];
    const Atlas& c2 = *src[2];
    const bool elf = st.skin_split == 1;
    auto t0 = std::chrono::steady_clock::now();
    const int w = c1.w, h = c1.h, bw = w / 4, bh = h / 4;
    enum : uint8_t { kLoose = 1, kStrict = 2, kOrange = 4, kHairlike = 8, kOpaque = 16, kAny = 32, kSkin = 64, kFinal = 128 };
    std::vector<uint8_t> f(size_t(w) * h), done(size_t(bw) * bh), dim(size_t(w) * h);
    std::vector<int> hair = ids_of((*st.elements)[0]), legs = ids_of((*st.elements)[4]);
    const size_t nhair = hair.size();
    hair.insert(hair.end(), legs.begin(), legs.end());
    if (!elf) {
        auto top = ids_of((*st.elements)[2]);
        hair.insert(hair.end(), top.begin(), top.end());
    }
    for (int id : hair) {
        auto pc = st.pieces.find(id);
        if (pc == st.pieces.end() || pc->second.texture != child) continue;
        const Piece& p = pc->second;
        for (int by = p.y0 / 4; by < (p.y1 + 3) / 4 && by < bh; ++by)
            for (int bx = p.x0 / 4; bx < (p.x1 + 3) / 4 && bx < bw; ++bx) {
                const size_t b = size_t(by) * bw + bx;
                if (done[b]) continue;
                done[b] = 1;
                uint8_t p1[64], p2[64];
                if (!bc7_decode_block(c1.data.data() + b * 16, p1) || !bc7_decode_block(c2.data.data() + b * 16, p2)) continue;
                if (!elf) {
                    uint8_t all[5][64];
                    bool good = true;
                    for (int c = 0; c < 5; ++c) good = good && bc7_decode_block(src[c]->data.data() + b * 16, all[c]);
                    if (!good) continue;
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
                        if (v && warm) {
                            if ((minsat > 0.28f && lo[0] > 60 && spread < 170) || (lo[0] > 190 && minsat > 0.08f && spread < 80)) v |= kLoose;
                            if (minsat > 0.33f && lo[0] > 105 && spread < 130) v |= kStrict;
                        }
                        f[size_t(by * 4 + i / 4) * w + bx * 4 + i % 4] = v;
                    }
                    continue;
                }
                for (int i = 0; i < 16; ++i) {
                    const int r1 = p1[i * 4], g1 = p1[i * 4 + 1], b1 = p1[i * 4 + 2], al = p1[i * 4 + 3];
                    const int r2 = p2[i * 4], g2 = p2[i * 4 + 1], b2 = p2[i * 4 + 2];
                    uint8_t v = 0;
                    const bool orange = float(r1 - b1) > 0.42f * float(r1);
                    if (orange) v |= kOrange;
                    if (float(r1 - b1) < 0.25f * float(r1) && r1 > 110) v |= kHairlike;
                    if (al > 128) v |= kOpaque;
                    if (al > 0) v |= kAny;
                    if (al > 0 && r1 >= g1 && g1 >= b1 && orange && r1 > 50 &&
                        std::max({r2, g2, b2}) - std::min({r2, g2, b2}) < 40) {
                        if (r2 > 90) v |= kLoose;
                        if (r2 > 160) v |= kStrict;
                        if (r2 > 40) dim[size_t(by * 4 + i / 4) * w + bx * 4 + i % 4] = 1;
                    }
                    f[size_t(by * 4 + i / 4) * w + bx * 4 + i % 4] = v;
                }
            }
    }
    // Skin = what grows from the middle of the confident areas (boot trim passes the colour test but never connects to any).
    std::vector<int> stack;
    for (int y = 3; y < h - 3; ++y)
        for (int x = 3; x < w - 3; ++x) {
            if (!(f[size_t(y) * w + x] & kStrict)) continue;
            bool seed = true;
            for (int dy = -3; dy <= 3 && seed; ++dy)
                for (int dx = -3 + std::abs(dy); dx <= 3 - std::abs(dy); ++dx)
                    if (!(f[size_t(y + dy) * w + x + dx] & kStrict)) { seed = false; break; }
            if (seed) f[size_t(y) * w + x] |= kSkin, stack.push_back(y * w + x);
        }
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
        for (size_t n = 0; n < nhair; ++n) {
            auto pc = st.pieces.find(hair[n]);
            if (pc == st.pieces.end() || pc->second.texture != child) continue;
            const Piece& p = pc->second;
            for (int y = std::max(p.y0, 0); y < std::min(p.y1, h); ++y)
                for (int x = std::max(p.x0, 0); x < std::min(p.x1, w); ++x) head[size_t(y) * w + x] = 1;
        }
        for (size_t at = 0; at < head.size(); ++at)
            if (head[at] && (f[at] & (kSkin | kLoose))) depth[at] = 0, cur.push_back(int(at));
        const int reach = 4 * std::max(1, w / 1024);
        for (int d = 1; d <= reach && !cur.empty(); ++d, cur.swap(next)) {
            next.clear();
            for (int at : cur)
                for (int o : {-1, 1, -w, w}) {
                    const int n = at + o;
                    if (n < 0 || n >= w * h || !head[size_t(n)] || !dim[size_t(n)] || depth[size_t(n)] != 255) continue;
                    depth[size_t(n)] = uint8_t(d), f[size_t(n)] |= kLoose, next.push_back(n);
                }
        }
    }
    // Head pieces: all-skin pieces (neck, ear) whole; in the face, eyes and lines inside the skin go with it, the hair does not.
    std::vector<uint8_t> a, t;
    for (size_t n = 0; n < hair.size(); ++n) {
        auto pc = st.pieces.find(hair[n]);
        if (pc == st.pieces.end() || pc->second.texture != child) continue;
        const Piece& p = pc->second;
        const int pw = p.x1 - p.x0, ph = p.y1 - p.y0;
        long opaque = 0, orange = 0, skin = 0;
        for (int y = p.y0; y < p.y1; ++y)
            for (int x = p.x0; x < p.x1; ++x) {
                const uint8_t v = f[size_t(y) * w + x];
                opaque += (v & kOpaque) != 0, orange += (v & kOpaque) && (v & kOrange), skin += (v & kSkin) != 0;
            }
        const bool head = elf && n < nhair;
        if (head && opaque && float(orange) > 0.85f * float(opaque)) {
            for (int y = p.y0; y < p.y1; ++y)
                for (int x = p.x0; x < p.x1; ++x)
                    if (f[size_t(y) * w + x] & kAny) f[size_t(y) * w + x] |= kFinal;
            continue;
        }
        if (head)  // the far ear: hair cuts it off from the face, too dark in file 2 for a seed
            for (int y = p.y0; y < p.y1; ++y)
                for (int x = p.x0; x < p.x1; ++x) {
                    uint8_t& v = f[size_t(y) * w + x];
                    if ((v & kLoose) && !(v & kSkin)) v |= kSkin, ++skin;
                }
        if (!skin) continue;
        for (int y = p.y0; y < p.y1; ++y)
            for (int x = p.x0; x < p.x1; ++x)
                if (f[size_t(y) * w + x] & kSkin) f[size_t(y) * w + x] |= kFinal;
        if (elf && !head) continue;
        const int kR = elf ? 12 : 2, kPad = kR + 2;  // Sorceress: only thin highlight lines inside the skin
        const int cw = pw + 2 * kPad, ch = ph + 2 * kPad;
        a.assign(size_t(cw) * ch, 0);
        for (int y = 0; y < ph; ++y)
            for (int x = 0; x < pw; ++x) a[size_t(y + kPad) * cw + x + kPad] = (f[size_t(y + p.y0) * w + x + p.x0] & kSkin) != 0;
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
                uint8_t& v = f[size_t(y + p.y0) * w + x + p.x0];
                if (a[size_t(y + kPad) * cw + x + kPad] && !(v & kHairlike) && (v & kAny)) v |= kFinal;
            }
    }
    // Elf leg pieces: thigh bands too narrow for a seed, and the shaded rim of every band. Skin = colours in the five
    // files that are the leg skin's, shaded: log ratio to the mean leg skin per file, spread over the files < 0.17
    // (skin 0.03-0.15, cloth / trim / boots 0.25+).
    if (elf) {
        std::vector<uint8_t> seen(size_t(bw) * bh);
        auto leg_blocks = [&](auto&& fn) {
            std::fill(seen.begin(), seen.end(), uint8_t(0));
            for (size_t k = nhair; k < hair.size(); ++k) {  // hair = hair ids then leg ids
                auto pc = st.pieces.find(hair[k]);
                if (pc == st.pieces.end() || pc->second.texture != child) continue;
                const Piece& p = pc->second;
                for (int by = p.y0 / 4; by < (p.y1 + 3) / 4 && by < bh; ++by)
                    for (int bx = p.x0 / 4; bx < (p.x1 + 3) / 4 && bx < bw; ++bx) {
                        const size_t b = size_t(by) * bw + bx;
                        if (seen[b]) continue;
                        seen[b] = 1;
                        uint8_t all[5][64];
                        bool good = true;
                        for (int c = 0; c < 5; ++c) good = good && bc7_decode_block(src[c]->data.data() + b * 16, all[c]);
                        if (good) fn(bx, by, all);
                    }
            }
        };
        double ref[5][3] = {};
        long nref = 0;
        leg_blocks([&](int bx, int by, const uint8_t (&all)[5][64]) {
            for (int i = 0; i < 16; ++i) {
                if (!(f[size_t(by * 4 + i / 4) * w + bx * 4 + i % 4] & kFinal)) continue;
                for (int c = 0; c < 5; ++c)
                    for (int k = 0; k < 3; ++k) ref[c][k] += all[c][i * 4 + k];
                ++nref;
            }
        });
        if (nref >= 64) {
            float lr[5][3];
            for (int c = 0; c < 5; ++c)
                for (int k = 0; k < 3; ++k) lr[c][k] = std::log(float(ref[c][k] / double(nref)) + 8.f);
            leg_blocks([&](int bx, int by, const uint8_t (&all)[5][64]) {
                for (int i = 0; i < 16; ++i) {
                    uint8_t& v = f[size_t(by * 4 + i / 4) * w + bx * 4 + i % 4];
                    if (!(v & kAny) || (v & kFinal)) continue;
                    float spread = 0.f;
                    for (int k = 0; k < 3; ++k) {
                        float d[5], mean = 0.f, var = 0.f;
                        for (int c = 0; c < 5; ++c) d[c] = std::log(float(all[c][i * 4 + k]) + 8.f) - lr[c][k], mean += d[c];
                        mean /= 5.f;
                        for (int c = 0; c < 5; ++c) var += (d[c] - mean) * (d[c] - mean);
                        spread += std::sqrt(var / 5.f);
                    }
                    if (spread < 3.f * 0.17f) v |= kFinal;
                }
            });
        }
        // The rim of the leg skin: block compression blends the band's edge with the stocking beside it, so it fails the
        // test above and went with the Legs row (a skin outline). A pixel next to the skin goes with it when its colours
        // in the five files are nearer the skin's beside it than the clothing's beside it.
        std::map<size_t, std::array<uint8_t, 5 * 64>> cache;
        leg_blocks([&](int bx, int by, const uint8_t (&all)[5][64]) {
            auto& c = cache[size_t(by) * bw + bx];
            for (int k = 0; k < 5; ++k) std::memcpy(c.data() + k * 64, all[k], 64);
        });
        auto col = [&](int x, int y) -> const uint8_t* {
            auto it = cache.find(size_t(y / 4) * bw + x / 4);
            return it == cache.end() ? nullptr : it->second.data() + ((y % 4) * 4 + x % 4) * 4;
        };
        const int unit = std::max(1, w / 1024), near = unit, win = 6 * unit, far = near + 1;
        std::vector<uint8_t> dist(size_t(w) * h, 255), leg(size_t(w) * h, 0);
        std::vector<int> cur, next;
        for (size_t k = nhair; k < hair.size(); ++k) {
            auto pc = st.pieces.find(hair[k]);
            if (pc == st.pieces.end() || pc->second.texture != child) continue;
            const Piece& q = pc->second;
            for (int y = std::max(q.y0, 0); y < std::min(q.y1, h); ++y)
                for (int x = std::max(q.x0, 0); x < std::min(q.x1, w); ++x) {
                    const size_t at = size_t(y) * w + x;
                    leg[at] = 1;
                    if ((f[at] & kFinal) && dist[at]) dist[at] = 0, cur.push_back(int(at));
                }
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
                for (int yy = std::max(0, y - win); yy <= std::min(h - 1, y + win); yy += unit)
                    for (int xx = std::max(0, x - win); xx <= std::min(w - 1, x + win); xx += unit) {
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
    auto& out = st.skin_blocks[child];
    out.assign(size_t(bw) * bh, 0);
    size_t mixed = 0, whole = 0;
    for (int by = 0; by < bh; ++by)
        for (int bx = 0; bx < bw; ++bx) {
            uint16_t m = 0;
            for (int i = 0; i < 16; ++i)
                if (f[size_t(by * 4 + i / 4) * w + bx * 4 + i % 4] & kFinal) m |= uint16_t(1u << i);
            out[size_t(by) * bw + bx] = m;
            if (m == 0xffff) ++whole;
            else if (m) ++mixed;
        }
    std::fprintf(stderr, "element_swap: %s skin split: %zu whole blocks, %zu mixed, %.0f ms\n", st.name, whole, mixed,
                 std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
}

// Dwarf: flesh is painted dark brown in file 2 and pale in file 3 (warm, much brighter in 3), metal keeps its brightness
// between those two; the shoulder cloth is red in file 1 and green in file 4. Creases in the flesh also pass as metal, so
// metal has to survive an erosion in a sizeable patch.
void build_dwarf_layers(ClassState& st, int child) {
    if (st.skin_tried[child]) return;
    st.skin_tried[child] = true;
    const Atlas* src[5] = {};
    for (int c = 0; c < 5; ++c) {
        ensure_colour(st, c);
        auto it = st.sources.find({c, child});
        if (it == st.sources.end()) return;
        src[c] = &it->second;
        if (it->second.w != src[0]->w || it->second.h != src[0]->h || it->second.data.size() != src[0]->data.size()) return;
    }
    auto t0 = std::chrono::steady_clock::now();
    const int w = src[0]->w, h = src[0]->h, bw = w / 4, bh = h / 4;
    enum : uint8_t { kMetal = 1, kCloth = 2 };
    std::vector<uint8_t> f(size_t(w) * h), done(size_t(bw) * bh);
    std::vector<int> helmet = kDwarfHelmet;
    std::vector<int> all = ids_of((*st.elements)[5]);
    for (int id : all) {
        auto pc = st.pieces.find(id);
        if (pc == st.pieces.end() || pc->second.texture != child) continue;
        const Piece& p = pc->second;
        for (int by = p.y0 / 4; by < (p.y1 + 3) / 4 && by < bh; ++by)
            for (int bx = p.x0 / 4; bx < (p.x1 + 3) / 4 && bx < bw; ++bx) {
                const size_t b = size_t(by) * bw + bx;
                if (done[b]) continue;
                done[b] = 1;
                uint8_t q[5][64];
                bool good = true;
                for (int c = 0; c < 5; ++c) good = good && bc7_decode_block(src[c]->data.data() + b * 16, q[c]);
                if (!good) continue;
                for (int i = 0; i < 16; ++i) {
                    const uint8_t* c0 = q[0] + i * 4;
                    const uint8_t* c1 = q[1] + i * 4;
                    const uint8_t* c2 = q[2] + i * 4;
                    const uint8_t* c3 = q[3] + i * 4;
                    const uint8_t* c4 = q[4] + i * 4;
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
    // The cloth's shadows pass as armour: the cloth takes the armour-looking pixels it touches, not far.
    std::vector<int> front, next;
    for (int i = 0; i < w * h; ++i)
        if (f[size_t(i)] == kCloth) front.push_back(i);
    for (int step = 0; step < 24 && !front.empty(); ++step) {
        next.clear();
        for (int at : front)
            for (int d : {-1, 1, -w, w}) {
                const int n = at + d;
                if (n >= 0 && n < w * h && f[size_t(n)] == kMetal) f[size_t(n)] = kCloth, next.push_back(n);
            }
        front.swap(next);
    }
    // Metal = what is left of a 2 px erosion in patches of at least 300 px, grown back 6 px inside the raw mask (rims).
    // Helmet pieces keep the raw mask: they are small and hold no flesh creases.
    {
        const std::vector<uint8_t> raw = f;
        std::vector<uint8_t> a(size_t(w) * h), b(size_t(w) * h);
        for (size_t i = 0; i < a.size(); ++i) a[i] = f[i] == kMetal;
        for (int pass = 0; pass < 2; ++pass) {
            std::fill(b.begin(), b.end(), 0);
            for (int y = 1; y < h - 1; ++y)
                for (int x = 1; x < w - 1; ++x) {
                    const size_t i = size_t(y) * w + x;
                    b[i] = a[i] && a[i - 1] && a[i + 1] && a[i - w] && a[i + w];
                }
            a.swap(b);
        }
        std::vector<int> stack, patch, keep;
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
            if (patch.size() >= 300) keep.insert(keep.end(), patch.begin(), patch.end());
        }
        std::fill(b.begin(), b.end(), 0);
        for (int at : keep) b[size_t(at)] = 1;
        for (int step = 0; step < 6 && !keep.empty(); ++step) {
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
        for (int id : helmet) {
            auto pc = st.pieces.find(id);
            if (pc == st.pieces.end() || pc->second.texture != child) continue;
            for (int y = pc->second.y0; y < pc->second.y1; ++y)
                for (int x = pc->second.x0; x < pc->second.x1; ++x) f[size_t(y) * w + x] = raw[size_t(y) * w + x];
        }
    }
    for (int k = 0; k < 3; ++k) st.layers[k][child].assign(size_t(bw) * bh, 0);
    auto mark = [&](const Piece& p, uint8_t what, std::vector<uint16_t>& out) {
        for (int y = p.y0; y < p.y1; ++y)
            for (int x = p.x0; x < p.x1; ++x)
                if (f[size_t(y) * w + x] == what) out[size_t(y / 4) * bw + x / 4] |= uint16_t(1u << ((y & 3) * 4 + (x & 3)));
    };
    for (int id : all) {
        auto pc = st.pieces.find(id);
        if (pc == st.pieces.end() || pc->second.texture != child) continue;
        if (std::find(helmet.begin(), helmet.end(), id) != helmet.end()) {
            mark(pc->second, kMetal, st.layers[2][child]);
        } else {
            mark(pc->second, kMetal, st.layers[0][child]);
            mark(pc->second, kCloth, st.layers[1][child]);
        }
    }
    std::fprintf(stderr, "element_swap: %s armour split, atlas %d: %.0f ms\n", st.name, child,
                 std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
}

// Wizard: the belt is warm in file 0 and pale in file 1, where the robe is red. Gloves and book are pale in file 1.
// Boots are warm in file 0, where the trousers are white.
void build_wizard_layers(ClassState& st, int child) {
    if (st.skin_tried[child]) return;
    st.skin_tried[child] = true;
    const Atlas* src[2] = {};
    for (int c = 0; c < 2; ++c) {
        ensure_colour(st, c);
        auto it = st.sources.find({c, child});
        if (it == st.sources.end()) return;
        src[c] = &it->second;
        if (it->second.w != src[0]->w || it->second.h != src[0]->h || it->second.data.size() != src[0]->data.size()) return;
    }
    auto t0 = std::chrono::steady_clock::now();
    const int w = src[0]->w, h = src[0]->h, bw = w / 4, bh = h / 4;
    enum : uint8_t { kBeltLike = 1, kPale = 2, kBootLike = 4 };
    std::vector<uint8_t> f(size_t(w) * h), done(size_t(bw) * bh);
    auto classify = [&](const Piece& p) {
        for (int by = p.y0 / 4; by < (p.y1 + 3) / 4 && by < bh; ++by)
            for (int bx = p.x0 / 4; bx < (p.x1 + 3) / 4 && bx < bw; ++bx) {
                const size_t b = size_t(by) * bw + bx;
                if (done[b]) continue;
                done[b] = 1;
                uint8_t q0[64], q1[64];
                if (!bc7_decode_block(src[0]->data.data() + b * 16, q0) || !bc7_decode_block(src[1]->data.data() + b * 16, q1)) continue;
                for (int i = 0; i < 16; ++i) {
                    const uint8_t* c0 = q0 + i * 4;
                    const uint8_t* c1 = q1 + i * 4;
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
        for (int id = lo; id <= hi; ++id) {
            auto pc = st.pieces.find(id);
            if (pc != st.pieces.end() && pc->second.texture == child) fn(pc->second);
        }
    };
    each(1000, 1099, classify), each(1200, 1299, classify), each(1500, 1599, classify), each(2000, 2099, classify);
    for (int k = 0; k < 3; ++k) st.layers[k][child].assign(size_t(bw) * bh, 0);
    auto marker = [&](uint8_t what, std::vector<uint16_t>& out) {
        return [&, what](const Piece& p) {
            for (int y = p.y0; y < p.y1; ++y)
                for (int x = p.x0; x < p.x1; ++x)
                    if (f[size_t(y) * w + x] & what) out[size_t(y / 4) * bw + x / 4] |= uint16_t(1u << ((y & 3) * 4 + (x & 3)));
        };
    };
    each(1000, 1099, marker(kBeltLike, st.layers[0][child]));
    each(1200, 1299, marker(kPale, st.layers[1][child]));
    each(1500, 1599, marker(kPale, st.layers[1][child]));
    each(2000, 2099, marker(kBootLike, st.layers[2][child]));
    std::fprintf(stderr, "element_swap: %s split, atlas %d: %.0f ms\n", st.name, child,
                 std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
}

// Amazon: what she wears changes hue between the five files in ways her skin never does (file 1 goes blue or black,
// file 4 green, file 3 purple, file 0 gold or red). The tattoo stays warm but goes mauve in file 1 and is redder in file 0.
void build_amazon_layers(ClassState& st, int child) {
    if (st.skin_tried[child]) return;
    st.skin_tried[child] = true;
    const Atlas* src[5] = {};
    for (int c = 0; c < 5; ++c) {
        ensure_colour(st, c);
        auto it = st.sources.find({c, child});
        if (it == st.sources.end()) return;
        src[c] = &it->second;
        if (it->second.w != src[0]->w || it->second.h != src[0]->h || it->second.data.size() != src[0]->data.size()) return;
    }
    auto t0 = std::chrono::steady_clock::now();
    const int w = src[0]->w, h = src[0]->h, bw = w / 4, bh = h / 4;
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
                bool good = true;
                for (int c = 0; c < 5; ++c) good = good && bc7_decode_block(src[c]->data.data() + b * 16, q[c]);
                if (!good) continue;
                for (int i = 0; i < 16; ++i) {
                    const uint8_t* c0 = q[0] + i * 4;
                    const uint8_t* c1 = q[1] + i * 4;
                    const uint8_t* c3 = q[3] + i * 4;
                    const uint8_t* c4 = q[4] + i * 4;
                    if (!c0[3]) continue;
                    const size_t at = size_t(by * 4 + i / 4) * w + bx * 4 + i % 4;
                    const float r1 = c1[0], g1 = c1[1], b1 = c1[2], r0 = c0[0], g0 = c0[1], b0 = c0[2];
                    const bool cold1 = b1 >= r1 * 0.95f;
                    const bool black1 = std::max({r1, g1, b1}) < 70 && r1 - b1 < r1 * 0.45f;
                    const bool green4 = c4[1] >= c4[0] * 0.98f;
                    const bool purple3 = c3[2] > c3[1] * 1.25f;
                    const bool gold0 = g0 > r0 * 0.72f && b0 < g0 * 0.55f && r0 > 110;
                    const uint8_t* c3p = c3;
                    // Arm bands and wrist rings: silver in files 1 and 4, strongly coloured in file 3.
                    const bool band = r1 - b1 < 0.30f * r1 && c4[0] - c4[2] < 0.30f * c4[0] && c3p[0] - c3p[2] > 0.45f * c3p[0] && r1 > 90;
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
    const std::vector<int> hair_ids = ids_of((*st.elements)[0]), feather_ids = ids_of((*st.elements)[1]), skin_ids = ids_of((*st.elements)[5]);
    for (const auto* list : {&hair_ids, &feather_ids, &skin_ids})
        for (int id : *list) {
            auto pc = st.pieces.find(id);
            if (pc != st.pieces.end() && pc->second.texture == child) classify(pc->second);
        }
    // The dark lines between and around the rings go with them.
    {
        std::vector<uint8_t> next;
        for (int step = 0; step < 2; ++step) {
            next = body;
            for (int y = 1; y < h - 1; ++y)
                for (int x = 1; x < w - 1; ++x) {
                    const size_t at = size_t(y) * w + x;
                    if (body[at] && body[at] != kBand && (body[at - 1] == kBand || body[at + 1] == kBand || body[at - w] == kBand || body[at + w] == kBand)) next[at] = kBand;
                }
            body.swap(next);
        }
    }
    // Close the small holes in the tattoo lines: skin pixels only, radius 2.
    {
        std::vector<uint8_t> grown(body), next;
        for (int step = 0; step < 2; ++step) {
            next = grown;
            for (int y = 1; y < h - 1; ++y)
                for (int x = 1; x < w - 1; ++x) {
                    const size_t at = size_t(y) * w + x;
                    if (grown[at] == kSkin && (grown[at - 1] == kTattoo || grown[at + 1] == kTattoo || grown[at - w] == kTattoo || grown[at + w] == kTattoo)) next[at] = kTattoo;
                }
            grown.swap(next);
        }
        for (int step = 0; step < 2; ++step) {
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
    // Much of her art is whole-figure pieces, so boots, gloves and bikini are told apart per connected patch of outfit:
    // near a ring or with red trim = clothes (gloves, bikini); hair-bright = hair drawn into a body piece; otherwise big, or
    // holding shin plates = boots; the rest (hands, mesh) = clothes.
    {
        std::vector<uint8_t> in_body(size_t(w) * h);
        for (int id : skin_ids) {
            auto pc = st.pieces.find(id);
            if (pc == st.pieces.end() || pc->second.texture != child || is_head(id)) continue;
            for (int y = pc->second.y0; y < pc->second.y1; ++y)
                std::fill_n(&in_body[size_t(y) * w + pc->second.x0], pc->second.x1 - pc->second.x0, uint8_t(1));
        }
        std::vector<uint8_t> seen(size_t(w) * h);
        std::vector<int> stack, patch;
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
                for (int dy = -2; dy <= 2 && !ring; ++dy)  // the rings already grew 2 px over the outfit
                    for (int dx = -2; dx <= 2 && !ring; ++dx) {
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
                if (n >= 1500 && sum0 > 140 * n && sum1 > 140 * n) what = kBodyHair;
                else if (n >= 5500 || (n >= 1500 && (plates * 100 > n * 3 || (bright * 500 >= n && (tint * 2 < int64_t(5 * n) || (tint * 2 < int64_t(9 * n) && sum0 < 45 * n)))))) what = kBoots;
            }
            for (int at : patch) body[size_t(at)] = what;
        }
    }
    for (int k = 0; k < 5; ++k) st.layers[k][child].assign(size_t(bw) * bh, 0);
    auto mark = [&](const Piece& p, const std::vector<uint8_t>& f, uint8_t what, std::vector<uint16_t>& out) {
        for (int y = p.y0; y < p.y1; ++y)
            for (int x = p.x0; x < p.x1; ++x)
                if (f[size_t(y) * w + x] == what) out[size_t(y / 4) * bw + x / 4] |= uint16_t(1u << ((y & 3) * 4 + (x & 3)));
    };
    for (int id : skin_ids) {
        auto pc = st.pieces.find(id);
        if (pc == st.pieces.end() || pc->second.texture != child) continue;
        const Piece& p = pc->second;
        if (is_head(id)) {
            mark(p, head, kHairy, st.layers[3][child]);
            continue;
        }
        mark(p, body, kBikini, st.layers[0][child]);
        mark(p, body, kBoots, st.layers[1][child]);
        mark(p, body, kBodyHair, st.layers[3][child]);
        mark(p, body, kBand, st.layers[0][child]);
        mark(p, body, kTattoo, st.layers[2][child]);
    }
    for (int id : hair_ids) {
        auto pc = st.pieces.find(id);
        if (pc != st.pieces.end() && pc->second.texture == child) mark(pc->second, solid, kSolid, st.layers[3][child]);
    }
    for (int id : feather_ids) {
        auto pc = st.pieces.find(id);
        if (pc != st.pieces.end() && pc->second.texture == child) mark(pc->second, solid, kSolid, st.layers[4][child]);
    }
    std::fprintf(stderr, "element_swap: %s split, atlas %d: %.0f ms\n", st.name, child,
                 std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
}

// The class's skin pixels take the skin colour, on top of what the other elements copied.
void apply_blocks(const std::vector<uint16_t>& masks, uint8_t* data, size_t size, int width, int height, const Atlas& src) {
    if (src.w != width || src.h != height || src.data.size() != size || masks.size() != size / 16) return;
    for (size_t b = 0; b < masks.size(); ++b) {
        const uint16_t m = masks[b];
        if (!m || !std::memcmp(data + b * 16, src.data.data() + b * 16, 16)) continue;
        if (m == 0xffff) {
            std::memcpy(data + b * 16, src.data.data() + b * 16, 16);
            continue;
        }
        uint8_t have[64], want[64];
        if (!bc7_decode_block(data + b * 16, have) || !bc7_decode_block(src.data.data() + b * 16, want)) continue;
        for (int i = 0; i < 16; ++i)
            if (m >> i & 1) std::memcpy(have + i * 4, want + i * 4, 4);
        bc7_encode_block(have, data + b * 16);
    }
}

// Which element's pieces each atlas pixel belongs to. The atlas packs pieces tight: a 4x4 block at a piece's edge can
// hold pixels of a neighbour piece of another element (a braid next to the cloak, skin next to the stockings), so the
// elements go per pixel, not per block. A block with one element's pixels only (padding included) goes whole.
const std::vector<std::vector<uint16_t>>& element_owners(ClassState& st, int child, int width, int height) {
    auto it = st.owned.find(child);
    if (it != st.owned.end()) return it->second;
    std::vector<std::vector<uint16_t>>& out = st.owned[child];
    const int bw = width / 4, bh = height / 4;
    std::vector<int8_t> own(size_t(width) * height, -1);
    for (int e = 0; e < kCustomElements && e < int(st.elements->size()); ++e)
        for (int id : ids_of((*st.elements)[size_t(e)])) {
            auto pc = st.pieces.find(id);
            if (pc == st.pieces.end() || pc->second.texture != child) continue;
            const Piece& p = pc->second;
            for (int y = std::max(p.y0, 0); y < std::min(p.y1, height); ++y)
                for (int x = std::max(p.x0, 0); x < std::min(p.x1, width); ++x) {
                    int8_t& o = own[size_t(y) * width + x];
                    if (o < 0) o = int8_t(e);
                }
        }
    out.assign(kCustomElements, std::vector<uint16_t>(size_t(bw) * bh, 0));
    size_t mixed = 0;
    for (int by = 0; by < bh; ++by)
        for (int bx = 0; bx < bw; ++bx) {
            uint16_t bits[kCustomElements] = {};
            int kinds = 0, last = -1;
            for (int i = 0; i < 16; ++i) {
                const int o = own[size_t(by * 4 + i / 4) * width + bx * 4 + i % 4];
                if (o < 0) continue;
                if (!bits[o]) ++kinds, last = o;
                bits[o] |= uint16_t(1u << i);
            }
            const size_t b = size_t(by) * bw + bx;
            if (kinds == 1) out[size_t(last)][b] = 0xffff;
            else if (kinds > 1) {
                ++mixed;
                for (int e = 0; e < kCustomElements; ++e) out[size_t(e)][b] = bits[e];
            }
        }
    std::fprintf(stderr, "element_swap: %s child %d: %zu blocks shared by two elements\n", st.name, child, mixed);
    return out;
}

// Applies a plan to one linear colour-00 atlas of the class (in place): element pieces, then the per-pixel masks. st.mu held.
size_t patch_atlas(ClassState& st, int child, const int8_t plan[kCustomElements], uint8_t* data, size_t size, int width,
                   int height, char* what) {
    size_t copied = 0;
    for (int e = 0; e < kCustomElements; ++e) {
        const int c = plan[e];
        size_t n = std::strlen(what);
        std::snprintf(what + n, 64 - n, "%s%d", e ? "," : "", c);
        if (c <= 0 || c > 4) continue;
        ensure_colour(st, c);
        auto sa = st.sources.find({c, child});
        if (sa == st.sources.end() || sa->second.w != width || sa->second.h != height || sa->second.data.size() != size) continue;
        apply_blocks(element_owners(st, child, width, height)[size_t(e)], data, size, width, height, sa->second);
        for (int id : ids_of((*st.elements)[size_t(e)])) {
            auto pc = st.pieces.find(id);
            copied += pc != st.pieces.end() && pc->second.texture == child;
        }
    }
    bool any = false;
    for (int e = 0; e < kCustomElements; ++e) any |= plan[e] != 0;
    auto over = [&](const std::map<int, std::vector<uint16_t>>& masks, int colour) {
        auto mk = masks.find(child);
        if (mk == masks.end()) return;
        colour = std::clamp(colour, 0, 4);
        ensure_colour(st, colour);
        auto sa = st.sources.find({colour, child});
        if (sa != st.sources.end()) apply_blocks(mk->second, data, size, width, height, sa->second);
    };
    if (st.skin_split == 5 && any) {
        build_wizard_layers(st, child);
        over(st.layers[0], plan[3]);
        over(st.layers[1], plan[5]);
        over(st.layers[2], plan[4]);
    } else if (st.skin_split == 4 && any) {
        build_amazon_layers(st, child);
        over(st.layers[0], plan[2]);
        over(st.layers[1], plan[3]);
        over(st.layers[2], plan[4]);
        over(st.layers[3], plan[0]);
        over(st.layers[4], plan[1]);
    } else if (st.skin_split == 3 && any) {
        build_dwarf_layers(st, child);
        over(st.layers[0], plan[3]);
        over(st.layers[1], plan[4]);
        over(st.layers[2], plan[1]);
    } else if (st.skin_split && any) {
        build_skin_blocks(st, child);
        over(st.skin_blocks, plan[5]);
    }
    return copied;
}

void init_env(const char* spec) {
    ClassState& st = g.cls[0];
    std::map<std::string, int> want;
    std::string s = spec;
    for (size_t p = 0; p < s.size();) {
        size_t c = s.find(',', p), e = s.find('=', p);
        if (c == std::string::npos) c = s.size();
        if (e < c) want[s.substr(p, e - p)] = std::atoi(s.substr(e + 1, c - e - 1).c_str());
        p = c + 1;
    }
    for (const auto& el : kFighter) {
        auto it = want.find(el.name);
        if (it == want.end() || it->second < 0 || it->second > 4) continue;
        g.env_plan.push_back({it->second, ids_of(el)});
        std::fprintf(stderr, "element_swap: %s %s <- colour %02d\n", st.name, el.name, it->second);
    }
    if (g.env_plan.empty()) { std::fprintf(stderr, "element_swap: nothing requested in '%s'\n", spec); return; }
    if (!ensure_class(st)) return;
    for (int c = 0; c < 5; ++c) {
        auto f = read_file(ftx_name(st, c));
        for (const auto& t : formats::parse_ftx(f)) {
            if (t.index != 0) continue;
            auto lin = formats::ftx_detile(t);
            g.by_hash[hash(lin.data(), lin.size())] = {c, int(t.chunk)};
        }
        bool needed = false;
        for (auto& [col, ids] : g.env_plan) needed |= col == c;
        if (needed) ensure_colour(st, c);
    }
    g.env_on = true;
    std::fprintf(stderr, "element_swap: DCP_ELEMENT_SWAP ready (%zu atlases known)\n", g.by_hash.size());
}

bool sync_mode() {  // dev DCP_LOOK_SYNC: no look worker, a look is built at its upload (the old cost, for measuring)
    static const bool sync = [] { const char* e = std::getenv("DCP_LOOK_SYNC"); return e && *e && *e != '0'; }();
    return sync;
}

int env_ms(const char* name) {
    const char* e = std::getenv(name);
    return e ? std::atoi(e) : 0;
}

double ms_since(std::chrono::steady_clock::time_point a) {
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - a).count();
}

// look_mu held.
Look* find_look(const Job& job) {
    auto a = g.looks.find(job);
    if (a != g.looks.end()) return &a->second;
    auto b = g.pviews.find(job);
    if (b != g.pviews.end()) return &b->second;
    return nullptr;
}

template <class M> void evict(M& m, size_t cap) {
    while (m.size() > cap) {
        auto old = m.begin();
        for (auto it = m.begin(); it != m.end(); ++it)
            if (it->second.used < old->second.used) old = it;
        m.erase(old);
    }
}

// Builds every tagged atlas of a look (key 0: only the class tables). Runs on a worker and holds the class lock, which
// only the workers take. hold_ms (dev DCP_LOOK_HOLD_MS): keep that lock this much longer, a stand-in for a slow build.
struct BuildStats { double wait = 0, load = 0, total = 0; size_t pieces = 0; };
std::shared_ptr<const Atlases> build_atlases(const Job& job, BuildStats& bs, int hold_ms) {
    const auto t0 = std::chrono::steady_clock::now();
    ClassState* st = class_state(job.first);
    if (!st) return nullptr;
    std::lock_guard<std::mutex> lk(st->mu);
    bs.wait = ms_since(t0);
    std::shared_ptr<const Atlases> out;
    if (ensure_class(*st) && job.second) {
        int8_t plan[kCustomElements];
        for (int e = 0; e < kCustomElements; ++e) plan[e] = int8_t(job.second >> (3 * e) & 7);
        ensure_colour(*st, 0);
        for (int e = 0; e < kCustomElements; ++e) ensure_colour(*st, std::clamp(int(plan[e]), 0, 4));
        bs.load = ms_since(t0) - bs.wait;
        auto a = std::make_shared<Atlases>();
        for (const auto& [child, sz] : st->sizes) {
            auto src = st->sources.find({0, child});
            if (src == st->sources.end()) continue;
            std::vector<uint8_t> d = src->second.data;
            char what[64] = {};
            bs.pieces += patch_atlas(*st, child, plan, d.data(), d.size(), sz.first, sz.second, what);
            (*a)[child] = std::move(d);
        }
        if (!a->empty()) out = std::move(a);
    }
    if (hold_ms > 0) {
        std::fprintf(stderr, "element_swap: look class %d %05x: holding the class lock %d ms more (DCP_LOOK_HOLD_MS)\n",
                     job.first, unsigned(job.second), hold_ms);
        std::this_thread::sleep_for(std::chrono::milliseconds(hold_ms));
    }
    bs.total = ms_since(t0);
    return out;
}

// A finished player look into the cache. look_mu held.
void insert_look(const Job& job, std::shared_ptr<const Atlases> a) {
    g.queued.erase(job);
    g.looks[job] = Look{std::move(a), ++g.clock};
    g.built.insert(job);
    static const size_t cap = [] { const int n = env_ms("DCP_LOOK_CACHE"); return n > 0 ? size_t(n) : kMaxLooks; }();  // dev: force evictions
    evict(g.looks, cap);
    if (g.missed.erase(job)) ++g.gen;  // uploaded as stock meanwhile: re-upload it now
}

// Look worker: players' looks (own and remote), one at a time.
void look_worker() {
    const int delay = env_ms("DCP_LOOK_DELAY_MS"), hold = env_ms("DCP_LOOK_HOLD_MS");
    for (;;) {
        Job job;
        {
            std::unique_lock<std::mutex> lk(g.look_mu);
            g.look_cv.wait(lk, [] { return !g.queue.empty(); });
            job = g.queue.front();
            g.queue.pop_front();
            auto pv = g.pviews.find(job);
            if (pv != g.pviews.end()) {  // the edit screen built it already (the player just chose it): share it
                insert_look(job, pv->second.atlases);
                std::fprintf(stderr, "element_swap: look class %d %05x taken from the edit-screen preview (no build; %zu look(s) cached)\n",
                             job.first, unsigned(job.second), g.looks.size());
                continue;
            }
        }
        BuildStats bs;
        Job test;
        {
            std::lock_guard<std::mutex> lk(g.look_mu);
            test = g.test_job;
        }
        auto a = build_atlases(job, bs, job == test ? hold : 0);
        if (delay > 0) std::this_thread::sleep_for(std::chrono::milliseconds(delay));  // dev: a slow build (tests the deferred swap)
        std::lock_guard<std::mutex> lk(g.look_mu);
        if (!a) {
            g.queued.erase(job);
            std::fprintf(stderr, "element_swap: look class %d %05x NOT built\n", job.first, unsigned(job.second));
            continue;
        }
        size_t bytes = 0;
        for (auto& [c, d] : *a) bytes += d.size();
        const size_t natl = a->size();
        insert_look(job, std::move(a));
        std::fprintf(stderr, "element_swap: look class %d %05x prepared on the worker in %.0f ms (lock wait %.0f, files + detile "
                     "%.0f, patching %.0f ms; %zu pieces, %zu atlases, %.1f MiB; %zu look(s) cached)\n", job.first,
                     unsigned(job.second), bs.total, bs.wait, bs.load, bs.total - bs.wait - bs.load, bs.pieces, natl,
                     bytes / 1048576.0, g.looks.size());
    }
}

// Preview worker: the edit screen's look, so a player's slow build (another class) never queues in front of it. Only
// the newest plan per class is built; the generation bump re-uploads the preview atlases with it.
void preview_worker() {
    for (;;) {
        Job job;
        {
            std::unique_lock<std::mutex> lk(g.look_mu);
            g.preview_cv.wait(lk, [] { return !g.preview_req.empty(); });
            auto it = g.preview_req.begin();
            job = *it;
            g.preview_req.erase(it);
            ClassState* st = class_state(job.first);
            if (st && st->ready.load() && (!job.second || find_look(job))) {
                ++g.gen;
                continue;
            }
        }
        BuildStats bs;
        auto a = build_atlases(job, bs, 0);
        std::lock_guard<std::mutex> lk(g.look_mu);
        const bool built = a != nullptr;
        if (a) {
            g.pviews[job] = Look{std::move(a), ++g.clock};
            evict(g.pviews, kMaxPreviews);
        }
        if (built || !job.second) ++g.gen;  // (not after a failed build: the preview upload would post it again, forever)
        if (job.second)
            std::fprintf(stderr, "element_swap: preview look class %d %05x %s on the preview worker in %.0f ms (class lock wait %.0f, "
                         "files + detile %.0f, patching %.0f ms)\n", job.first, unsigned(job.second), built ? "built" : "NOT built",
                         bs.total, bs.wait, bs.load, bs.total - bs.wait - bs.load);
        else
            std::fprintf(stderr, "element_swap: class %d tables loaded on the preview worker in %.0f ms (class lock wait %.0f)\n",
                         job.first, bs.total, bs.wait);
    }
}

// look_mu held. A player's look for the look worker (deduplicated).
void queue_look(const Job& job) {
    if (g.looks.count(job) || g.queued.count(job)) return;
    if (!g.worker) {
        g.worker = true;
        std::thread(look_worker).detach();
    }
    g.queued.insert(job);
    g.queue.push_back(job);
    g.look_cv.notify_one();
    std::fprintf(stderr, "element_swap: look class %d %05x queued for the worker\n", job.first, unsigned(job.second));
}

// look_mu held. key 0 = only the class tables.
void post_preview(int game_class, uint32_t key) {
    g.preview_req[game_class] = key;
    if (!g.preview_worker) {
        g.preview_worker = true;
        std::thread(preview_worker).detach();
    }
    g.preview_cv.notify_one();
}

}  // namespace

void element_swap_init(const std::string& app0) {
    std::lock_guard<std::mutex> lk(g.mu);
    std::lock_guard<std::mutex> lk0(g.cls[0].mu);
    g.app0 = app0;
    const char* spec = std::getenv("DCP_ELEMENT_SWAP");
    if (!spec || !*spec) return;
    try {
        init_env(spec);
    } catch (const std::exception& ex) {
        std::fprintf(stderr, "element_swap: DCP_ELEMENT_SWAP disabled: %s\n", ex.what());
        g.env_on = false;
    }
}

// Game thread (the edit screen): only records the plan and posts the build; the class tables load on the preview worker.
void element_swap_set_custom(int game_class, const int8_t colours[kCustomElements]) {
    ClassState* st = class_state(game_class);
    if (!st) return;
    auto lk = timed_lock(g.look_mu, "game thread", "plan change");
    const bool same = std::memcmp(st->plan, colours, sizeof st->plan) == 0;
    std::memcpy(st->plan, colours, sizeof st->plan);
    const uint32_t key = element_swap_plan_key(st->plan);
    if (!st->ready.load() || (key && !find_look({game_class, key}))) post_preview(game_class, key);
    if (!same) ++g.gen, g.plan_t[game_class] = std::chrono::steady_clock::now();
    // dev DCP_LOOK_TEST_QUEUE=class:hexkey: when the edit screen first shows a plan, queue that look as if a remote
    // player had just joined (with DCP_LOOK_HOLD_MS: a long build running while the player edits).
    static bool test_done = false;
    if (const char* q = std::getenv("DCP_LOOK_TEST_QUEUE"); q && !test_done) {
        test_done = true;
        int c = -1;
        unsigned k = 0;
        if (std::sscanf(q, "%d:%x", &c, &k) == 2 && class_state(c)) g.test_job = {c, k}, queue_look({c, k});
    }
}

uint64_t element_swap_generation() { return g.gen.load(); }

// Render thread. Never builds and never waits on a build: a look not built yet goes up as the stock colour (or the
// previous preview look) and returns true, so the generation bump after its build re-uploads it.
bool element_swap_apply(uint8_t* data, size_t size, int width, int height, bool bc7) {
    if (!bc7 || width < 1024 || size < 16) return false;
    for (ClassState& st : g.cls) {
        if (!st.ready.load()) continue;
        int kind = 0;  // 1 generic (preview), 2 per look
        size_t at = 0;
        for (const auto& t : st.tag_at) {
            if (t.w != width || t.h != height || t.off + 16 > size || std::memcmp(data + t.off, kCustomTag, 11)) continue;
            if (data[t.off + 11] == kCustomTag[11] && !std::memcmp(data + t.off + 12, kCustomTag + 12, 4)) kind = 1;
            else if (data[t.off + 11] == kLookTagMark) kind = 2;
            else continue;
            at = t.off;
            break;
        }
        if (!kind) continue;
        const auto t0 = std::chrono::steady_clock::now();
        uint32_t key = 0;
        if (kind == 2) {
            std::memcpy(&key, data + at + 12, 4);
            std::memcpy(data + at, kCustomTag, 16);  // the hashes are of the generic tagged atlas
        }
        auto hit = st.tagged.find(hash(data, size));
        if (hit == st.tagged.end()) {
            if (kind == 2) element_swap_look_tag(data + at, key);
            continue;
        }
        const int child = hit->second;
        const double hash_ms = ms_since(t0);
        auto stock = [&] {
            auto d = st.tag_diffs.find(child);
            if (d != st.tag_diffs.end())
                for (const Diff& x : d->second) std::memcpy(data + x.off, x.orig, 16);
        };
        auto copy = [&](const std::shared_ptr<const Atlases>& src) {
            if (!src) return false;
            auto a = src->find(child);
            if (a == src->end() || a->second.size() != size) return false;
            std::memcpy(data, a->second.data(), size);
            return true;
        };
        std::shared_ptr<const Atlases> src;
        if (kind == 1) {
            const char* how = "stock (plan all 00)";
            {
                auto lk = timed_lock(g.look_mu, "render thread", "preview lookup");
                key = element_swap_plan_key(st.plan);
                if (key) {
                    if (Look* l = find_look({st.game_class, key})) {
                        src = l->atlases, l->used = ++g.clock, how = "ready";
                    } else {
                        post_preview(st.game_class, key);
                        uint64_t best = 0;
                        for (auto& [job, l] : g.pviews)
                            if (job.first == st.game_class && l.used > best) best = l.used, src = l.atlases;
                        how = src ? "building; the previous look stands in" : "building; stock stands in";
                    }
                }
            }
            double after = -1;
            {
                auto lk = timed_lock(g.look_mu, "render thread", "preview log");
                auto pt = g.plan_t.find(st.game_class);
                if (pt != g.plan_t.end()) after = ms_since(pt->second);
            }
            if (!copy(src)) stock();
            std::fprintf(stderr, "element_swap: Customize %s atlas %d look %05x: %s (generation %llu, %.0f ms after the plan change) "
                         "in %.1f ms (hash %.1f ms)\n", st.name, child, unsigned(key), how, (unsigned long long)g.gen.load(), after,
                         ms_since(t0), hash_ms);
            return true;
        }
        {
            auto lk = timed_lock(g.look_mu, "render thread", "look lookup");
            if (Look* l = find_look({st.game_class, key})) src = l->atlases, l->used = ++g.clock;
            else g.missed.insert({st.game_class, key});
        }
        if (copy(src)) {
            std::fprintf(stderr, "element_swap: look %s %05x atlas %d from the prepared buffer in %.1f ms (hash %.1f ms)\n",
                         st.name, unsigned(key), child, ms_since(t0), hash_ms);
            return false;
        }
        stock();
        if (src) return false;  // built, but without this atlas: stock it stays
        if (sync_mode()) {      // dev: the old inline build, for measuring
            auto lk = timed_lock(st.mu, "render thread", "DCP_LOOK_SYNC build");
            int8_t plan[kCustomElements];
            for (int e = 0; e < kCustomElements; ++e) plan[e] = int8_t(key >> (3 * e) & 7);
            char what[64] = {};
            const size_t copied = patch_atlas(st, child, plan, data, size, width, height, what);
            std::fprintf(stderr, "element_swap: look %s %05x atlas %d built AT UPLOAD (DCP_LOOK_SYNC; elements %s, %zu pieces) in %.1f ms\n",
                         st.name, unsigned(key), child, what, copied, ms_since(t0));
            return false;
        }
        element_swap_prepare(st.game_class, key);
        std::fprintf(stderr, "element_swap: look %s %05x atlas %d not in the cache: stock uploaded, build queued (re-uploaded "
                     "when built) in %.1f ms\n", st.name, unsigned(key), child, ms_since(t0));
        return true;
    }
    // A Customize texture of a class whose tables are not loaded yet (they load on a worker): blank the tag block (an
    // all-zero BC7 block decodes transparent); ensure_class bumps the generation, which re-uploads it.
    if (!std::memcmp(data, kCustomTag, 11) && (data[11] == kCustomTag[11] || data[11] == kLookTagMark)) {
        std::memset(data, 0, 16);
        static int n = 0;
        if (++n <= 8)
            std::fprintf(stderr, "element_swap: Customize texture %dx%d before its class tables: tag blanked, re-uploaded later\n",
                         width, height);
        return true;
    }
    // Every other big BC7 texture ends here: without DCP_ELEMENT_SWAP there is nothing to do and no lock is taken.
    if (!g.env_on) return false;
    auto lk = timed_lock(g.cls[0].mu, "render thread", "DCP_ELEMENT_SWAP texture");
    auto hit = g.by_hash.find(hash(data, size));
    if (hit == g.by_hash.end()) return false;
    auto [colour, child] = hit->second;
    size_t copied = 0;
    for (const auto& [src, ids] : g.env_plan) {
        if (src == colour) continue;
        auto sa = g.cls[0].sources.find({src, child});
        if (sa != g.cls[0].sources.end()) copied += copy_pieces(g.cls[0], data, size, width, height, child, sa->second, ids);
    }
    std::fprintf(stderr, "element_swap: patched colour %02d atlas %d (%zu pieces)\n", colour, child, copied);
    return false;
}

uint32_t element_swap_plan_key(const int8_t plan[kCustomElements]) {
    uint32_t k = 0;
    for (int e = 0; e < kCustomElements; ++e) k |= uint32_t(std::clamp(int(plan[e]), 0, 4)) << (3 * e);
    return k;
}

// Game thread (and the render thread on a cache miss): only queues.
void element_swap_prepare(int game_class, uint32_t key) {
    ClassState* st = class_state(game_class);
    if (!st) return;
    if (sync_mode()) {  // dev: class tables here (game thread), the look built at its upload on the render thread
        {
            std::lock_guard<std::mutex> lk(st->mu);
            ensure_class(*st);
        }
        std::lock_guard<std::mutex> lk(g.look_mu);
        g.built.insert({game_class, key});
        return;
    }
    auto lk = timed_lock(g.look_mu, "game/render thread", "look request");
    queue_look({game_class, key});
}

bool element_swap_ready(int game_class, uint32_t key) {
    auto lk = timed_lock(g.look_mu, "game thread", "look ready?");
    return g.built.count({game_class, key}) != 0;
}

}  // namespace dcp::render
