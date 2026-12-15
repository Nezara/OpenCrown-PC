// dcp_run <eboot.bin> [--dry] [--input script.txt] [--frames N] [--render] [--window] [--fullscreen] [--size WxH] [--shot out.png] [--renderer auto|gpu|gl]: load the user's eboot (and its sce_module/libc.prx, if present) into this process,
// relocate, bind imports to the user's libc exports, HLE shims or logging stubs, and (without --dry) run libc's
// module_start and the eboot entry until the first fault / exit, reporting where and why.
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <algorithm>
#include <map>
#include <utility>
#include <vector>
#include <string>

#include <windows.h>

#include "hle/hle.h"
#include "hle/ime.h"
#include "hle/net_trace.h"
#include "hle/own_camera.h"
#include "hle/confirm_button.h"
#include "hle/helmet_off.h"
#include "hle/custom_colours.h"
#include "hle/camp_bots.h"
#include "hle/weapon_transmog.h"
#include "hle/skip_offers.h"
#include "loader/cpu_compat.h"
#include "loader/elf.h"
#include "loader/hle.h"
#include "render/capture.h"
#include "render/element_swap.h"
#include "render/sprite_sheet.h"
#ifdef DCP_HAVE_RENDER
#include "../common/input_defaults.h"
#include "render_loop.h"
#ifdef DCP_DEV_CAPTURE
#include "dev_camp.h"
#endif
#include "sdl_audio.h"
#include "sdl_input.h"
#endif

using namespace dcp::loader;

namespace {

struct Loaded { std::string name; ElfInfo info; Image img; std::vector<uint8_t> elf; };
std::vector<Loaded*> g_mods;  // [0] = eboot

const char* reloc_name(uint32_t t) {
    switch (t) {
    case kRRelative: return "RELATIVE";
    case kR64: return "64";
    case kRGlobDat: return "GLOB_DAT";
    case kRJumpSlot: return "JUMP_SLOT";
    case kRDtpMod64: return "DTPMOD64";
    case kRDtpOff64: return "DTPOFF64";
    default: return "?";
    }
}

[[noreturn]] void finish(int code) {
    std::fflush(stdout);
    std::fflush(stderr);
    TerminateProcess(GetCurrentProcess(), UINT(code));  // game threads may hold locks; skip CRT/DLL teardown
    for (;;) {}
}

void print_addr(const char* what, uint64_t a) {
    for (const Loaded* m : g_mods) {
        uint64_t b = reinterpret_cast<uint64_t>(m->img.base);
        if (a >= b && a < b + m->img.size) {
            std::fprintf(stderr, "%s %s+0x%llx", what, m->name.c_str(), (unsigned long long)(a - b));
            return;
        }
    }
    std::string stub;
    if (stub_name_at(a, &stub)) std::fprintf(stderr, "%s stub %s", what, stub.c_str());
    else std::fprintf(stderr, "%s host 0x%llx", what, (unsigned long long)a);
}

// Probes (DCP_PROBE=258e0,53c9b0*,...: hex eboot-relative vaddrs): an int3 on the first byte. A hit
// logs the address, the frame clock, rdi/rsi (as a string when they point at text) and the caller. Plain entries fire
// once; entries ending in '*' log every hit (re-armed after a single step; hits on other threads in that window are
// missed). Debug aid only.
struct Probe { uint64_t addr; uint8_t orig; bool every = false; std::atomic<bool> hit{false}; };
thread_local uint64_t t_rearm = 0;
Probe g_probes[64];
int g_nprobes = 0;
SRWLOCK g_probe_lock = SRWLOCK_INIT;

void patch_byte(uint64_t a, uint8_t v) {
    DWORD old;
    VirtualProtect(reinterpret_cast<void*>(a), 1, PAGE_EXECUTE_READWRITE, &old);
    *reinterpret_cast<volatile uint8_t*>(a) = v;
    VirtualProtect(reinterpret_cast<void*>(a), 1, old, &old);
    FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<void*>(a), 1);
}

