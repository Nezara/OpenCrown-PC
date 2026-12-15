// Fighter helmet-off hook, see helmet_off.h. MbsRes_OnLoaded 0x572c30 (asm):
//   572c3d  mov rbx, [r14+0xf8]       file buffer (owned and later freed by the resource loader, 0x57b9d3..0x57ba56)
//   572c44  mov [r14+0x158], rbx      header pointer: the only field MBS users read (MbsPlayer_SetMotion 0x578000,
//                                     Layer_BuildDraw, DrawCmd_Execute all go res+0x158 -> relocated section pointers)
//   572c73  call 0x5727f0             header check (stack copy only)
//   572c78  mov rdi, rbx
//   572c7b  call 0x57a520             Fmbs_RelocateAndSwap(buf): LE = offsets -> pointers, header byte 0x17 |= 4
// The call at 0x572c7b goes to a relay (mov rsi, r14 ; jmp on_relocate), which runs the original relocation and then,
// for Fighter00.mbs, stores the rebuilt image (relocated by the same engine function) at res+0x158.
#include "helmet_off.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <strings.h>
#include <sys/mman.h>

#include "formats/mbs_helmet_off.h"
#include "hle/common.h"
#include "hle/kernel/pure.h"
#include "loader/hle.h"

namespace dcp::helmet_off {
namespace {

constexpr uint32_t kSite = 0x572c7b, kReloc = 0x57a520;
constexpr uint32_t kResHeader = 0x158, kResBuffer = 0xf8;

using Fn1 = DCP_SYSV uint64_t (*)(uint64_t);

uint64_t g_base = 0;
bool g_on[6] = {false, false, false, false, false, false};  // [0] Fighter, [1] Elf, [2] Sorceress, [3] Dwarf, [4] Amazon, [5] Wizard (hood ON)
bool g_log = false;  // DCP_HELMET_OFF_LOG=1: every MBS load
std::mutex g_mu;

struct Built {
    uint64_t key;
    std::vector<uint8_t> img;  // the rebuilt file (host heap); never freed
    bool ok;
    uint8_t* low = nullptr;    // the copy the game uses: relocated in place, never freed (DrawCmds may still point into it)
    // Linux: the heap sits above 2^44 (0x7f...), past what the game's GPU buffer descriptors hold, so the sprite
    // vertices would be read from a truncated address. The game sees only this copy in low memory (hle::alloc_low).
    uint8_t* data() const { return low ? low : const_cast<uint8_t*>(img.data()); }
};
std::vector<std::unique_ptr<Built>> g_built;
enum Role { kOther = 0, kMain = 1, kAlias = 2 };  // by the resource name (res+0xd8)
struct Live { uint64_t res, buf; int kind; int role; };
std::vector<Live> g_live;  // Fighter / Elf sprite bank resources seen so far
bool g_per_player = false;  // custom_colours: main banks follow their alias only
bool g_env_fighter = false;  // DCP_HELMET_OFF=1
std::vector<LoadedHook> g_hooks;  // add_loaded_hook (set before the game runs)

template <class T> T rd(uint64_t a) {
    T v;
    std::memcpy(&v, reinterpret_cast<const void*>(a), sizeof v);
    return v;
}
template <class T> void wr(uint64_t a, T v) { std::memcpy(reinterpret_cast<void*>(a), &v, sizeof v); }

// 0 Fighter bank, 1 Elf bank, 2 Sorceress bank, -1 anything else.
int kind_of(const uint8_t* b) {
    if (formats::mbs_is_fighter(b, 0x120)) return 0;
    if (formats::mbs_is_elf(b, 0x120)) return 1;
    if (formats::mbs_is_sorceress(b, 0x120)) return 2;
    if (formats::mbs_is_dwarf(b, 0x120)) return 3;
    if (formats::mbs_is_amazon(b, 0x120)) return 4;
    if (formats::mbs_is_wizard(b, 0x120)) return 5;
    return -1;
}
int kind_of_class(int game_class) { return game_class == 0 ? 0 : game_class == 2 ? 1 : game_class == 4 ? 2 : game_class == 3 ? 3 : game_class == 1 ? 4 : game_class == 5 ? 5 : -1; }

size_t file_size(const uint8_t* b) { return size_t(rd<uint32_t>(reinterpret_cast<uint64_t>(b) + 4)) + 0x130; }

// Key: everything after the header (relocation only rewrites the header in a little-endian file).
uint64_t content_key(const uint8_t* b, size_t n) {
    uint64_t h = 1469598103934665603ull ^ n;
    for (size_t i = 0x120; i < n; ++i) h = (h ^ b[i]) * 1099511628211ull;
    return h;
}

std::vector<uint8_t> g_ref;  // Fighter00.mbs from the CPK: bare head + calibration for Fighter00_select.mbs
std::vector<uint8_t> g_wizard_ref;  // Wizard00.mbs from the CPK: the hood for Wizard00_select.mbs
bool g_wizard_ref_tried = false;
bool g_ref_tried = false;

const char* stem(const uint8_t* b) { return reinterpret_cast<const char*>(b + 0x80); }

// The rebuilt image for this Fighter sprite bank (built once per distinct file), or 0. g_mu held.
uint64_t image_for(const uint8_t* buf) {
    const size_t n = file_size(buf);
    const uint64_t key = content_key(buf, n);
    for (auto& b : g_built)
        if (b->key == key) return b->ok ? reinterpret_cast<uint64_t>(b->data()) : 0;
    auto t0 = std::chrono::steady_clock::now();
    const uint8_t* ref = nullptr;
    size_t ref_size = 0;
    const bool wizard = kind_of(buf) == 5;
    const bool hide_only = kind_of(buf) != 0 && !wizard;
    if (wizard && !formats::mbs_is_wizard_main(buf, n)) {  // the select bank takes the hood from Wizard00.mbs
        if (!g_wizard_ref_tried) {
            g_wizard_ref_tried = true;
            std::string cpk = hle::config().app0 + "/DRACRO.CPK";
            if (!formats::cpk_read_file(cpk, "player/Wizard00.mbs", &g_wizard_ref))
                std::fprintf(stderr, "helmet_off: cannot read player/Wizard00.mbs from %s\n", cpk.c_str());
        }
        ref = g_wizard_ref.data(), ref_size = g_wizard_ref.size();
    }
    if (!hide_only && !wizard && !formats::mbs_is_fighter_main(buf, n)) {  // the select bank takes the head from Fighter00.mbs
        if (!g_ref_tried) {
            g_ref_tried = true;
            std::string cpk = hle::config().app0 + "/DRACRO.CPK";
            if (!formats::cpk_read_file(cpk, "player/Fighter00.mbs", &g_ref))
                std::fprintf(stderr, "helmet_off: cannot read player/Fighter00.mbs from %s\n", cpk.c_str());
        }
        ref = g_ref.data(), ref_size = g_ref.size();
    }
    formats::HelmetOffStats st;
    std::string why;
    auto b = std::make_unique<Built>(Built{key, wizard ? formats::mbs_wizard_hood(buf, n, &st, &why, ref, ref_size)
                                                    : hide_only ? formats::mbs_hood_off(buf, n, &st, &why)
                                                    : formats::mbs_helmet_off(buf, n, &st, &why, ref, ref_size), false});
    if (b->img.empty()) {
        std::fprintf(stderr, "helmet_off: %.32s not rebuilt (%s); helmet stays\n", stem(buf), why.c_str());
        g_built.push_back(std::move(b));
        return 0;
    }
    if (void* lo = hle::alloc_low(b->img.size(), 0x10000)) {
        std::memcpy(lo, b->img.data(), b->img.size());
        b->low = static_cast<uint8_t*>(lo);
    } else {
        std::fprintf(stderr, "helmet_off: %.32s: no low memory for the rebuilt bank; helmet stays\n", stem(buf));
        g_built.push_back(std::move(b));
        return 0;
    }
    reinterpret_cast<Fn1>(g_base + kReloc)(reinterpret_cast<uint64_t>(b->data()));  // the engine's own relocation
    b->ok = (b->data()[0x17] & 4) != 0;
    double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    std::fprintf(stderr, "helmet_off: %.32s rebuilt in %.1f ms: parts %u -> %u, positions %u -> %u, cells %u "
                 "(%u with the helmet on), %u helmet parts -> bare head, %u helmet parts hidden; image %zu bytes at %p\n",
                 stem(buf), ms, st.parts_in, st.parts_out, st.pos_in, st.pos_out, st.cells, st.worn_cells, st.replaced,
                 st.hidden, b->img.size(), static_cast<void*>(b->data()));
    uint64_t r = b->ok ? reinterpret_cast<uint64_t>(b->data()) : 0;
    g_built.push_back(std::move(b));
    return r;
}

bool ours(uint64_t p) {
    for (auto& b : g_built)
        if (b->ok && reinterpret_cast<uint64_t>(b->data()) == p) return true;
    return false;
}

// A tracked resource still looks like the one we saw: same buffer pointer (the loader zeroes it on release), still a
// relocated Fighter bank, header pointer = that buffer or one of our images. g_mu held.
bool live_ok(const Live& l) {
    if (rd<uint64_t>(l.res + kResBuffer) != l.buf) return false;
    const uint8_t* b = reinterpret_cast<const uint8_t*>(l.buf);
    uint64_t hdr = rd<uint64_t>(l.res + kResHeader);
    return kind_of(b) == l.kind && (b[0x17] & 4) && (hdr == l.buf || ours(hdr));
}

std::pair<char*, size_t> std_string(uint64_t at) {  // the game's std::string: data (SSO < 0x10) / size +0x10 / cap +0x18
    uint64_t cap = rd<uint64_t>(at + 0x18), size = rd<uint64_t>(at + 0x10);
    char* p = cap >= 0x10 ? reinterpret_cast<char*>(rd<uint64_t>(at)) : reinterpret_cast<char*>(at);
    return {p, size};
}

// The resource name (res+0xd8, the cache key) decides: "..._hg.mbs" alias, "...00.mbs" main bank, else other.
int role_of(uint64_t res) {
    auto [k, n] = std_string(res + 0xd8);
    if (!k || n < 8) return kOther;
    const size_t t = std::strlen(kAliasTag);
    if (n >= t + 4 && strncasecmp(k + n - 4, ".mbs", 4) == 0 && strncasecmp(k + n - 4 - t, kAliasTag, t) == 0) return kAlias;
    if (strncasecmp(k + n - 6, "00.mbs", 6) == 0) return kMain;
    return kOther;
}

// What this resource shows: the headgear variant or the game's own bank. g_mu held.
bool want_variant(int kind, int role) {
    if (role == kAlias) return true;
    if (!g_per_player) return g_on[kind];
    if (role == kMain) return kind == 0 && g_env_fighter;
    return g_on[kind];
}

// An alias resource read the plain file (custom_colours' SetPath hook shortened res+0xb0): give the path its name back.
void restore_path(uint64_t res) {
    auto [k, kn] = std_string(res + 0xd8);  // the key may be the bare file name; the path keeps its directory
    auto [p, pn] = std_string(res + 0xb0);
    if (!k || !p) return;
    auto after_slash = [](const char* s, size_t n) {
        while (n > 0 && s[n - 1] != '/' && s[n - 1] != '\\') --n;
        return n;
    };
    const size_t ks = after_slash(k, kn), ps = after_slash(p, pn), len = ps + (kn - ks);
    const uint64_t cap = rd<uint64_t>(res + 0xb0 + 0x18);
    if (cap < 0x10 || len > cap) return;
    std::memmove(p + ps, k + ks, kn - ks);
    p[len] = 0;
    wr<uint64_t>(res + 0xb0 + 0x10, len);
}

// Replaces the call at 0x572c7b. buf = the loaded file, res = the MBS resource (r14).
DCP_SYSV void on_relocate(uint64_t buf, uint64_t res) {
    reinterpret_cast<Fn1>(g_base + kReloc)(buf);
    const uint8_t* b = reinterpret_cast<const uint8_t*>(buf);
    if (g_log) std::fprintf(stderr, "helmet_off: mbs loaded \"%.32s\" (resource %p)\n", reinterpret_cast<const char*>(b + 0x80),
                            reinterpret_cast<void*>(res));
    const int kind = kind_of(b);
    if (kind < 0) {
        for (LoadedHook h : g_hooks)
            if (uint64_t img = h(b, res)) return wr<uint64_t>(res + kResHeader, img);
        return;
    }
    std::lock_guard<std::mutex> lk(g_mu);
    for (size_t i = 0; i < g_live.size();)  // drop released resources (and an older entry for this one)
        if (g_live[i].res == res || !live_ok(g_live[i])) g_live.erase(g_live.begin() + long(i));
        else ++i;
    const int role = role_of(res);
    if (role == kAlias) restore_path(res);
    g_live.push_back({res, buf, kind, role});
    const bool want = want_variant(kind, role);
    auto [key, kn] = std_string(res + 0xd8);
    std::fprintf(stderr, "helmet_off: %.32s loaded as \"%.*s\" (resource %p, %zu bytes, %s)%s\n", stem(b), int(kn), key ? key : "",
                 reinterpret_cast<void*>(res), file_size(b), role == kAlias ? "per-player headgear alias" : role == kMain ? "main bank" : "other bank",
                 want ? "" : "; game's own headgear");
    if (!want) return;
    if (uint64_t img = image_for(b)) wr<uint64_t>(res + kResHeader, img);
}

void write_code(uint8_t* at, const uint8_t* bytes, size_t n) {  // patch sites are in the r-x text segment
    uint64_t lo = reinterpret_cast<uint64_t>(at) & ~0xfffull, hi = (reinterpret_cast<uint64_t>(at) + n + 0xfff) & ~0xfffull;
    mprotect(reinterpret_cast<void*>(lo), hi - lo, PROT_READ | PROT_WRITE | PROT_EXEC);
    std::memcpy(at, bytes, n);
    mprotect(reinterpret_cast<void*>(lo), hi - lo, PROT_READ | PROT_EXEC);  // x86: no instruction cache flush needed
}

uint8_t* alloc_near(uint64_t from, size_t size) {
    for (uint64_t a = (from + 0xffff) & ~0xffffull; a < from + (1ull << 30); a += 0x10000) {
        void* p = mmap(reinterpret_cast<void*>(a), size, PROT_READ | PROT_WRITE | PROT_EXEC,
                       MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
        if (p == MAP_FAILED) continue;
        if (p == reinterpret_cast<void*>(a)) return static_cast<uint8_t*>(p);
        munmap(p, size);  // pre-4.17 kernel: the address was only a hint
    }
    return nullptr;
}

}  // namespace

bool enabled(int game_class) {
    std::lock_guard<std::mutex> lk(g_mu);
    const int kind = kind_of_class(game_class);
    return kind >= 0 && g_on[kind];
}

// Live switch. A tracked resource is only touched while it still looks like the one we saw: its buffer pointer is
// unchanged, still a relocated bank of that class, and its header pointer is that buffer or one of our images. Resources
// the game released since are dropped from the list (their memory stays in the game's heap, so the reads are safe; a
// reused slot fails the checks).
void set_enabled(int game_class, bool on) {
    std::lock_guard<std::mutex> lk(g_mu);
    const int kind = kind_of_class(game_class);
    if (kind < 0) return;
    g_on[kind] = on;
    size_t done = 0;
    for (size_t i = 0; i < g_live.size();) {
        const Live l = g_live[i];
        const uint8_t* b = reinterpret_cast<const uint8_t*>(l.buf);
        if (!live_ok(l)) {
            g_live.erase(g_live.begin() + long(i));
            continue;
        }
        if (l.kind == kind && (!g_per_player || l.role == kOther)) {
            uint64_t want = on ? image_for(b) : l.buf;
            if (want) wr<uint64_t>(l.res + kResHeader, want), ++done;
        }
        ++i;
    }
    std::fprintf(stderr, "helmet_off: class %d %s (%zu loaded sprite bank(s) switched)\n", game_class, on ? "on" : "off", done);
}

void add_loaded_hook(LoadedHook hook) { g_hooks.push_back(hook); }

void set_per_player(bool on) {
    std::lock_guard<std::mutex> lk(g_mu);
    g_per_player = on;
    std::fprintf(stderr, "helmet_off: per-player headgear %s (alias \"<bank>%s.mbs\")\n", on ? "on" : "off", kAliasTag);
}

void install(uint8_t* base) {
    g_base = reinterpret_cast<uint64_t>(base);
    uint8_t want[5] = {0xe8};
    int32_t rel = int32_t(int64_t(kReloc) - int64_t(kSite + 5));
    std::memcpy(want + 1, &rel, 4);
    if (std::memcmp(base + kSite, want, 5) != 0 || base[kSite - 3] != 0x48 || base[kSite - 2] != 0x89 ||
        base[kSite - 1] != 0xdf) {  // mov rdi, rbx ; call 0x57a520
        std::fprintf(stderr, "helmet_off: unexpected bytes at eboot+0x%x; not installed\n", kSite);
        return;
    }
    uint8_t* page = alloc_near(g_base + 0x1400000, 0x1000);
    if (!page) { std::fprintf(stderr, "helmet_off: no relay memory near the image; not installed\n"); return; }
    uint8_t* p = page;
    const uint8_t mov_rsi_r14[] = {0x4c, 0x89, 0xf6};
    std::memcpy(p, mov_rsi_r14, 3), p += 3;
    *p++ = 0x48, *p++ = 0xb8;  // mov rax, on_relocate ; jmp rax
    uint64_t fn = reinterpret_cast<uint64_t>(&on_relocate);
    std::memcpy(p, &fn, 8), p += 8;
    *p++ = 0xff, *p++ = 0xe0;
    int64_t r = int64_t(page - (base + kSite + 5));
    if (r != int32_t(r)) { std::fprintf(stderr, "helmet_off: relay out of rel32 range; not installed\n"); return; }
    uint8_t call[5] = {0xe8};
    int32_t r32 = int32_t(r);
    std::memcpy(call + 1, &r32, 4);
    const char* env = std::getenv("DCP_HELMET_OFF");
    g_on[0] = g_env_fighter = env && *env && std::strcmp(env, "0") != 0;
    const char* lg = std::getenv("DCP_HELMET_OFF_LOG");
    g_log = lg && *lg && *lg != '0';
    write_code(base + kSite, call, 5);
    // Dev check of the live switch: DCP_HELMET_OFF_TOGGLE=a,b,... flips set_enabled at those vblanks.
    if (const char* t = std::getenv("DCP_HELMET_OFF_TOGGLE"); t && *t) {
        std::vector<uint64_t> at;
        for (const char* q = t; *q;) {
            char* e = nullptr;
            at.push_back(std::strtoull(q, &e, 10));
            q = *e ? e + 1 : e;
        }
        std::thread([at] {
            for (uint64_t v : at) {
                while (hle::vblank_count() < v) std::this_thread::sleep_for(std::chrono::milliseconds(2));
                set_enabled(0, !enabled(0));
                std::fprintf(stderr, "helmet_off: toggled at vblank %llu\n", (unsigned long long)hle::vblank_count());
            }
        }).detach();
    }
    std::fprintf(stderr, "helmet_off: installed (Fighter helmet %s; DCP_HELMET_OFF=1 or helmet_off::set_enabled)\n",
                 g_on[0] ? "OFF" : "on as usual");
}

}  // namespace dcp::helmet_off
