// Dev camp trigger, see dev_camp.h. Map: notes/map/camp_entry.md. Hook site and guard reads checked in the asm:
//   0x428f0d mov r14,rdi (Act) ; 0x428f17 call 0x58dbc0 (e8 a4 4c 16 00; rdi = Act, esi = 1, "state entered" test)
//   0x428f1c..0x428f38: eax = Act+0xec andn [0xc15b20+0x4c] ; test [0xc15b20+0xc], eax -> SetMode(4) (scene change)
//   0x9ffa0 IsHost: byte ps+0x168f0 == byte ps+0x168f1 ; 0x32250(gs, name, idx, u8, ptr) -> 0x30c70
//   Tutorial start 0x3a7cf6..0x3a7d0e: 0x32250([gamesys+0x80], "round/Tutorial.brb", -1, 0, 0)
//   Act mode = byte +0x5b (0x58da30 SetState level 0; mode table 0x753c80 entry 2 -> 0x428ef0), round = dword +0x108,
//   labyrinth flag = byte +0xa4 (0x4302d8).
#include "dev_camp.h"

#include <atomic>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include <windows.h>

#include "hle/hle.h"
#include "loader/hle.h"

namespace dcp::dev_camp {
namespace {

constexpr uint32_t kGameSys = 0xc1dc40, kMasks = 0xc15b20, kSetupScene = 0x32250;
constexpr uint32_t kGsPlat = 0x78, kGsServer = 0x80, kGsAct = 0x88;
constexpr uint32_t kActMode = 0x5b, kActRound = 0x108, kActFlags = 0xec, kActLab = 0xa4;
constexpr uint32_t kPsSlot = 0x168f0, kPsHost = 0x168f1;
constexpr int kTown = 9;
constexpr uint64_t kStaleVblanks = 300;  // a request not served within ~5 s (no mode-2 frame: menu, loading) is dropped

using SetupScene = DCP_SYSV void (*)(uint64_t gs, const char* name, int32_t idx, uint32_t flag, const void* ptr);

uint64_t g_base = 0;
char g_camp = 'A';
std::atomic<bool> g_pending{false};
std::atomic<uint64_t> g_pressed_at{0};
int32_t g_last_round = -100;
uint64_t g_auto_at = 0;  // DCP_DEV_CAMP_AT=<vblank>: request once at the first mode-2 frame from then (scripted tests)

template <class T> T rd(uint64_t a) {
    T v;
    std::memcpy(&v, reinterpret_cast<const void*>(a), sizeof v);
    return v;
}

bool readable(uint64_t a, size_t n) {
    if (a < 0x10000) return false;
    MEMORY_BASIC_INFORMATION mi;
    if (!VirtualQuery(reinterpret_cast<void*>(a), &mi, sizeof mi) || mi.State != MEM_COMMIT) return false;
    if (mi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) return false;
    return a + n <= reinterpret_cast<uint64_t>(mi.BaseAddress) + mi.RegionSize;
}

}  // namespace

void frame(uint64_t act) {  // from the relay of hle/camp_bots.cpp (0x428f17)
    const int32_t round = rd<int32_t>(act + kActRound);
    static int n = 0;
    if (++n % 30 == 0) flush_out();
    if (round != g_last_round) {
        std::fprintf(stderr, "[dev-camp] round %d (vblank %llu)%s\n", round,
                     (unsigned long long)dcp::hle::vblank_count_public(),
                     round >= 11 && round <= 13 ? " = camp" : round == kTown ? " = town" : "");
        g_last_round = round;
    }
    if (g_auto_at && dcp::hle::vblank_count_public() >= g_auto_at) {  // DCP_DEV_CAMP_AT: scripted stand-in for F8
        g_auto_at = 0;
        std::fprintf(stderr, "[dev-camp] DCP_DEV_CAMP_AT reached: ");
        request();
    }
    if (!g_pending.load(std::memory_order_acquire) || !g_pending.exchange(false)) return;

    const uint64_t now = dcp::hle::vblank_count_public(), at = g_pressed_at.load();
    const uint64_t gsys = rd<uint64_t>(g_base + kGameSys);
    const uint64_t ps = gsys ? rd<uint64_t>(gsys + kGsPlat) : 0;
    const uint64_t gs = gsys ? rd<uint64_t>(gsys + kGsServer) : 0;
    const uint8_t mode = rd<uint8_t>(act + kActMode), lab = rd<uint8_t>(act + kActLab);
    // as 0x428f1c..0x428f38: the "go" bit of a pending scene change, after the bit the game clears first
    const uint32_t flags = rd<uint32_t>(act + kActFlags);
    const uint32_t pending = flags & ~rd<uint32_t>(g_base + kMasks + 0x4c) & rd<uint32_t>(g_base + kMasks + 0xc);
    const bool ps_ok = ps && readable(ps + kPsSlot, 2);
    const uint8_t slot = ps_ok ? rd<uint8_t>(ps + kPsSlot) : 0xff, host = ps_ok ? rd<uint8_t>(ps + kPsHost) : 0xfe;

    const char* fail = nullptr;
    char why[160];
    if (now - at > kStaleVblanks) {
        std::snprintf(why, sizeof why, "request stale (F8 at vblank %llu, now %llu)", (unsigned long long)at,
                      (unsigned long long)now);
        fail = why;
    } else if (!gsys || rd<uint64_t>(gsys + kGsAct) != act) {
        std::snprintf(why, sizeof why, "Act 0x%llx is not [gamesys+0x88] (gamesys 0x%llx)", (unsigned long long)act,
                      (unsigned long long)gsys);
        fail = why;
    } else if (mode != 2) {
        std::snprintf(why, sizeof why, "Act mode %u (want 2)", mode);
        fail = why;
    } else if (round != kTown) {
        std::snprintf(why, sizeof why, "round %d (want %d = town)", round, kTown);
        fail = why;
    } else if (pending) {
        std::snprintf(why, sizeof why, "scene change pending (Act+0xec 0x%x)", flags);
        fail = why;
    } else if (lab) {
        std::snprintf(why, sizeof why, "Act+0xa4 = %u (labyrinth run flag)", lab);
        fail = why;
    } else if (!ps_ok) {
        std::snprintf(why, sizeof why, "no platform sys ([gamesys+0x78] = 0x%llx)", (unsigned long long)ps);
        fail = why;
    } else if (slot != host) {
        std::snprintf(why, sizeof why, "guest (ps+0x168f0 = %u, host +0x168f1 = %u); only host / offline", slot, host);
        fail = why;
    } else if (!gs) {
        std::snprintf(why, sizeof why, "no GameServer ([gamesys+0x80] = 0)");
        fail = why;
    }
    if (fail) {
        std::fprintf(stderr, "[dev-camp] guard failed: %s; request dropped\n", fail);
        return;
    }
    static char name[] = "round/Camp_A.brb";
    name[11] = g_camp;
    std::fprintf(stderr, "[dev-camp] guards ok (round %d, mode %u, slot %u = host %u); sending 0x32250(gs 0x%llx, \"%s\", -1, 0, "
                         "null)\n", round, mode, slot, host, (unsigned long long)gs, name);
    reinterpret_cast<SetupScene>(g_base + kSetupScene)(gs, name, -1, 0, nullptr);
    std::fprintf(stderr, "[dev-camp] request sent (expect round %d next)\n", 11 + (g_camp - 'A'));
}

void request() {
    g_pressed_at.store(dcp::hle::vblank_count_public());
    g_pending.store(true, std::memory_order_release);
    std::fprintf(stderr, "[dev-camp] F8 pressed (vblank %llu): Camp_%c requested, waiting for the next town frame\n",
                 (unsigned long long)g_pressed_at.load(), g_camp);
}

void install(uint8_t* base) {
    g_base = reinterpret_cast<uint64_t>(base);
    install_log(base);  // DCP_DEV_CAMP_LOG=1 only (dev_camp_log.cpp)
    if (const char* e = std::getenv("DCP_DEV_CAMP"); e && *e) {
        const char c = char(std::toupper(static_cast<unsigned char>(*e)));
        if ((c == 'A' || c == 'B' || c == 'C') && !e[1]) g_camp = c;
        else std::fprintf(stderr, "[dev-camp] DCP_DEV_CAMP=%s not A|B|C; using A\n", e);
    }
    if (const char* e = std::getenv("DCP_DEV_CAMP_AT"); e && *e) g_auto_at = std::strtoull(e, nullptr, 10);
    std::fprintf(stderr, "[dev-camp] F8 in town = round/Camp_%c.brb (DCP_DEV_CAMP=A|B|C)\n", g_camp);
}

}  // namespace dcp::dev_camp