void install_probes(uint64_t base) {
    const char* env = std::getenv("DCP_PROBE");
    for (const char* p = env; p && *p && g_nprobes < 64;) {
        char* end = nullptr;
        uint64_t off = std::strtoull(p, &end, 16);
        if (end == p) break;
        Probe& pr = g_probes[g_nprobes++];
        pr.addr = base + off;
        if (*end == '*') pr.every = true, ++end;
        pr.orig = *reinterpret_cast<uint8_t*>(pr.addr);
        patch_byte(pr.addr, 0xCC);
        p = *end == ',' ? end + 1 : end;
    }
    if (g_nprobes) std::fprintf(stderr, "dcp_run: %d probes armed\n", g_nprobes);
}

std::string text_at(uint64_t a) {  // printable ASCII string at a readable address, else ""
    MEMORY_BASIC_INFORMATION mi;
    if (a < 0x10000 || !VirtualQuery(reinterpret_cast<void*>(a), &mi, sizeof mi) || mi.State != MEM_COMMIT ||
        (mi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) || a + 64 > reinterpret_cast<uint64_t>(mi.BaseAddress) + mi.RegionSize)
        return "";
    std::string r;
    for (const char* p = reinterpret_cast<const char*>(a); *p && r.size() < 48; ++p) {
        if (*p < 0x20 || *p > 0x7e) return "";
        r += *p;
    }
    return r.size() >= 2 ? " '" + r + "'" : "";
}

bool handle_probe(CONTEXT* c) {
    uint64_t at = c->Rip;  // Windows x64 reports the int3 address itself
    for (int i = 0; i < g_nprobes; ++i) {
        Probe& pr = g_probes[i];
        if (pr.addr != at) continue;
        AcquireSRWLockExclusive(&g_probe_lock);
        if (*reinterpret_cast<volatile uint8_t*>(at) == 0xCC && (pr.every || !pr.hit.exchange(true))) {
            patch_byte(pr.addr, pr.orig);
            uint64_t ret = *reinterpret_cast<uint64_t*>(c->Rsp);
            std::fprintf(stderr, "PROBE eboot+0x%llx vblank %llu thread %lu rdi=%llx%s rsi=%llx%s",
                         (unsigned long long)(at - reinterpret_cast<uint64_t>(g_mods[0]->img.base)),
                         (unsigned long long)dcp::hle::vblank_count_public(), GetCurrentThreadId(), c->Rdi,
                         text_at(c->Rdi).c_str(), c->Rsi, text_at(c->Rsi).c_str());
            print_addr(" ret", ret);
            std::fprintf(stderr, "\n");
            if (pr.every) t_rearm = pr.addr, c->EFlags |= 0x100;  // trap after one instruction, then re-arm
        }
        ReleaseSRWLockExclusive(&g_probe_lock);
        return true;
    }
    return false;
}

