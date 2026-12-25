// UPnP IGD port mapping (upnp.h).
#include "net/upnp.h"

#include "net/sock.h"

#include <cctype>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <thread>

#include <miniupnpc.h>
#include <upnpcommands.h>
#include <upnperrors.h>

#include "net/carrier.h"

namespace dcp::net::upnp {
namespace {

struct Igd {
    UPNPUrls urls{};
    IGDdatas data{};
    char lan[64] = {};
    char wan[64] = {};
    bool ok = false;
    int kind = 0;  // UPNP_GetValidIGD result
    ~Igd() {
        if (ok) FreeUPNPUrls(&urls);
    }
};

bool find_igd(Igd* g, std::string* why) {
    if (!sock::startup()) {
        *why = "socket setup (WSAStartup) failed";
        return false;
    }
    int err = 0;
    UPNPDev* devs = upnpDiscover(kDiscoverMs, nullptr, nullptr, 0 /*UPNP_LOCAL_PORT_ANY*/, 0, 2, &err);
    if (!devs) {
        *why = "no UPnP device answered (router has UPnP off or none on this network)";
        return false;
    }
    g->kind = UPNP_GetValidIGD(devs, &g->urls, &g->data, g->lan, sizeof g->lan, g->wan, sizeof g->wan);
    freeUPNPDevlist(devs);
    if (g->kind == 0) {
        *why = "UPnP device found but no Internet Gateway Device";
        return false;
    }
    g->ok = true;
    if (g->kind == 3) {
        *why = "the gateway reports it is not connected";
        return false;
    }
    if (g->kind == 4) {
        *why = "UPnP device is not a recognised IGD";
        return false;
    }
    char ext[40] = {};
    if (UPNP_GetExternalIPAddress(g->urls.controlURL, g->data.first.servicetype, ext) == 0 && ext[0])
        std::snprintf(g->wan, sizeof g->wan, "%s", ext);
    return true;
}

// Adds local `port` (UDP); tries the same external port, then a few others on a conflict; falls back to a permanent
// lease if the router only supports those (UPnP error 725). Returns the external port or 0.
uint16_t add_mapping(Igd& g, uint16_t port, int lease_s, std::string* why) {
    char in[8];
    std::snprintf(in, sizeof in, "%u", port);
    char lease[16];
    for (int k = 0; k < 5; ++k) {
        uint16_t ext = uint16_t(port + k);
        char ex[8];
        std::snprintf(ex, sizeof ex, "%u", ext);
        // Another PC behind this router may already own the port (two players in one home). Some routers replace
        // that mapping instead of answering 718, which leaves both PCs advertising one ip:port; skip it instead.
        char cl[16] = {}, cp[6] = {}, desc[80] = {}, en[4] = {}, dur[16] = {};
        if (UPNP_GetSpecificPortMappingEntry(g.urls.controlURL, g.data.first.servicetype, ex, "UDP", nullptr, cl, cp, desc,
                                             en, dur) == 0 &&
            (std::strcmp(cl, g.lan) != 0 || std::strcmp(cp, in) != 0)) {
            *why = "UDP " + std::string(ex) + " already mapped to " + cl + ":" + cp;
            continue;
        }
        int r = -1;
        for (int attempt = 0; attempt < 2; ++attempt) {
            std::snprintf(lease, sizeof lease, "%d", attempt ? 0 : lease_s);
            r = UPNP_AddPortMapping(g.urls.controlURL, g.data.first.servicetype, ex, in, g.lan, "OpenCrown", "UDP",
                                    nullptr, lease);
            if (r != 725) break;  // OnlyPermanentLeasesSupported -> retry with lease 0
        }
        if (r == 0) return ext;
        const char* s = strupnperror(r);
        *why = "AddPortMapping failed: " + std::to_string(r) + (s ? std::string(" ") + s : std::string());
        if (r != 718 && r != 727) break;  // ConflictInMappingEntry / ExternalPortOnlySupportsWildcard: try next port
    }
    return 0;
}

void del_mapping(Igd& g, uint16_t ext) {
    char ex[8];
    std::snprintf(ex, sizeof ex, "%u", ext);
    UPNP_DeletePortMapping(g.urls.controlURL, g.data.first.servicetype, ex, "UDP", nullptr);
}

std::string mapped_message(const Igd& g, uint16_t ext, uint16_t port) {
    return "mapped " + std::string(g.wan) + ":" + std::to_string(ext) + " -> " + g.lan + ":" + std::to_string(port) +
           (g.kind == 2 ? " (router WAN address is private: double NAT/CGNAT)" : "");
}

// The router calls, on the worker thread only. The router found is kept for later sockets (every room binds a new
// one): mapping again is then one request, not a new search.
Igd* g_igd = nullptr;
MapResult real_map(uint16_t port) {
    MapResult r;
    for (int pass = 0; pass < 2; ++pass) {
        const bool fresh = !g_igd;
        if (fresh) {
            auto* g = new Igd;
            if (!find_igd(g, &r.message)) {
                delete g;
                r.no_router = true;
                return r;
            }
            g_igd = g;
        } else {
            char ext[40] = {};  // the WAN address may have changed since the search
            if (UPNP_GetExternalIPAddress(g_igd->urls.controlURL, g_igd->data.first.servicetype, ext) == 0 && ext[0])
                std::snprintf(g_igd->wan, sizeof g_igd->wan, "%s", ext);
        }
        r.ext_port = add_mapping(*g_igd, port, kLeaseSeconds, &r.message);
        if (r.ext_port) {
            r.ext_ip = g_igd->wan, r.message = mapped_message(*g_igd, r.ext_port, port);
            return r;
        }
        if (fresh) break;
        delete g_igd;  // the router we knew refused: search again once
        g_igd = nullptr;
    }
    return r;
}
void real_unmap(uint16_t ext) {
    if (g_igd) del_mapping(*g_igd, ext);
}

// Game-side mapping state (one P2P socket in practice; the hook keeps the latest). One worker thread does all router
// calls; the hook only says what is wanted and returns, so closing a socket never waits for a search (~8 s when no
// router answers).
constexpr uint64_t kNoRouterMs = 10 * 60 * 1000;  // a search that found no usable router is not repeated this long
std::mutex g_mu;
std::condition_variable g_cv;
Status g_status;
Backend g_backend;
uint16_t g_want = 0;  // local port to map, 0 = none
uint64_t g_gen = 0;   // counts hook calls
bool g_quit = false;
std::thread g_worker;
bool g_no_router = false;
std::chrono::steady_clock::time_point g_no_router_at;
std::string g_no_router_msg;

void worker() {
    std::unique_lock<std::mutex> lk(g_mu);
    uint64_t seen = 0;
    uint16_t local = 0, ext = 0;  // the mapping we hold
    for (;;) {
        auto changed = [&] { return g_quit || g_gen != seen; };
        if (!ext) {
            g_cv.wait(lk, changed);
        } else if (!g_cv.wait_for(lk, std::chrono::seconds(kLeaseSeconds / 2), changed)) {  // renew at half-life
            Backend be = g_backend;
            lk.unlock();
            MapResult r = be.map(local);
            lk.lock();
            if (!r.ext_port) std::fprintf(stderr, "UPNP renew failed: %s\n", r.message.c_str());
            continue;
        }
        seen = g_gen;
        const uint16_t want = g_quit ? 0 : g_want;
        Backend be = g_backend;
        MapResult r;
        bool search = want != 0;
        if (want && g_no_router && std::chrono::steady_clock::now() - g_no_router_at < std::chrono::milliseconds(kNoRouterMs))
            search = false, r.message = g_no_router_msg + "; not searched again";
        lk.unlock();
        if (ext) {
            be.unmap(ext);
            std::fprintf(stderr, "UPNP removed UDP %u -> %u\n", ext, local);
        }
        if (search) r = be.map(want);
        lk.lock();
        local = want, ext = r.ext_port;
        if (search)
            g_no_router = r.no_router, g_no_router_at = std::chrono::steady_clock::now(), g_no_router_msg = r.message;
        if (g_quit) {
            if (ext) be.unmap(ext);
            return;
        }
        if (g_gen != seen || !want) continue;  // closed or replaced meanwhile: the next round removes what we made
        g_status.state = ext ? State::Mapped : State::Failed;
        g_status.ext_port = ext, g_status.ext_ip = r.ext_ip, g_status.message = r.message;
        std::fprintf(stderr, "UPNP UDP %u: %s\n", want, r.message.c_str());
    }
}

void quit() {
    {
        std::lock_guard<std::mutex> lk(g_mu);
        g_quit = true;
    }
    g_cv.notify_all();
    if (g_worker.joinable()) g_worker.join();
}

void hook(uint16_t port, bool open) {
    std::lock_guard<std::mutex> lk(g_mu);
    if (g_quit || (!open && port != g_want)) return;  // a close of a socket that was already replaced
    g_want = open ? port : 0, ++g_gen;
    g_status = Status{};
    if (open) g_status.state = State::Pending, g_status.local_port = port, g_status.message = "discovering";
    if (!g_worker.joinable()) {
        if (!g_backend.map) g_backend = {real_map, real_unmap};
        g_worker = std::thread(worker);
        std::atexit(quit);
    }
    g_cv.notify_all();
}

}  // namespace

bool enabled() {
    const char* e = std::getenv("DCP_UPNP");
    if (!e || !*e) return true;
    std::string v;
    for (const char* p = e; *p; ++p) v += char(std::tolower(static_cast<unsigned char>(*p)));
    return !(v == "0" || v == "off" || v == "false");
}

void install_hook() {
    static bool done = false;
    if (done) return;
    done = true;
    if (!enabled()) {
        std::fprintf(stderr, "UPNP disabled ($DCP_UPNP)\n");
        return;
    }
    set_port_map_hook(hook);
}

void set_backend_for_test(Backend b) {
    std::lock_guard<std::mutex> lk(g_mu);
    g_backend = b.map ? std::move(b) : Backend{real_map, real_unmap};
    g_no_router = false;
}

Status status() {
    std::lock_guard<std::mutex> lk(g_mu);
    return g_status;
}

Status probe(uint16_t port, int lease_s, bool remove_after) {
    Status st;
    st.local_port = port;
    Igd g;
    std::string why;
    uint16_t ext = 0;
    if (find_igd(&g, &why)) ext = add_mapping(g, port, lease_s, &why);
    if (!ext) {
        st.state = State::Failed, st.message = why;
        return st;
    }
    st.state = State::Mapped, st.ext_ip = g.wan, st.ext_port = ext;
    st.message = mapped_message(g, ext, port);
    if (remove_after) del_mapping(g, ext);
    return st;
}

}  // namespace dcp::net::upnp