LONG CALLBACK on_fault(EXCEPTION_POINTERS* ep) {
    DWORD code = ep->ExceptionRecord->ExceptionCode;
    if (code == EXCEPTION_BREAKPOINT && g_nprobes && handle_probe(ep->ContextRecord)) return EXCEPTION_CONTINUE_EXECUTION;
    if (code == EXCEPTION_SINGLE_STEP && t_rearm) {
        AcquireSRWLockExclusive(&g_probe_lock);
        patch_byte(t_rearm, 0xCC);
        ReleaseSRWLockExclusive(&g_probe_lock);
        t_rearm = 0;
        return EXCEPTION_CONTINUE_EXECUTION;
    }
    switch (code) {
    case EXCEPTION_ACCESS_VIOLATION: case EXCEPTION_ILLEGAL_INSTRUCTION: case EXCEPTION_PRIV_INSTRUCTION:
    case EXCEPTION_INT_DIVIDE_BY_ZERO: case EXCEPTION_STACK_OVERFLOW: case EXCEPTION_BREAKPOINT:
    case EXCEPTION_DATATYPE_MISALIGNMENT: case EXCEPTION_IN_PAGE_ERROR: break;
    default: return EXCEPTION_CONTINUE_SEARCH;
    }
    CONTEXT* c = ep->ContextRecord;
    std::fprintf(stderr, "\nFAULT 0x%08lx (thread %lu)", code, GetCurrentThreadId());
    print_addr(" at", c->Rip);
    if (code == EXCEPTION_ACCESS_VIOLATION && ep->ExceptionRecord->NumberParameters >= 2) {
        static const char* kind[] = {"read", "write", "?", "?", "?", "?", "?", "?", "exec"};
        ULONG_PTR k = ep->ExceptionRecord->ExceptionInformation[0];
        std::fprintf(stderr, " (%s of 0x%llx)", k <= 8 ? kind[k] : "?",
                     (unsigned long long)ep->ExceptionRecord->ExceptionInformation[1]);
    }
    std::fprintf(stderr, "\n  bytes:");
    MEMORY_BASIC_INFORMATION mi;
    if (VirtualQuery(reinterpret_cast<void*>(c->Rip), &mi, sizeof mi) && mi.State == MEM_COMMIT &&
        !(mi.Protect & (PAGE_NOACCESS | PAGE_GUARD)))
        for (int i = 0; i < 16; ++i) std::fprintf(stderr, " %02x", reinterpret_cast<const uint8_t*>(c->Rip)[i]);
    std::fprintf(stderr, "\n  rax=%llx rbx=%llx rcx=%llx rdx=%llx rsi=%llx rdi=%llx\n  rbp=%llx rsp=%llx r8=%llx r9=%llx "
                         "r12=%llx r13=%llx r14=%llx r15=%llx\n",
                 c->Rax, c->Rbx, c->Rcx, c->Rdx, c->Rsi, c->Rdi, c->Rbp, c->Rsp, c->R8, c->R9, c->R12, c->R13, c->R14, c->R15);
    // Frame-pointer walk: the game is built with rbp frames (push rbp; mov rbp, rsp).
    uint64_t bp = c->Rbp;
    for (int i = 0; i < 16 && bp && !(bp & 7); ++i) {
        if (!VirtualQuery(reinterpret_cast<void*>(bp), &mi, sizeof mi) || mi.State != MEM_COMMIT) break;
        uint64_t ret = reinterpret_cast<uint64_t*>(bp)[1];
        print_addr("  caller", ret);
        std::fprintf(stderr, "\n");
        bp = reinterpret_cast<uint64_t*>(bp)[0];
    }
    auto calls = recent_unimpl_calls();
    std::fprintf(stderr, "  last %zu stub calls (oldest first):\n", calls.size());
    for (const auto& s : calls) std::fprintf(stderr, "    %s\n", s.c_str());
    finish(3);
}

void on_exit(int status) {
    std::fprintf(stderr, "game exited (%d); last stub calls:\n", status);
    for (const auto& s : recent_unimpl_calls()) std::fprintf(stderr, "    %s\n", s.c_str());
    finish(status & 0xFF);
}

DCP_SYSV void on_exit_sysv(int status) { on_exit(status); }
DCP_SYSV void game_exit_cb() { std::fprintf(stderr, "game exit callback called\n"); }

// PS4 entry: rdi -> {int argc; u32 pad; char* argv[]...}, rsi -> exit/atexit callback (see README for the guesses).
struct EntryParams { int32_t argc; uint32_t pad; const char* argv[4]; };
EntryParams g_params;
uint64_t g_entry, g_libc_start;

DWORD WINAPI game_thread(LPVOID) {
    if (g_libc_start) {  // module_start(argc, argv, callback): runs libc's preinit/init arrays (guess: args unused)
        using Start = DCP_SYSV int (*)(uint64_t, void*, void*);
        int r = reinterpret_cast<Start>(g_libc_start)(0, nullptr, nullptr);
        std::fprintf(stderr, "libc module_start -> %d\n", r);
    }
    using Entry = DCP_SYSV void (*)(EntryParams*, void (*)());
    reinterpret_cast<Entry>(g_entry)(&g_params, reinterpret_cast<void (*)()>(&game_exit_cb));
    std::fprintf(stderr, "entry returned\n");
    return 0;
}

Loaded* load(const std::string& path, const std::string& name) {
    std::ifstream f(path, std::ios::binary);
    if (!f) throw std::runtime_error("cannot open " + path);
    Loaded* m = new Loaded{name, {}, {}, {}};
    m->elf = unwrap_self({std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>()});
    m->info = parse_elf(m->elf);
    g_mods.push_back(m);
    return m;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::fprintf(stderr, "usage: dcp_run <eboot.bin> [--dry] [--input script.txt] [--frames N]\n"
                             "               [--render] [--window] [--fullscreen] [--size WxH] [--4k]\n"
                             "               [--shot out.png] [--shots N=a.png,M=b.png] [--renderer auto|gpu|gl]\n"
                             "               [--vsync] [--fsr] [--sharpen S] [--scale S|window]\n"
                             "  --render: replay the game's frames (hidden window); --window shows them;\n"
                             "  --renderer: auto = SDL GPU (Vulkan / D3D12), OpenGL if that fails (default; env\n"
                             "  DCP_RENDERER when the argument is absent); gpu = SDL GPU or fail; gl = OpenGL 3.3\n"
                             "  --fullscreen: borderless desktop fullscreen (implies --window); --size: window size (1280x720)\n"
                             "  --4k: PS4 Pro mode, the game renders at 3840x2160\n"
                             "  --vsync: vsync presents; on a ~60 Hz display the game's frame clock follows the display\n"
                             "  --fsr: FSR 1 upscale (SDL GPU) when the window is larger than the picture; --sharpen S:\n"
                             "  FSR 1 RCAS sharpening at any size (SDL GPU), S in stops: 0 = sharpest, each +1 halves it\n"
                             "  --scale: render at S x the game's resolution (0.25..4), or 'window' = the window's size\n"
                             "  --shot writes the frame at vblank --frames N and exits; --shots several (vblank=path)\n"
                             "  user dir (input.ini, saves/): %%USERPROFILE%%/Documents/Dragons Crown Pro (DCP_USER_DIR\n"
                             "  overrides; DCP_SAVE_ROOT overrides the saves folder alone)\n");
        return 2;
    }
    bool dry = false;
    std::string input_path;
    uint64_t max_frames = 0;
    bool render = false, window = false, fullscreen = false, neo = false, vsync = false, fsr = false;
    float sharpness = -1;  // --sharpen (off)
    float scale = 1;       // --scale
    bool scale_window = false;
    int width = 1280, height = 720;
    std::string shot, renderer;
    std::vector<std::pair<uint64_t, std::string>> shots;
    for (int i = 2; i < argc; ++i) {
        if (std::strcmp(argv[i], "--dry") == 0) dry = true;
        else if (std::strcmp(argv[i], "--input") == 0 && i + 1 < argc) input_path = argv[++i];
        else if (std::strcmp(argv[i], "--frames") == 0 && i + 1 < argc) max_frames = std::strtoull(argv[++i], nullptr, 10);
        else if (std::strcmp(argv[i], "--render") == 0) render = true;
        else if (std::strcmp(argv[i], "--window") == 0) render = window = true;
        else if (std::strcmp(argv[i], "--fullscreen") == 0) render = window = fullscreen = true;
        else if (std::strcmp(argv[i], "--4k") == 0) neo = true;
        else if (std::strcmp(argv[i], "--vsync") == 0) vsync = true;
        else if (std::strcmp(argv[i], "--fsr") == 0) fsr = true;
        else if (std::strcmp(argv[i], "--scale") == 0 && i + 1 < argc) {
            ++i;
            if (std::strcmp(argv[i], "window") == 0) {
                scale_window = true;
            } else {
                scale = std::strtof(argv[i], nullptr);
                if (!(scale >= 0.25f && scale <= 4)) {
                    std::fprintf(stderr, "dcp_run: bad --scale (0.25..4 or window)\n");
                    return 2;
                }
            }
        }
        else if (std::strcmp(argv[i], "--sharpen") == 0 && i + 1 < argc) {
            sharpness = std::strtof(argv[++i], nullptr);
            if (!(sharpness >= 0 && sharpness <= 4)) {
                std::fprintf(stderr, "dcp_run: bad --sharpen (0..4)\n");
                return 2;
            }
        }
        else if (std::strcmp(argv[i], "--renderer") == 0 && i + 1 < argc) {
            renderer = argv[++i];
            if (renderer != "auto" && renderer != "gpu" && renderer != "gl") {
                std::fprintf(stderr, "dcp_run: bad --renderer (auto, gpu or gl)\n");
                return 2;
            }
        }
        else if (std::strcmp(argv[i], "--size") == 0 && i + 1 < argc) {
            if (std::sscanf(argv[++i], "%dx%d", &width, &height) != 2 || width < 320 || height < 180 || width > 16384 ||
                height > 16384) {
                std::fprintf(stderr, "dcp_run: bad --size (WxH, e.g. 1920x1080)\n");
                return 2;
            }
        }
        else if (std::strcmp(argv[i], "--shot") == 0 && i + 1 < argc) render = true, shot = argv[++i];
        else if (std::strcmp(argv[i], "--shots") == 0 && i + 1 < argc) {
            render = true;
            std::string l = argv[++i];
            for (size_t p = 0; p < l.size();) {
                size_t c = l.find(',', p), colon = l.find('=', p);
                if (c == std::string::npos) c = l.size();
                if (colon == std::string::npos || colon > c) { std::fprintf(stderr, "dcp_run: bad --shots\n"); return 2; }
                shots.emplace_back(std::strtoull(l.substr(p, colon - p).c_str(), nullptr, 10), l.substr(colon + 1, c - colon - 1));
                p = c + 1;
            }
        }        else {
            std::fprintf(stderr, "dcp_run: unknown argument '%s'\n", argv[i]);
            return 2;
        }
    }
    try {
        std::string eboot_path = argv[1];
        size_t slash = eboot_path.find_last_of("/\\");
        std::string dir = slash == std::string::npos ? "." : eboot_path.substr(0, slash);
        Loaded* eb = load(eboot_path, "eboot");
        // The user's own libc.prx (decrypted like the eboot) provides libc; without it libc imports stay stubs.
        std::string libc_path = dir + "/sce_module/libc.prx";
        Loaded* libc = GetFileAttributesA(libc_path.c_str()) != INVALID_FILE_ATTRIBUTES ? load(libc_path, "libc") : nullptr;

        eb->img = map_image(eb->info, eb->elf);
        if (libc) libc->img = map_image(libc->info, libc->elf, 0);
        for (Loaded* m : g_mods) {
            if (m->info.tls.memsz)
                m->img.tls_modid = dcp::hle::add_tls_module(m->img.base + m->info.tls.vaddr, m->info.tls.filesz,
                                                            m->info.tls.memsz, m->info.tls_align);
            if (m == eb) continue;
            std::map<std::string, uint64_t> exports;  // global / weak defined "nid#lib#mod" symbols
            for (const Symbol& s : m->info.syms)
                if (s.shndx && s.name.find('#') != std::string::npos && ((s.info >> 4) == 1 || (s.info >> 4) == 2))
                    exports[s.name.substr(0, s.name.find('#'))] = reinterpret_cast<uint64_t>(m->img.base) + s.value;
            add_module_exports(exports);
        }
        dcp::hle::Config cfg;
        cfg.app0 = dir;
        dcp::render::element_swap_init(dir);
        {  // Custom Sprite sheets: <folder of this exe>/CustomSprite/<Class>/
            wchar_t wb[MAX_PATH * 4];
            const DWORD wn = GetModuleFileNameW(nullptr, wb, DWORD(std::size(wb)));
            std::wstring w(wb, wn);
            w = w.substr(0, w.find_last_of(L"\\/"));
            std::string root(size_t(WideCharToMultiByte(CP_UTF8, 0, w.c_str(), int(w.size()), nullptr, 0, nullptr, nullptr)), ' ');
            WideCharToMultiByte(CP_UTF8, 0, w.c_str(), int(w.size()), root.data(), int(root.size()), nullptr, nullptr);
            dcp::render::sprite_sheet_init(dir, root);
        }
        cfg.proc_param = eb->info.proc_param ? reinterpret_cast<uint64_t>(eb->img.base) + eb->info.proc_param : 0;
        cfg.eboot_base = reinterpret_cast<uint64_t>(eb->img.base);
        cfg.on_exit = &on_exit;
        cfg.save_root = dcp::hle::default_save_root();
        if (!shot.empty()) shots.emplace_back(max_frames, shot);
        std::sort(shots.begin(), shots.end());
        cfg.max_frames = render && !shots.empty() ? 0 : max_frames;
        cfg.neo = neo;  // with shots the render loop decides when to stop
        if (!input_path.empty()) {
            std::ifstream in(input_path, std::ios::binary);
            if (!in) throw std::runtime_error("cannot open input script " + input_path);
            cfg.input_script.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
            if (cfg.input_script.empty()) cfg.input_script = "\n";  // empty file = explicit idle script
        }
        dcp::hle::register_all(cfg);
        if (!libc) register_hle("libc", "exit", reinterpret_cast<void*>(&on_exit_sysv));

        Binder binder;
        RelocStats rs;
        for (Loaded* m : g_mods) {  // order does not matter: every export is known before relocation
            RelocStats r = relocate(m->img, m->info, [&](const Symbol& s) { return binder.resolve(s); });
            for (auto [t, n] : r.by_type) rs.by_type[t] += n;
            for (auto [t, n] : r.unsupported) rs.unsupported[t] += n;
            protect_image(m->img, m->info);
        }
        binder.finalize();

        const BindStats& bs = binder.stats();
        std::string rel;
        for (auto [t, n] : rs.by_type) rel += std::string(rel.empty() ? "" : " ") + reloc_name(t) + "=" + std::to_string(n);
        for (auto [t, n] : rs.unsupported) rel += " UNSUPPORTED(" + std::to_string(t) + ")=" + std::to_string(n);
        for (Loaded* m : g_mods)
            std::printf("%s: base 0x%llx, %zu segments, image 0x%llx, tls 0x%llx\n", m->name.c_str(),
                        (unsigned long long)reinterpret_cast<uint64_t>(m->img.base), m->info.load.size(),
                        (unsigned long long)m->img.size, (unsigned long long)m->info.tls.memsz);
        std::printf("relocs: %s; imports: %zu module exports + %zu hle + %zu stubs + %zu data, %zu unknown NIDs; "
                    "entry eboot+0x%llx\n",
                    rel.c_str(), bs.exported, bs.hle, bs.stubs, bs.data, bs.unknown, (unsigned long long)eb->info.entry);
        if (dry) return rs.unsupported.empty() ? 0 : 1;  // unknown NIDs are expected (unnamed NpToolkit2 C++ API)

        const cpu_compat::Cpu cpu = cpu_compat::detect();
        std::printf("cpu: %s (avx %d, movbe %d, bmi1 %d, lzcnt %d)\n", cpu.brand.c_str(), cpu.avx, cpu.movbe, cpu.bmi1,
                    cpu.lzcnt);
        if (!cpu.avx)
            throw std::runtime_error("this CPU has no AVX (or Windows has it turned off); the game needs AVX: an Intel "
                                     "Core 2nd generation (Sandy Bridge) / AMD FX or newer");
        std::fflush(stdout);
        g_params = {1, 0, {"eboot.bin", nullptr, nullptr, nullptr}};
        g_entry = reinterpret_cast<uint64_t>(eb->img.base) + eb->info.entry;
        if (libc) g_libc_start = reinterpret_cast<uint64_t>(libc->img.base) + libc->info.entry;
        AddVectoredExceptionHandler(1, on_fault);
        install_probes(reinterpret_cast<uint64_t>(eb->img.base));
        dcp::skip_offers::install(eb->img.base);  // story / tutorial skip questions for every new hero (skip_offers.h)
        dcp::confirm_button::install(eb->img.base);  // DCP_CONFIRM=circle: Japanese button layout (confirm_button.h)
        dcp::net_trace::install(eb->img.base);    // $DCP_NET_TRACE only: online session trace (net_trace.h)
        dcp::own_camera::install(eb->img.base);   // separate cameras online; DCP_OWN_CAMERA=0 off when hosting (own_camera.h)
        dcp::helmet_off::install(eb->img.base);   // experimental: DCP_HELMET_OFF=1 Fighter without helmet (helmet_off.h)
        {
            dcp::custom_colours::Looks looks;
            looks.key = &dcp::render::element_swap_plan_key;
            looks.prepare = &dcp::render::element_swap_prepare;
            looks.ready = &dcp::render::element_swap_ready;
            looks.sprite_prepare = &dcp::render::sprite_sheet_prepare;
            looks.sprite_state = &dcp::render::sprite_sheet_state;
            dcp::custom_colours::install(eb->img.base, &dcp::render::element_swap_set_custom, looks);  // experimental: Customize (custom_colours.h)
        }
        dcp::weapon_transmog::install(eb->img.base);  // experimental: weapon looks, after Customize (weapon_transmog.h)
#if defined(DCP_DEV_CAPTURE) && defined(DCP_HAVE_RENDER)
        dcp::dev_camp::install(eb->img.base);  // dev builds only: F8 in town starts a camp round (dev_camp.h)
        dcp::camp_bots::install(eb->img.base, &dcp::dev_camp::frame);
#else
        dcp::camp_bots::install(eb->img.base);  // NPC allies cook in the camp; DCP_BOT_COOK=0 off (camp_bots.h)
#endif
#ifndef DCP_HAVE_RENDER
        if (render) throw std::runtime_error("--render needs a build with SDL3 (DCP_SDL3_DIR)");
#else
        if (render && !dcp::render::install_hooks(eb->img.base)) throw std::runtime_error("render hooks failed");
        if (render && window && !std::getenv("DCP_NO_AUDIO")) install_sdl_audio();  // before the game thread (sink swap)
        SdlInputPump* input = nullptr;  // live input only in a visible window without --input (scripted runs stay deterministic)
        std::string input_dir;
        {
            std::string dir = dcp::hle::default_save_root();  // ...\Dragons Crown Pro\saves -> its parent
            const char* user = std::getenv("DCP_USER_DIR");
            input_dir = user && *user ? dcp::user_dir() : dir.substr(0, dir.find_last_of("/\\"));
        }
        if (render && window && input_path.empty()) input = install_sdl_input(input_dir);
        if (input) dcp::hle::ime_set_host(true);  // the render loop draws the name-entry box (ime_box.h)
#endif
        // Last of the code patches (a site whose bytes another patch changed is skipped): MOVBE / BMI1 / LZCNT on CPUs
        // without them (cpu_compat.h; bug report 33)
        cpu_compat::install(eb->img.base, cpu_compat::kEboot, cpu);
        if (libc) cpu_compat::install(libc->img.base, cpu_compat::kLibc, cpu);
        // Own thread so the game gets a large stack (PS4 main thread: guess 8 MiB; 16 MiB here), fully committed: game
        // code has no stack probes, so frames > 4 KiB would skip the Windows guard page.
        HANDLE t = CreateThread(nullptr, 16u << 20, game_thread, nullptr, 0, nullptr);
        if (!t) throw std::runtime_error("CreateThread failed");
#ifdef DCP_HAVE_RENDER
        if (render) {
            RenderOptions ro;
            ro.window = window;
            ro.fullscreen = fullscreen;
            ro.width = width, ro.height = height;
            ro.shots = shots;
            ro.input = input;
            ro.input_dir = input_dir;
            if (renderer.empty()) {  // DCP_RENDERER only when --renderer is absent
                const char* e = std::getenv("DCP_RENDERER");
                renderer = e && *e ? e : "auto";
            }
            ro.renderer = renderer;
            ro.vsync = vsync, ro.fsr = fsr, ro.sharpness = sharpness;
            ro.scale = scale, ro.scale_window = scale_window;
            ro.game_w = neo ? 3840 : 1920, ro.game_h = neo ? 2160 : 1080;
            finish(run_render_loop(ro, t, &finish));
        }
#endif
        WaitForSingleObject(t, INFINITE);
        finish(0);
    } catch (const std::exception& e) {
        std::fprintf(stderr, "dcp_run: %s\n", e.what());
        return 1;
    }
}
