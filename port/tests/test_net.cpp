// P2P transport tests on loopback (no game data): UdpCarrier through the Carrier interface with deterministic packet
// loss, then the Rudp layer the way the game's RudpMgr drives it (two sockets, simultaneous Initiate, poll events,
// whole-message Write/Read, close).
#include <winsock2.h>
#include <ws2tcpip.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "net/carrier.h"
#include "net/online_check.h"
#include "net/relay.h"
#include "net/rudp.h"
#include "net/stun.h"
#include "net/udp_carrier.h"
#include "net/upnp.h"

using namespace dcp::net;
using Clock = std::chrono::steady_clock;

static int g_fail = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); ++g_fail; } } while (0)

static std::vector<uint8_t> pattern(size_t n, uint32_t seed) {
    std::vector<uint8_t> v(n);
    uint32_t x = seed * 2654435761u + 1;
    for (auto& b : v) x = x * 1664525u + 1013904223u, b = uint8_t(x >> 24);
    return v;
}
// Message i: size varies (1 B .. 3 KB, plus a few large ones), content derived from (dir, i).
static size_t msg_size(int i) { return i % 50 == 7 ? 0x3ff00 : size_t(1 + (i * 37) % 3000); }

static bool wait_until(int ms, auto pred) {
    auto end = Clock::now() + std::chrono::milliseconds(ms);
    while (!pred()) {
        if (Clock::now() > end) return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return true;
}

static PeerAddr loopback(uint16_t port, uint16_t vport) {
    PeerAddr p;
    p.ip_be = htonl(INADDR_LOOPBACK);
    p.port_be = htons(port);
    p.vport = vport;
    return p;
}

struct Sink final : CarrierSink {
    std::mutex mu;
    int connected = 0, closed = 0;
    CloseReason reason = CloseReason::Local;
    std::vector<std::vector<uint8_t>> msgs;
    void on_connected(ConnId) override { std::lock_guard<std::mutex> l(mu); ++connected; }
    void on_message(ConnId, const uint8_t* d, size_t n) override {
        std::lock_guard<std::mutex> l(mu);
        msgs.emplace_back(d, d + n);
    }
    void on_closed(ConnId, CloseReason r) override { std::lock_guard<std::mutex> l(mu); ++closed, reason = r; }
    size_t count() { std::lock_guard<std::mutex> l(mu); return msgs.size(); }
};

static void test_carrier_lossy() {
    Sink sa, sb;
    UdpCarrierOptions o;
    o.drop_every_n = 7;  // every 7th datagram lost on both sides: exercises SYN retry, retransmit, SACK
    o.idle_timeout_ms = 400;
    auto a = make_udp_carrier(o, &sa), b = make_udp_carrier(o, &sb);
    CHECK(a && b);
    if (!a || !b) return;
    CHECK(a->local_port() != 0 && a->local_port() != b->local_port());
    ConnId ca = a->connect(loopback(b->local_port(), 4649), 20);
    CHECK(a->state(ca) == LinkState::Connecting);
    std::this_thread::sleep_for(std::chrono::milliseconds(20));  // b initiates later: the late side must still connect
    ConnId cb = b->connect(loopback(a->local_port(), 4649), 20);
    CHECK(ca >= 0 && cb >= 0);
    CHECK(wait_until(1000, [&] { return a->state(ca) == LinkState::Connected && b->state(cb) == LinkState::Connected; }));
    constexpr int kN = 120;
    auto sent = Clock::now();
    for (int i = 0; i < kN; ++i) {
        auto m = pattern(msg_size(i), 1000 + i);
        CHECK(a->send(ca, m.data(), m.size()));
        auto r = pattern(msg_size(i) / 3 + 1, 5000 + i);
        CHECK(b->send(cb, r.data(), r.size()));
    }
    CHECK(wait_until(1500, [&] { return sb.count() == kN && sa.count() == kN; }));
    std::printf("lossy: %lld ms for %d messages each way\n",
                (long long)std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - sent).count(), kN);
    CHECK(wait_until(500, [&] { return a->queued_bytes(ca) == 0 && b->queued_bytes(cb) == 0; }));
    for (int i = 0; i < kN && i < int(sb.msgs.size()); ++i) CHECK(sb.msgs[i] == pattern(msg_size(i), 1000 + i));
    for (int i = 0; i < kN && i < int(sa.msgs.size()); ++i) CHECK(sa.msgs[i] == pattern(msg_size(i) / 3 + 1, 5000 + i));
    CHECK(sa.connected == 1 && sb.connected == 1);
    a->disconnect(ca);  // FIN may be dropped; the idle timeout closes b's side then
    CHECK(wait_until(1000, [&] { return b->state(cb) == LinkState::Closed; }));
    CHECK(sb.closed == 1 && (sb.reason == CloseReason::PeerClosed || sb.reason == CloseReason::Timeout));
    CHECK(!b->send(cb, reinterpret_cast<const uint8_t*>("x"), 1));
}

// An outage shorter than the idle timeout while a backlog larger than the send window waits (bug report 26: a guest
// frozen for 30-45 s, no disconnect). Every datagram is lost both ways for 2.5 s while b keeps sending small messages,
// as the game does. The link must survive, the backlog must arrive soon after the outage (not at the next backed-off
// retransmit), and the sender must not resend its whole window on every timeout while the link is dark.
static void test_carrier_blackout() {
    Sink sa, sb;
    std::atomic<bool> dark{false};
    std::atomic<int> dark_data{0};  // DATA-sized datagrams a sent while dark
    UdpCarrierOptions oa, ob;
    oa.idle_timeout_ms = ob.idle_timeout_ms = 5000;
    oa.drop = [&](size_t len) {
        if (dark && len > 100) ++dark_data;
        return dark.load();
    };
    ob.drop = [&](size_t) { return dark.load(); };
    auto a = make_udp_carrier(oa, &sa), b = make_udp_carrier(ob, &sb);
    CHECK(a && b);
    if (!a || !b) return;
    ConnId ca = a->connect(loopback(b->local_port(), 4649), 20), cb = b->connect(loopback(a->local_port(), 4649), 20);
    CHECK(wait_until(1000, [&] { return a->state(ca) == LinkState::Connected && b->state(cb) == LinkState::Connected; }));
    constexpr int kWarm = 50, kBacklog = 400;  // backlog: 2 fragments each, 800 > the 256 window
    for (int i = 0; i < kWarm; ++i) {  // RTT samples, so the RTO is the loopback one
        auto m = pattern(64, 9000 + i);
        a->send(ca, m.data(), m.size());
    }
    CHECK(wait_until(1000, [&] { return sb.count() == kWarm; }));
    std::atomic<bool> stop{false};
    std::thread chatter([&] {
        for (int i = 0; !stop; ++i) {
            auto m = pattern(20, 20000 + i);
            b->send(cb, m.data(), m.size());
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
    });
    dark = true;
    for (int i = 0; i < kBacklog; ++i) {
        auto m = pattern(1500, 10000 + i);
        CHECK(a->send(ca, m.data(), m.size()));
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(2500));
    int sent_dark = dark_data;
    dark = false;
    auto lit = Clock::now();
    CHECK(wait_until(3000, [&] { return sb.count() == kWarm + kBacklog; }));
    long long ms = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - lit).count();
    std::printf("blackout: backlog in %lld ms after the outage, %d data datagrams sent during it\n", ms, sent_dark);
    CHECK(ms < 150);
    CHECK(sent_dark < 600);
    stop = true;
    chatter.join();
    CHECK(a->state(ca) == LinkState::Connected && b->state(cb) == LinkState::Connected);
    CHECK(sa.closed == 0 && sb.closed == 0);
    for (int i = 0; i < kBacklog && kWarm + i < int(sb.msgs.size()); ++i)
        CHECK(sb.msgs[kWarm + i] == pattern(1500, 10000 + i));
}

// A path whose round trip (600 ms) is longer than the starting RTO (bug report 57: every fragment was resent before
// its ACK, so no RTT sample was ever taken and the link flooded itself). A relay delays every datagram 300 ms each
// way; a streams paced messages the way the game does. The RTO must learn the long RTT: few resends, all delivered.
static void test_carrier_long_rtt() {
    constexpr int kDelayMs = 300;
    SOCKET ra = socket(AF_INET, SOCK_DGRAM, 0), rb = socket(AF_INET, SOCK_DGRAM, 0);  // a talks to ra, b to rb
    sockaddr_in any{};
    any.sin_family = AF_INET, any.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    bind(ra, reinterpret_cast<sockaddr*>(&any), sizeof any);
    bind(rb, reinterpret_cast<sockaddr*>(&any), sizeof any);
    auto port_of = [](SOCKET s) {
        sockaddr_in a{};
        int al = sizeof a;
        getsockname(s, reinterpret_cast<sockaddr*>(&a), &al);
        return ntohs(a.sin_port);
    };
    Sink sa, sb;
    UdpCarrierOptions o;
    auto a = make_udp_carrier(o, &sa), b = make_udp_carrier(o, &sb);
    CHECK(a && b);
    if (!a || !b) return;
    struct Held { Clock::time_point due; bool to_b; std::vector<char> d; };
    std::atomic<bool> stop{false};
    std::atomic<int> data_ab{0};  // DATA-sized datagrams a -> b
    std::thread relay([&] {
        std::vector<Held> q;
        sockaddr_in to_a = any, to_b = any;
        to_a.sin_port = htons(a->local_port()), to_b.sin_port = htons(b->local_port());
        char buf[2048];
        while (!stop) {
            fd_set rs;
            FD_ZERO(&rs);
            FD_SET(ra, &rs);
            FD_SET(rb, &rs);
            timeval tv{0, 1000};
            if (select(0, &rs, nullptr, nullptr, &tv) > 0)
                for (SOCKET s : {ra, rb})
                    if (FD_ISSET(s, &rs)) {
                        int n = recv(s, buf, sizeof buf, 0);
                        if (n <= 0) continue;
                        if (s == ra && n > 100) ++data_ab;
                        q.push_back({Clock::now() + std::chrono::milliseconds(kDelayMs), s == ra, {buf, buf + n}});
                    }
            auto now = Clock::now();
            for (size_t i = 0; i < q.size();)
                if (q[i].due <= now) {  // from a (at ra) leaves via rb to b; from b (at rb) via ra to a
                    Held& h = q[i];
                    sendto(h.to_b ? rb : ra, h.d.data(), int(h.d.size()), 0,
                           reinterpret_cast<const sockaddr*>(h.to_b ? &to_b : &to_a), sizeof to_a);
                    q.erase(q.begin() + i);
                } else ++i;
        }
    });
    ConnId ca = a->connect(loopback(port_of(ra), 4649), 20), cb = b->connect(loopback(port_of(rb), 4649), 20);
    CHECK(wait_until(3000, [&] { return a->state(ca) == LinkState::Connected && b->state(cb) == LinkState::Connected; }));
    constexpr int kN = 150, kHalf = kN / 2;
    int half = 0;
    for (int i = 0; i < kN; ++i) {
        if (i == kHalf) half = data_ab;  // by now the RTO has learned the path (first half: startup resends)
        auto m = pattern(1000, 30000 + i);
        CHECK(a->send(ca, m.data(), m.size()));
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    CHECK(wait_until(5000, [&] { return sb.count() == kN; }));
    CHECK(wait_until(3000, [&] { return a->queued_bytes(ca) == 0; }));
    int sent = data_ab, late = sent - half;
    std::printf("long rtt: %d data datagrams for %d fragments (%d for the last %d)\n", sent, kN, late, kN - kHalf);
    CHECK(sent < kN * 2);                    // before the fix: 2 per fragment, all the way through
    CHECK(late < (kN - kHalf) * 11 / 10);   // learned: almost no resends
    CHECK(sa.closed == 0 && sb.closed == 0);
    for (int i = 0; i < kN && i < int(sb.msgs.size()); ++i) CHECK(sb.msgs[i] == pattern(1000, 30000 + i));
    stop = true;
    relay.join();
    a.reset(), b.reset();
    closesocket(ra), closesocket(rb);
}

static int32_t g_ca, g_cb;
static std::vector<std::vector<uint8_t>> g_rxa, g_rxb;
static std::vector<std::vector<uint8_t>>* rx_for(int32_t ctx) { return ctx == g_ca ? &g_rxa : &g_rxb; }

static void test_rudp() {
    CHECK(rudp::init() == 0);
    CHECK(rudp::open_socket_count() == 0);
    int32_t poll = rudp::poll_create(0x80);
    int32_t sa = rudp::socket_create(), sb = rudp::socket_create();
    CHECK(rudp::socket_bind(sa, 0, 4649) == 0 && rudp::socket_bind(sb, 0, 4649) == 0);
    uint16_t pa = rudp::socket_port(sa), pb = rudp::socket_port(sb);
    CHECK(pa && pb && pa != pb && rudp::open_socket_count() == 2);
    // RudpMgr_Connect order (FUN_000bd8b0): CreateContext, Bind(vport 20, mux 1), SetOption 2/3, Initiate, PollControl.
    CHECK(rudp::create_context(&g_ca) == 0 && rudp::create_context(&g_cb) == 0);
    CHECK(rudp::context_state(g_ca) == rudp::CtxState::Created);
    CHECK(rudp::bind(g_ca, sa, 20, 1) == 0 && rudp::bind(g_cb, sb, 20, 1) == 0);
    CHECK(rudp::context_state(g_ca) == rudp::CtxState::Bound);
    int32_t buf_sz = 0x40000;
    CHECK(rudp::set_option(g_ca, 2, &buf_sz, 4) == 0 && rudp::set_option(g_ca, 3, &buf_sz, 4) == 0);
    CHECK(rudp::set_option(g_cb, 2, &buf_sz, 4) == 0 && rudp::set_option(g_cb, 3, &buf_sz, 4) == 0);
    std::vector<uint8_t> buf(0x40000);
    CHECK(rudp::read(g_ca, buf.data(), buf.size()) == rudp::kErrWouldBlock);
    CHECK(rudp::initiate(g_ca, loopback(pb, 4649)) == 0);
    CHECK(rudp::initiate(g_cb, loopback(pa, 4649)) == 0);
    CHECK(rudp::context_state(g_ca) == rudp::CtxState::Connecting);
    CHECK(rudp::write(g_ca, "x", 1) == rudp::kErrWouldBlock);  // not connected yet
    CHECK(rudp::poll_control(poll, rudp::kPollAdd, g_ca, 0xb) == 0 && rudp::poll_control(poll, rudp::kPollAdd, g_cb, 0xb) == 0);
    // Connected = WRITE event (the game's state 1 -> 2 transition, then GetOption(0xe) must give >= 0).
    int writable = 0;
    CHECK(wait_until(1000, [&] {
        rudp::PollEvent ev[8];
        int n = rudp::poll_wait(poll, ev, 8, 1000);
        writable = 0;
        for (int i = 0; i < n; ++i) writable += (ev[i].rtn_events & rudp::kEvWrite) != 0;
        return writable == 2;
    }));
    CHECK(rudp::context_state(g_ca) == rudp::CtxState::Connected && rudp::context_state(g_cb) == rudp::CtxState::Connected);
    int32_t opt = -1;
    CHECK(rudp::get_option(g_ca, 0xe, &opt, 4) == 0 && opt == 0);
    // Both directions: many small messages and a large one, one outstanding Write retried on WouldBlock.
    constexpr int kN = 400;
    int ia = 0, ib = 0;
    auto deadline = Clock::now() + std::chrono::milliseconds(1500);
    while ((ia < kN || ib < kN || g_rxa.size() < kN || g_rxb.size() < kN) && Clock::now() < deadline) {
        if (ia < kN) {
            auto m = pattern(msg_size(ia), ia);
            int r = rudp::write(g_ca, m.data(), m.size());
            CHECK(r == int(m.size()) || r == rudp::kErrWouldBlock);
            if (r == int(m.size())) ++ia;
        }
        if (ib < kN) {
            auto m = pattern(msg_size(ib + 3), 777 + ib);
            int r = rudp::write(g_cb, m.data(), m.size());
            CHECK(r == int(m.size()) || r == rudp::kErrWouldBlock);
            if (r == int(m.size())) ++ib;
        }
        rudp::PollEvent ev[8];
        int n = rudp::poll_wait(poll, ev, 8, 0);
        for (int i = 0; i < n; ++i)
            if (ev[i].rtn_events & rudp::kEvRead)
                for (int r; (r = rudp::read(ev[i].ctx, buf.data(), buf.size())) >= 0;)
                    rx_for(ev[i].ctx)->emplace_back(buf.begin(), buf.begin() + r);
        if (n == 0) std::this_thread::sleep_for(std::chrono::microseconds(200));
    }
    CHECK(g_rxa.size() == size_t(kN) && g_rxb.size() == size_t(kN));
    for (int i = 0; i < kN && i < int(g_rxb.size()); ++i) CHECK(g_rxb[i] == pattern(msg_size(i), i));
    for (int i = 0; i < kN && i < int(g_rxa.size()); ++i) CHECK(g_rxa[i] == pattern(msg_size(i + 3), 777 + i));
    // Side datagrams: each connected peer gets the broadcast, tagged with its own context; the game stream is untouched.
    static std::atomic<int> side_a{0}, side_b{0};
    side_a = side_b = 0;
    rudp::set_side_handler([](int32_t ctx, const uint8_t* d, size_t n) {
        if (n == 4 && std::memcmp(d, "LOCK", 4) == 0) ++(ctx == g_ca ? side_a : side_b);
    });
    CHECK(rudp::side_broadcast("LOCK", 4) == 2);
    CHECK(wait_until(1000, [&] { return side_a > 0 && side_b > 0; }));
    std::vector<uint8_t> big(Carrier::kSideMax + 1);
    CHECK(rudp::side_broadcast(big.data(), big.size()) == 0);
    CHECK(rudp::read(g_ca, buf.data(), buf.size()) == rudp::kErrWouldBlock);
    rudp::set_side_handler(nullptr);
    // Close: a terminates; b sees ERROR (8), Read gives kErrClosed, and Terminate cleans up (as RudpMgr_Pump).
    CHECK(rudp::poll_control(poll, rudp::kPollRemove, g_ca, 0) == 0);
    CHECK(rudp::terminate(g_ca) == 0);
    CHECK(rudp::context_state(g_ca) == rudp::CtxState::Closed);  // unknown id
    bool err = wait_until(1000, [&] {
        rudp::PollEvent ev[8];
        int n = rudp::poll_wait(poll, ev, 8, 1000);
        return n == 1 && ev[0].ctx == g_cb && (ev[0].rtn_events & rudp::kEvError);
    });
    CHECK(err);
    CHECK(rudp::read(g_cb, buf.data(), buf.size()) == rudp::kErrClosed);
    CHECK(rudp::write(g_cb, "x", 1) == rudp::kErrClosed);
    CHECK(rudp::get_option(g_cb, 0xe, &opt, 4) == 0);
    CHECK(rudp::poll_control(poll, rudp::kPollRemove, g_cb, 0) == 0 && rudp::terminate(g_cb) == 0);
    CHECK(rudp::socket_close(sa) == 0 && rudp::socket_close(sb) == 0);
    CHECK(rudp::open_socket_count() == 0);
    CHECK(rudp::poll_destroy(poll) == 0);
    CHECK(rudp::end() == 0);
    int32_t c;
    CHECK(rudp::create_context(&c) == rudp::kErrNotInit);
}

// Moving the P2P socket to another local port (two PCs in one home that got the same public port): only while it has
// no connection; afterwards it connects from the new port as usual.
static void test_rebind() {
    CHECK(rudp::init() == 0);
    int32_t sa = rudp::socket_create(), sb = rudp::socket_create(), st = rudp::socket_create();
    CHECK(rudp::socket_bind(sa, 0, 4649) == 0 && rudp::socket_bind(sb, 0, 4649) == 0 && rudp::socket_bind(st, 0, 4649) == 0);
    uint16_t free_port = rudp::socket_port(st), pb = rudp::socket_port(sb);
    CHECK(rudp::socket_close(st) == 0);  // a port that was free a moment ago
    CHECK(rudp::bound_socket() == sa);
    CHECK(rudp::rebind_idle(free_port));
    CHECK(rudp::socket_port(sa) == free_port && rudp::bound_socket() == sa && rudp::open_socket_count() == 2);
    int32_t ca = -1, cb = -1;
    CHECK(rudp::create_context(&ca) == 0 && rudp::create_context(&cb) == 0);
    CHECK(rudp::bind(ca, sa, 20, 1) == 0 && rudp::bind(cb, sb, 20, 1) == 0);
    CHECK(rudp::initiate(ca, loopback(pb, 4649)) == 0 && rudp::initiate(cb, loopback(free_port, 4649)) == 0);
    CHECK(!rudp::rebind_idle(uint16_t(free_port + 1)));  // a link is being made: stay
    CHECK(wait_until(2000, [&] {
        return rudp::context_state(ca) == rudp::CtxState::Connected && rudp::context_state(cb) == rudp::CtxState::Connected;
    }));
    CHECK(rudp::socket_port(sa) == free_port);
    CHECK(rudp::terminate(ca) == 0 && rudp::terminate(cb) == 0);
    CHECK(rudp::socket_close(sa) == 0 && rudp::socket_close(sb) == 0);
    CHECK(rudp::end() == 0);
}

static void test_peer_table() {
    set_peer_address(0x20, htonl(0x7f000001), htons(3658));
    uint32_t ip = 0;
    uint16_t port = 0;
    CHECK(get_peer_address(0x20, &ip, &port) && ip == htonl(0x7f000001) && port == htons(3658));
    CHECK(!get_peer_address(0x30, &ip, &port));
    clear_peer_address(0x20);
    CHECK(!get_peer_address(0x20, &ip, &port));
}

// STUN (net/stun.h): message encode/decode on synthetic bytes, then a carrier discovering its endpoint through a fake
// STUN server on loopback (the response must be read off the carrier's own socket).
static void test_stun_codec() {
    stun::TxId tx;
    const uint8_t id[12] = {0xb7, 0xe7, 0xa7, 0x01, 0xbc, 0x34, 0xd6, 0x86, 0xfa, 0x87, 0xdf, 0xae};
    std::memcpy(tx.b, id, 12);
    auto req = stun::encode_binding_request(tx);
    const uint8_t want_req[20] = {0x00, 0x01, 0x00, 0x00, 0x21, 0x12, 0xa4, 0x42, 0xb7, 0xe7,
                                  0xa7, 0x01, 0xbc, 0x34, 0xd6, 0x86, 0xfa, 0x87, 0xdf, 0xae};
    CHECK(req.size() == 20 && std::memcmp(req.data(), want_req, 20) == 0);
    CHECK(stun::looks_like_stun(req.data(), req.size()));
    // Success response (RFC 5769 2.2 values: 192.0.2.1:32853), a SOFTWARE attr with padding first, then
    // XOR-MAPPED-ADDRESS, then a plain MAPPED-ADDRESS with a different value that must lose to the XOR one.
    std::vector<uint8_t> r = {0x01, 0x01, 0x00, 0x00, 0x21, 0x12, 0xa4, 0x42};
    r.insert(r.end(), id, id + 12);
    const uint8_t attrs[] = {0x80, 0x22, 0x00, 0x05, 't', 'e', 's', 't', '!', 0, 0, 0,
                             0x00, 0x20, 0x00, 0x08, 0x00, 0x01, 0xa1, 0x47, 0xe1, 0x12, 0xa6, 0x43,
                             0x00, 0x01, 0x00, 0x08, 0x00, 0x01, 0x11, 0x11, 10, 0, 0, 1};
    r.insert(r.end(), attrs, attrs + sizeof attrs);
    r[3] = uint8_t(sizeof attrs);
    uint32_t ip = 0;
    uint16_t port = 0;
    CHECK(stun::decode_binding_response(r.data(), r.size(), tx, &ip, &port) == stun::Parse::Ok);
    CHECK(ip == htonl(0xc0000201) && port == htons(32853));
    CHECK(stun::ip_str(ip) == "192.0.2.1");
    stun::TxId other = tx;
    other.b[0] ^= 1;
    CHECK(stun::decode_binding_response(r.data(), r.size(), other, &ip, &port) == stun::Parse::OtherTx);
    auto e = r;
    e[1] = 0x11;  // Binding Error Response
    CHECK(stun::decode_binding_response(e.data(), e.size(), tx, &ip, &port) == stun::Parse::Error);
    auto t = r;
    t.resize(t.size() - 4);  // truncated datagram (length field says more)
    CHECK(stun::decode_binding_response(t.data(), t.size(), tx, &ip, &port) == stun::Parse::NotStun);
    const uint8_t dc[12] = {0x44, 0x43, 1, 1};  // UdpCarrier datagram: never STUN
    CHECK(!stun::looks_like_stun(dc, sizeof dc));
    CHECK(stun::is_private_or_loopback(htonl(0x7f000001)) && stun::is_private_or_loopback(htonl(0xc0a80105)) &&
          stun::is_private_or_loopback(htonl(0xac1f0001)) && stun::is_private_or_loopback(htonl(0x64400001)) &&
          !stun::is_private_or_loopback(htonl(0xac200001)) && !stun::is_private_or_loopback(htonl(0x08080808)));
}

// Peer-reflexive port: A was told a stale port for B (e.g. B's endpoint update arrived late); B's SYNs from its real
// port must re-target A's connecting link instead of being dropped.
static void test_reflexive_port() {
    Sink sa, sb;
    UdpCarrierOptions o;
    auto a = make_udp_carrier(o, &sa), b = make_udp_carrier(o, &sb);
    CHECK(a && b);
    if (!a || !b) return;
    uint16_t stale = uint16_t(b->local_port() == 65535 ? 65534 : b->local_port() + 1);
    ConnId ca = a->connect(loopback(stale, 4649), 20);
    ConnId cb = b->connect(loopback(a->local_port(), 4649), 20);
    CHECK(wait_until(2000, [&] { return a->state(ca) == LinkState::Connected && b->state(cb) == LinkState::Connected; }));
    const uint8_t msg[3] = {1, 2, 3};
    CHECK(a->send(ca, msg, 3));
    CHECK(wait_until(2000, [&] { std::lock_guard<std::mutex> l(sb.mu); return sb.msgs.size() == 1; }));
}

// Two players in one home, both told to A with ports their packets do not come from (a router that maps the second PC
// elsewhere): two links to one IP, so only the advertised port in each SYN tells A which is which.
static void test_reflexive_two_peers() {
    Sink sa, s1, s2;
    UdpCarrierOptions o, o1, o2;
    o1.claim_port = 41011, o2.claim_port = 41012;
    auto a = make_udp_carrier(o, &sa), b1 = make_udp_carrier(o1, &s1), b2 = make_udp_carrier(o2, &s2);
    CHECK(a && b1 && b2);
    if (!a || !b1 || !b2) return;
    ConnId a1 = a->connect(loopback(41011, 4649), 20), a2 = a->connect(loopback(41012, 4649), 20);
    ConnId c1 = b1->connect(loopback(a->local_port(), 4649), 20), c2 = b2->connect(loopback(a->local_port(), 4649), 20);
    CHECK(wait_until(3000, [&] {
        return a->state(a1) == LinkState::Connected && a->state(a2) == LinkState::Connected &&
               b1->state(c1) == LinkState::Connected && b2->state(c2) == LinkState::Connected;
    }));
    const uint8_t m1[2] = {1, 1}, m2[3] = {2, 2, 2};  // each link must reach its own peer
    CHECK(a->send(a1, m1, 2) && a->send(a2, m2, 3));
    CHECK(wait_until(2000, [&] {
        std::lock_guard<std::mutex> l1(s1.mu), l2(s2.mu);
        return s1.msgs.size() == 1 && s2.msgs.size() == 1;
    }));
    {
        std::lock_guard<std::mutex> l1(s1.mu), l2(s2.mu);
        CHECK(s1.msgs.size() == 1 && s1.msgs[0].size() == 2 && s2.msgs.size() == 1 && s2.msgs[0].size() == 3);
    }
}

// Same router (net.md 11.1): each side only knows the other's public endpoint (unreachable here: TEST-NET-1, as
// without NAT hairpinning) plus its LAN candidate; the SYNs to the candidate must bring the link up there.
static void test_lan_candidate() {
    Sink sa, sb;
    UdpCarrierOptions o;
    auto a = make_udp_carrier(o, &sa), b = make_udp_carrier(o, &sb);
    CHECK(a && b);
    if (!a || !b) return;
    PeerAddr pub_b, pub_a;
    inet_pton(AF_INET, "192.0.2.1", &pub_b.ip_be), pub_b.port_be = htons(41002), pub_b.vport = 4649;
    inet_pton(AF_INET, "192.0.2.1", &pub_a.ip_be), pub_a.port_be = htons(41001), pub_a.vport = 4649;
    set_peer_alt(0x20, pub_b.ip_be, pub_b.port_be, htonl(INADDR_LOOPBACK), htons(b->local_port()));
    set_peer_alt(0x10, pub_a.ip_be, pub_a.port_be, htonl(INADDR_LOOPBACK), htons(a->local_port()));
    uint32_t ip = 0;
    uint16_t port = 0;
    CHECK(get_alt_address(pub_b.ip_be, pub_b.port_be, &ip, &port) && port == htons(b->local_port()));
    ConnId ca = a->connect(pub_b, 20);
    ConnId cb = b->connect(pub_a, 20);
    CHECK(wait_until(3000, [&] { return a->state(ca) == LinkState::Connected && b->state(cb) == LinkState::Connected; }));
    const uint8_t msg[3] = {4, 5, 6};
    CHECK(a->send(ca, msg, 3) && b->send(cb, msg, 3));
    CHECK(wait_until(2000, [&] {
        std::lock_guard<std::mutex> la(sa.mu), lb(sb.mu);
        return sa.msgs.size() == 1 && sb.msgs.size() == 1;
    }));
    clear_peer_addresses();
    CHECK(!get_alt_address(pub_b.ip_be, pub_b.port_be, &ip, &port));
}

// Bug reports 37-39: a housemate was advertised with a public port the router maps to us, so our SYNs to it came
// straight back (hairpin) and the link "connected" to itself, dropping the LAN candidate. Here B's public endpoint is
// A's own socket; A must ignore its own datagrams and reach B on the LAN candidate.
static void test_own_echo() {
    Sink sa, sb;
    UdpCarrierOptions o;
    auto a = make_udp_carrier(o, &sa), b = make_udp_carrier(o, &sb);
    CHECK(a && b);
    if (!a || !b) return;
    PeerAddr pub_b = loopback(a->local_port(), 4649);  // leads back to A
    PeerAddr lan_b = loopback(b->local_port(), 4649);
    set_peer_alt(0x30, pub_b.ip_be, pub_b.port_be, lan_b.ip_be, lan_b.port_be);
    ConnId ca = a->connect(pub_b, 20);
    std::this_thread::sleep_for(std::chrono::milliseconds(400));  // several SYNs have come back to A by now
    CHECK(a->state(ca) == LinkState::Connecting);
    ConnId cb = b->connect(loopback(a->local_port(), 4649), 20);
    CHECK(wait_until(3000, [&] { return a->state(ca) == LinkState::Connected && b->state(cb) == LinkState::Connected; }));
    const uint8_t msg[4] = {7, 7, 7, 7};
    CHECK(a->send(ca, msg, 4));
    CHECK(wait_until(2000, [&] { std::lock_guard<std::mutex> l(sb.mu); return sb.msgs.size() == 1; }));
    clear_peer_addresses();
}

// Bug reports 41-44: a connected peer starts arriving from another port (its router re-mapped it). A relay stands for
// the router: A talks to the relay, the relay to B, and half-way the relay answers A from a second socket.
static void test_peer_port_change() {
    WSADATA wd;
    WSAStartup(MAKEWORD(2, 2), &wd);
    SOCKET s[3];  // 0: faces A, 1: faces A after the change, 2: faces B
    uint16_t port[3];
    for (int i = 0; i < 3; ++i) {
        s[i] = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        sockaddr_in a{};
        a.sin_family = AF_INET, a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        bind(s[i], reinterpret_cast<sockaddr*>(&a), sizeof a);
        int al = sizeof a;
        getsockname(s[i], reinterpret_cast<sockaddr*>(&a), &al);
        port[i] = ntohs(a.sin_port);
        u_long nb = 1;
        ioctlsocket(s[i], FIONBIO, &nb);
    }
    Sink sa, sb;
    UdpCarrierOptions o;
    auto a = make_udp_carrier(o, &sa), b = make_udp_carrier(o, &sb);
    CHECK(a && b);
    if (!a || !b) return;
    std::atomic<bool> stop{false}, moved{false};
    std::thread relay([&] {
        sockaddr_in to_a{}, to_b{};
        to_a.sin_family = to_b.sin_family = AF_INET;
        to_a.sin_addr.s_addr = to_b.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        to_a.sin_port = htons(a->local_port()), to_b.sin_port = htons(b->local_port());
        uint8_t buf[2048];
        while (!stop) {
            bool any = false;
            for (int i = 0; i < 3; ++i) {
                int n = recv(s[i], reinterpret_cast<char*>(buf), sizeof buf, 0);
                if (n <= 0) continue;
                any = true;
                if (i == 2) sendto(s[moved ? 1 : 0], reinterpret_cast<char*>(buf), n, 0, reinterpret_cast<sockaddr*>(&to_a), sizeof to_a);
                else sendto(s[2], reinterpret_cast<char*>(buf), n, 0, reinterpret_cast<sockaddr*>(&to_b), sizeof to_b);
            }
            if (!any) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    });
    ConnId ca = a->connect(loopback(port[0], 4649), 20), cb = b->connect(loopback(port[2], 4649), 20);
    CHECK(wait_until(3000, [&] { return a->state(ca) == LinkState::Connected && b->state(cb) == LinkState::Connected; }));
    const uint8_t m[3] = {9, 9, 9};
    CHECK(a->send(ca, m, 3) && b->send(cb, m, 3));
    CHECK(wait_until(2000, [&] { return sa.count() == 1 && sb.count() == 1; }));
    moved = true;  // B now reaches A from another port
    for (int i = 0; i < 20; ++i) CHECK(a->send(ca, m, 3) && b->send(cb, m, 3));
    CHECK(wait_until(4000, [&] { return sa.count() == 21 && sb.count() == 21; }));
    CHECK(a->state(ca) == LinkState::Connected && b->state(cb) == LinkState::Connected);
    a.reset(), b.reset();
    stop = true;
    relay.join();
    for (SOCKET x : s) closesocket(x);
}

static void test_stun_carrier() {
    WSADATA wd;
    WSAStartup(MAKEWORD(2, 2), &wd);
    SOCKET srv = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    sockaddr_in a{};
    a.sin_family = AF_INET, a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    CHECK(bind(srv, reinterpret_cast<sockaddr*>(&a), sizeof a) == 0);
    int al = sizeof a;
    getsockname(srv, reinterpret_cast<sockaddr*>(&a), &al);
    std::atomic<bool> stop{false};
    std::atomic<int> requests{0};
    std::thread th([&] {  // fake STUN server: drops the first request (retry path), answers the rest
        while (!stop) {
            fd_set rs;
            FD_ZERO(&rs);
            FD_SET(srv, &rs);
            timeval tv{0, 10000};
            if (select(0, &rs, nullptr, nullptr, &tv) <= 0) continue;
            uint8_t b[1500];
            sockaddr_in from{};
            int fl = sizeof from;
            int n = recvfrom(srv, reinterpret_cast<char*>(b), sizeof b, 0, reinterpret_cast<sockaddr*>(&from), &fl);
            if (n != 20 || !stun::looks_like_stun(b, 20) || ++requests == 1) continue;
            uint8_t r[32];
            std::memcpy(r, b, 20);
            r[0] = 0x01, r[1] = 0x01, r[2] = 0, r[3] = 12;
            uint16_t xp = uint16_t(ntohs(from.sin_port) ^ 0x2112);
            uint32_t xa = ntohl(from.sin_addr.s_addr) ^ stun::kMagicCookie;
            const uint8_t at[12] = {0x00, 0x20, 0x00, 0x08, 0x00, 0x01, uint8_t(xp >> 8), uint8_t(xp),
                                    uint8_t(xa >> 24), uint8_t(xa >> 16), uint8_t(xa >> 8), uint8_t(xa)};
            std::memcpy(r + 20, at, 12);
            sendto(srv, reinterpret_cast<const char*>(r), 32, 0, reinterpret_cast<sockaddr*>(&from), fl);
        }
    });
    Sink s;
    UdpCarrierOptions o;
    auto c = make_udp_carrier(o, &s);
    CHECK(c != nullptr);
    if (c) {
        uint32_t ip = 0;
        uint16_t port = 0;
        CHECK(c->stun_result(&ip, &port) == Carrier::StunState::Idle);
        // First server does not exist (unresolvable): falls through to the fake one.
        c->start_stun({"no-such-host.invalid:3478", "127.0.0.1:" + std::to_string(ntohs(a.sin_port))});
        CHECK(wait_until(5000, [&] { return c->stun_result(&ip, &port) != Carrier::StunState::Running; }));
        CHECK(c->stun_result(&ip, &port) == Carrier::StunState::Done);
        CHECK(ip == htonl(INADDR_LOOPBACK) && ntohs(port) == c->local_port());
        CHECK(requests >= 2);
        c->punch(htonl(INADDR_LOOPBACK), a.sin_port);  // must not disturb anything
        // A failing discovery (server never answers) ends as Failed.
        Sink s2;
        auto c2 = make_udp_carrier(o, &s2);
        c2->start_stun({"127.0.0.1:9"});
        CHECK(wait_until(6000, [&] { return c2->stun_result(nullptr, nullptr) != Carrier::StunState::Running; }));
        CHECK(c2->stun_result(nullptr, nullptr) == Carrier::StunState::Failed);
    }
    stop = true;
    th.join();
    closesocket(srv);
}

// Live query (only with --live-stun): the real servers, from an ephemeral socket.
static void live_stun() {
    uint32_t ip = 0;
    uint16_t port = 0;
    std::string used;
    int same = -1;
    bool ok = stun::query_blocking(stun::configured_servers(), 3000, &ip, &port, &used, &same);
    std::printf("live STUN: %s", ok ? "ok " : "FAILED\n");
    if (ok)
        std::printf("%s:%u via %s, mapping %s\n", stun::ip_str(ip).c_str(), ntohs(port), used.c_str(),
                    same == 1 ? "endpoint-independent (hole punching friendly)" : same == 0 ? "differs per server (symmetric NAT)" : "not compared");
    CHECK(ok);
}

// UPnP toggle ($DCP_UPNP) and, with --live-upnp, a real mapping of an ephemeral port (removed right after).
// A fake STUN server on loopback: answers every request with the sender's address, the port XORed with `port_xor`
// (0 = the truth). Counts the requests.
struct FakeStun {
    SOCKET s = INVALID_SOCKET;
    uint16_t port = 0;
    std::atomic<bool> stop{false};
    std::atomic<int> requests{0};
    std::atomic<int> port_xor{0};
    std::thread th;
    FakeStun() {
        WSADATA wd;
        WSAStartup(MAKEWORD(2, 2), &wd);
        s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        sockaddr_in a{};
        a.sin_family = AF_INET, a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        bind(s, reinterpret_cast<sockaddr*>(&a), sizeof a);
        int al = sizeof a;
        getsockname(s, reinterpret_cast<sockaddr*>(&a), &al);
        port = ntohs(a.sin_port);
        th = std::thread([this] {
            while (!stop) {
                fd_set rs;
                FD_ZERO(&rs);
                FD_SET(s, &rs);
                timeval tv{0, 10000};
                if (select(0, &rs, nullptr, nullptr, &tv) <= 0) continue;
                uint8_t b[1500];
                sockaddr_in from{};
                int fl = sizeof from;
                int n = recvfrom(s, reinterpret_cast<char*>(b), sizeof b, 0, reinterpret_cast<sockaddr*>(&from), &fl);
                if (n != 20 || !stun::looks_like_stun(b, 20)) continue;
                ++requests;
                uint8_t r[32];
                std::memcpy(r, b, 20);
                r[0] = 0x01, r[1] = 0x01, r[2] = 0, r[3] = 12;
                uint16_t xp = uint16_t(ntohs(from.sin_port) ^ port_xor ^ 0x2112);
                uint32_t xa = ntohl(from.sin_addr.s_addr) ^ stun::kMagicCookie;
                const uint8_t at[12] = {0x00, 0x20, 0x00, 0x08, 0x00, 0x01, uint8_t(xp >> 8), uint8_t(xp),
                                        uint8_t(xa >> 24), uint8_t(xa >> 16), uint8_t(xa >> 8), uint8_t(xa)};
                std::memcpy(r + 20, at, 12);
                sendto(s, reinterpret_cast<const char*>(r), 32, 0, reinterpret_cast<sockaddr*>(&from), fl);
            }
        });
    }
    ~FakeStun() {
        stop = true;
        th.join();
        closesocket(s);
    }
    std::string name() const { return "127.0.0.1:" + std::to_string(port); }
};

// An idle P2P socket keeps asking its STUN server (the router must not drop the mapping while a host waits for a
// joiner), a mapping that moved is taken over, and a second server is asked once for the NAT check.
static void test_stun_keepalive() {
    FakeStun first, second;
    Sink s;
    UdpCarrierOptions o;
    o.stun_refresh_ms = 100;
    auto c = make_udp_carrier(o, &s);
    CHECK(c != nullptr);
    if (!c) return;
    uint32_t ip = 0;
    uint16_t port = 0;
    c->start_stun({first.name(), second.name()});
    CHECK(wait_until(3000, [&] { return c->stun_result(&ip, &port) == Carrier::StunState::Done; }));
    CHECK(ntohs(port) == c->local_port());
    CHECK(wait_until(3000, [&] { return second.requests >= 1; }));  // the NAT check
    CHECK(wait_until(3000, [&] { return first.requests >= 4; }));   // the first answer, then refreshes
    CHECK(c->stun_result(&ip, &port) == Carrier::StunState::Done && ntohs(port) == c->local_port());
    first.port_xor = 0x0100;  // the router gave us another public port
    uint16_t moved = uint16_t(c->local_port() ^ 0x0100);
    CHECK(wait_until(3000, [&] { return c->stun_result(&ip, &port) == Carrier::StunState::Done && ntohs(port) == moved; }));
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    CHECK(second.requests <= 4);  // asked once (with resends at most), not kept alive
    // Off: no refresh.
    Sink s2;
    o.stun_refresh_ms = 0;
    auto c2 = make_udp_carrier(o, &s2);
    FakeStun third;
    c2->start_stun({third.name()});
    CHECK(wait_until(3000, [&] { return c2->stun_result(nullptr, nullptr) == Carrier::StunState::Done; }));
    std::this_thread::sleep_for(std::chrono::milliseconds(400));
    CHECK(third.requests == 1);
}

// Closing the P2P socket must not wait for a router search still running (a 7 s freeze when leaving a
// room), a superseded mapping is removed, and a search that found no router is not repeated for every new socket.
static void test_upnp_hook() {
    std::atomic<int> maps{0}, unmaps{0};
    std::atomic<bool> found{true};
    upnp::Backend be;
    be.map = [&](uint16_t port) {
        ++maps;
        std::this_thread::sleep_for(std::chrono::milliseconds(400));  // the search
        upnp::MapResult r;
        if (found) r.ext_port = uint16_t(port + 1000), r.ext_ip = "203.0.113.7", r.message = "mapped";
        else r.message = "no UPnP device answered", r.no_router = true;
        return r;
    };
    be.unmap = [&](uint16_t) { ++unmaps; };
    upnp::set_backend_for_test(be);
    _putenv("DCP_UPNP=1");
    upnp::install_hook();
    auto timed = [](uint16_t port, bool open) {
        auto t = Clock::now();
        run_port_map_hook(port, open);
        return std::chrono::duration<double, std::milli>(Clock::now() - t).count();
    };
    CHECK(timed(5000, true) < 100);
    CHECK(upnp::status().state == upnp::State::Pending && upnp::status().local_port == 5000);
    CHECK(wait_until(1000, [&] { return maps == 1; }));  // the search is running
    CHECK(timed(5000, false) < 100);  // closed while the search runs
    CHECK(upnp::status().state == upnp::State::Off);
    CHECK(timed(5001, true) < 100);
    CHECK(upnp::status().state == upnp::State::Pending && upnp::status().local_port == 5001);
    CHECK(wait_until(3000, [&] { return upnp::status().state == upnp::State::Mapped; }));
    CHECK(upnp::status().local_port == 5001 && upnp::status().ext_port == 6001 && upnp::status().ext_ip == "203.0.113.7");
    CHECK(unmaps == 1);  // the mapping made for the socket that had closed meanwhile
    CHECK(timed(5001, false) < 100);
    CHECK(wait_until(3000, [&] { return unmaps == 2; }));
    CHECK(upnp::status().state == upnp::State::Off);
    // No router: the first socket finds that out, the next ones are told at once.
    found = false;
    int before = maps;
    run_port_map_hook(5002, true);
    CHECK(wait_until(3000, [&] { return upnp::status().state == upnp::State::Failed; }));
    run_port_map_hook(5002, false);
    run_port_map_hook(5003, true);
    CHECK(wait_until(200, [&] { return upnp::status().state == upnp::State::Failed && upnp::status().local_port == 5003; }));
    CHECK(maps == before + 1);
    run_port_map_hook(5003, false);
    set_port_map_hook(nullptr);  // the Rudp sockets below must not search for a router
    upnp::set_backend_for_test({});
}

static void test_upnp_toggle() {
    _putenv("DCP_UPNP=");
    CHECK(upnp::enabled());
    _putenv("DCP_UPNP=0");
    CHECK(!upnp::enabled());
    _putenv("DCP_UPNP=off");
    CHECK(!upnp::enabled());
    _putenv("DCP_UPNP=1");
    CHECK(upnp::enabled());
    CHECK(upnp::status().state == upnp::State::Off);
}
static void live_upnp() {
    upnp::Status st = upnp::probe(47999, 120, true);
    std::printf("live UPnP: %s: %s\n", st.state == upnp::State::Mapped ? "ok" : "not mapped", st.message.c_str());
}

// ---- Lobby relay (net/relay.h): frame codec, port batching / budget, carrier path rules through a mock lobby ----

static void test_relay_codec() {
    std::vector<uint8_t> f;
    relay::begin_frame(&f);
    const uint8_t d1[3] = {1, 2, 3};
    std::vector<uint8_t> d2(relay::kMaxDatagram, 0x5a);
    relay::add_record(&f, 0x20, d1, 3);
    relay::add_record(&f, 0x0130, d2.data(), d2.size());
    CHECK(f.size() == 4 + 4 + 3 + 4 + relay::kMaxDatagram);
    CHECK(f[0] == 'D' && f[1] == 'C' && f[2] == 'R' && f[3] == 1 && f[4] == 0x20 && f[5] == 0 && f[6] == 3 && f[7] == 0);
    CHECK(f[11] == 0x30 && f[12] == 0x01 && f[13] == 0x78 && f[14] == 0x05);  // little endian: 0x0130, 1400
    std::vector<std::pair<uint16_t, std::vector<uint8_t>>> got;
    CHECK(relay::parse_frame(f.data(), f.size(),
                             [&](uint16_t m, const uint8_t* d, size_t n) { got.push_back({m, {d, d + n}}); }));
    CHECK(got.size() == 2 && got[0].first == 0x20 && got[0].second == std::vector<uint8_t>(d1, d1 + 3) &&
          got[1].first == 0x0130 && got[1].second == d2);
    auto bad = [](const std::vector<uint8_t>& b) {  // malformed = false and nothing delivered
        int n = 0;
        bool ok = relay::parse_frame(b.data(), b.size(), [&](uint16_t, const uint8_t*, size_t) { ++n; });
        return !ok && n == 0;
    };
    auto t = f;
    t.pop_back();
    CHECK(bad(t));  // last record cut short (the first one must not be delivered either)
    t = f, t[3] = 2;
    CHECK(bad(t));
    t = f, t[0] = 'X';
    CHECK(bad(t));
    t = f, t.resize(4 + 4 + 3 + 2);
    CHECK(bad(t));  // half a record header
    CHECK(bad({'D', 'C', 'R'}));
    std::vector<uint8_t> z;
    relay::begin_frame(&z);
    z.insert(z.end(), {0x20, 0, 0, 0});
    CHECK(bad(z));  // empty datagram
    std::vector<uint8_t> big, d3(relay::kMaxDatagram + 1);
    relay::begin_frame(&big);
    relay::add_record(&big, 0x20, d3.data(), d3.size());
    CHECK(bad(big));
    std::vector<uint8_t> e;
    relay::begin_frame(&e);
    int n = 0;
    CHECK(relay::parse_frame(e.data(), e.size(), [&](uint16_t, const uint8_t*, size_t) { ++n; }) && n == 0);
}

static void test_relay_port() {
    relay::Port p;
    std::mutex mu;
    std::vector<std::vector<uint8_t>> out;
    auto frames = [&] { std::lock_guard<std::mutex> l(mu); return out.size(); };
    const uint8_t d[relay::kMaxDatagram] = {};
    CHECK(!p.usable(0x20) && !p.send(0x20, d, 100));  // nothing set up
    p.set_sender([&](const uint8_t* f, size_t n) {
        std::lock_guard<std::mutex> l(mu);
        out.emplace_back(f, f + n);
        return true;
    });
    p.set_peer(0x20, true);
    CHECK(!p.usable(0x20) && std::string(p.why_not(0x20)) == "this lobby has no relay");  // old lobby: no hello "relay"
    relay::ServerCaps c;
    c.on = true, c.batch_ms = 50, c.bytes_per_s = 20000, c.max_frame = 16384;
    p.set_server(c);
    CHECK(p.usable(0x20) && !p.usable(0x30) && !p.usable(0));
    p.set_peer(0x30, false);  // old peer: its signal had no "relay"
    CHECK(!p.usable(0x30) && !p.send(0x30, d, 100) && std::string(p.why_not(0x30)) == "the peer's build has no relay");
    CHECK(!p.send(0x20, d, 0) && !p.send(0x20, d, relay::kMaxDatagram + 1));
    // Batching: the first datagram on a quiet port leaves at once, the next ones wait batch_ms and leave in one frame.
    CHECK(p.send(0x20, d, 100));
    CHECK(frames() == 1);
    for (int i = 0; i < 5; ++i) CHECK(p.send(0x20, d, 100));
    p.tick();
    CHECK(frames() == 1);
    std::this_thread::sleep_for(std::chrono::milliseconds(60));
    p.tick();
    CHECK(frames() == 2 && out[1].size() == 4 + 5 * 104);
    // Byte budget (20000 B/s, refilled at 80%): a burst of 30 full datagrams gets ~13 through, the rest is dropped
    // (the carrier resends); frames stay within max_frame.
    int ok = 0;
    for (int i = 0; i < 30; ++i) ok += p.send(0x20, d, relay::kMaxDatagram);
    p.tick(true);
    auto st = p.stats();
    std::printf("relay port: %d of 30 full datagrams within the budget, %zu frames\n", ok, frames());
    CHECK(ok >= 12 && ok <= 15 && st.dropped_out == uint64_t(30 - ok));
    size_t records = 0;
    for (auto& f : out) {
        CHECK(f.size() <= 16384);
        CHECK(relay::parse_frame(f.data(), f.size(), [&](uint16_t m, const uint8_t*, size_t) { records += m == 0x20; }));
    }
    CHECK(records == 6 + size_t(ok) && st.datagrams_out == records);
    std::this_thread::sleep_for(std::chrono::milliseconds(500));  // ~8000 B back
    ok = 0;
    for (int i = 0; i < 30; ++i) ok += p.send(0x20, d, relay::kMaxDatagram);
    CHECK(ok >= 4 && ok <= 7);
    // Lobby link down: nothing usable, nothing gathered is sent to the new connection's seat later.
    p.set_paused(true);
    CHECK(!p.usable(0x20) && !p.send(0x20, d, 10) && std::string(p.why_not(0x20)) == "the lobby link is down");
    size_t before = frames();
    p.tick(true);
    CHECK(frames() == before);
    p.set_paused(false);
    CHECK(p.usable(0x20));
    // Receive: deliver callbacks get the sending seat; frames before the hello reply / malformed ones are ignored.
    std::vector<std::pair<uint16_t, size_t>> rx;
    int id = p.add_deliver([&](uint16_t m, const uint8_t*, size_t n) { rx.push_back({m, n}); });
    std::vector<uint8_t> f;
    relay::begin_frame(&f);
    relay::add_record(&f, 0x40, d, 7);
    relay::add_record(&f, 0x50, d, 9);
    p.receive(f.data(), f.size());
    CHECK(rx.size() == 2 && rx[0] == std::make_pair(uint16_t(0x40), size_t(7)) && rx[1].first == 0x50);
    p.receive(f.data(), f.size() - 1);
    CHECK(rx.size() == 2);
    p.remove_deliver(id);
    p.receive(f.data(), f.size());
    CHECK(rx.size() == 2 && p.stats().frames_in == 2);  // counted with no carrier listening too
    p.clear_peers();
    CHECK(!p.usable(0x20));
}

// Mock lobby for the carrier tests: one relay::Port per seat; frames are forwarded (re-stamped with the sending seat)
// after delay_ms, only between seats that both asked for the relay, and only when the lobby has it.
struct RelayHub {
    struct Seat {
        uint16_t id;
        bool asked;  // the client's hello had "relay": 1 (a current build)
        std::unique_ptr<relay::Port> port = std::make_unique<relay::Port>();
    };
    struct Held {
        Clock::time_point due;
        size_t to;
        std::vector<uint8_t> f;
    };
    bool server;  // the lobby has the relay op
    std::vector<Seat> seats;
    int delay_ms = 15;
    std::mutex mu;
    std::deque<Held> q;
    std::atomic<int> frames{0}, records{0};  // messages into the lobby (each one billed), datagrams in them
    std::atomic<bool> stop{false};
    std::thread th;
    RelayHub(bool server_relay, std::vector<std::pair<uint16_t, bool>> s) : server(server_relay) {
        for (auto [id, asked] : s) seats.push_back({id, asked});
        for (size_t i = 0; i < seats.size(); ++i) {
            seats[i].port->set_sender([this, i](const uint8_t* f, size_t n) { return from_seat(i, f, n); });
            relay::ServerCaps c;
            c.on = server && seats[i].asked;  // the hello reply has "relay" only when asked
            seats[i].port->set_server(c);
            for (auto& o : seats)
                if (o.id != seats[i].id) seats[i].port->set_peer(o.id, server && o.asked && seats[i].asked);
        }
        th = std::thread([this] {
            while (!stop) {
                std::vector<Held> due;
                {
                    std::lock_guard<std::mutex> l(mu);
                    auto now = Clock::now();
                    while (!q.empty() && q.front().due <= now) due.push_back(std::move(q.front())), q.pop_front();
                }
                for (auto& h : due) seats[h.to].port->receive(h.f.data(), h.f.size());
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
        });
    }
    ~RelayHub() {
        stop = true;
        th.join();
    }
    bool from_seat(size_t i, const uint8_t* f, size_t n) {
        ++frames;
        std::map<size_t, std::vector<uint8_t>> by_dest;
        bool ok = relay::parse_frame(f, n, [&](uint16_t m, const uint8_t* d, size_t len) {
            ++records;
            for (size_t j = 0; j < seats.size(); ++j) {
                if (seats[j].id != m || j == i || !server || !seats[i].asked || !seats[j].asked) continue;
                auto& out = by_dest[j];
                if (out.empty()) relay::begin_frame(&out);
                relay::add_record(&out, seats[i].id, d, len);
            }
        });
        CHECK(ok);
        std::lock_guard<std::mutex> l(mu);
        for (auto& [j, out] : by_dest) q.push_back({Clock::now() + std::chrono::milliseconds(delay_ms), j, std::move(out)});
        return true;
    }
    relay::Port* port(size_t i) { return seats[i].port.get(); }
};

// Two carriers (seats 0x10 = a, 0x20 = b) on loopback with a hub; cut_a / cut_b lose the direct datagrams a / b send.
struct RelayPair {
    RelayHub hub;
    Sink sa, sb;
    std::atomic<bool> cut_a{false}, cut_b{false};
    std::unique_ptr<Carrier> a, b;
    ConnId ca = -1, cb = -1;
    RelayPair(bool server, bool a_asks, bool b_asks, UdpCarrierOptions o = {}, unsigned b_hold_ms = 0,
              std::function<void(UdpCarrierOptions* a)> tune_a = nullptr)
        : hub(server, {{0x10, a_asks}, {0x20, b_asks}}) {
        UdpCarrierOptions oa = o, ob = o;
        if (b_hold_ms) ob.back_hold_ms = b_hold_ms;
        oa.relay = hub.port(0), ob.relay = hub.port(1);
        oa.drop_path = [this](size_t, bool relay) { return !relay && cut_a; };
        ob.drop_path = [this](size_t, bool relay) { return !relay && cut_b; };
        if (tune_a) tune_a(&oa);
        a = make_udp_carrier(oa, &sa), b = make_udp_carrier(ob, &sb);
        CHECK(a && b);
        if (!a || !b) return;
        set_peer_address(0x20, htonl(INADDR_LOOPBACK), htons(b->local_port()));
        set_peer_address(0x10, htonl(INADDR_LOOPBACK), htons(a->local_port()));
    }
    ~RelayPair() {
        a.reset(), b.reset();
        clear_peer_addresses();
    }
    void connect() {
        ca = a->connect(loopback(b->local_port(), 4649), 20);
        cb = b->connect(loopback(a->local_port(), 4649), 20);
    }
    bool up() { return a->state(ca) == LinkState::Connected && b->state(cb) == LinkState::Connected; }
    // Relay frames sent in the next `ms` (0 = the link stays off the relay).
    int frames_during(int ms) {
        int f0 = hub.frames;
        std::this_thread::sleep_for(std::chrono::milliseconds(ms));
        return hub.frames - f0;
    }
};

static long long ms_since(Clock::time_point t) {
    return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - t).count();
}

// A message stream both ways (the game sends state every frame); checks order and completeness at the end.
struct Chatter {
    RelayPair& p;
    std::atomic<bool> stop{false};
    std::atomic<int> sent{0};
    int base;
    std::thread th;
    Chatter(RelayPair& rp, int seed, int gap_ms = 20) : p(rp), base(seed) {
        th = std::thread([this, gap_ms] {
            for (int i = 0; !stop; ++i) {
                auto m = pattern(200 + (i * 53) % 900, base + i), r = pattern(60 + i % 40, base + 50000 + i);
                p.a->send(p.ca, m.data(), m.size());
                p.b->send(p.cb, r.data(), r.size());
                ++sent;
                std::this_thread::sleep_for(std::chrono::milliseconds(gap_ms));
            }
        });
    }
    void finish() {
        stop = true;
        th.join();
        int n = sent;
        CHECK(wait_until(5000, [&] { return int(p.sb.count()) >= n && int(p.sa.count()) >= n; }));
        std::lock_guard<std::mutex> la(p.sa.mu), lb(p.sb.mu);
        CHECK(int(p.sb.msgs.size()) == n && int(p.sa.msgs.size()) == n);
        for (int i = 0; i < n && i < int(p.sb.msgs.size()); ++i) CHECK(p.sb.msgs[i] == pattern(200 + (i * 53) % 900, base + i));
        for (int i = 0; i < n && i < int(p.sa.msgs.size()); ++i) CHECK(p.sa.msgs[i] == pattern(60 + i % 40, base + 50000 + i));
    }
};

// Direct works: the link stays direct and the relay carries nothing (probes are direct datagrams).
static void test_relay_stays_direct() {
    RelayPair p(true, true, true);
    p.connect();
    CHECK(wait_until(1000, [&] { return p.up(); }));
    Chatter ch(p, 60000);
    int f = p.frames_during(3500);
    ch.finish();
    std::printf("relay stays direct: %d relay frames\n", f);
    CHECK(f == 0 && p.hub.frames == 0);
    CHECK(p.sa.closed == 0 && p.sb.closed == 0);
}

// No direct path at all: the SYNs go through the relay after 2.5 s, the link comes up there and carries the game;
// once the direct path works again the link leaves the relay after 3 answered probes, not before the 5 s hold.
// b_late: b leaves the relay 2 s after a (as when the two probe clocks differ); a must not follow b back onto it.
static void test_relay_fallback_and_back(bool b_late) {
    UdpCarrierOptions o;
    RelayPair p(true, true, true, o, b_late ? 7000 : 0);
    p.cut_a = p.cut_b = true;
    auto t0 = Clock::now();
    p.connect();
    CHECK(wait_until(6000, [&] { return p.up(); }));
    long long up_ms = ms_since(t0);
    auto t_up = Clock::now();
    Chatter ch(p, 70000);
    std::this_thread::sleep_for(std::chrono::milliseconds(500));
    p.cut_a = p.cut_b = false;  // direct path back: 3 probes answered in ~3 s, the hold keeps the relay until 5 s
    auto last_change = Clock::now();
    int last = p.hub.frames;
    while (ms_since(t_up) < (b_late ? 11000 : 10000)) {
        if (p.hub.frames != last) last = p.hub.frames, last_change = Clock::now();
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    long long left_ms = std::chrono::duration_cast<std::chrono::milliseconds>(last_change - t_up).count();
    ch.finish();
    std::printf("relay fallback%s: up after %lld ms through the relay, left it %lld ms later (%d frames, %d datagrams)\n",
                b_late ? " (b leaves late)" : "", up_ms, left_ms, int(p.hub.frames), int(p.hub.records));
    CHECK(up_ms >= 2400 && up_ms < 4000);
    if (b_late) CHECK(left_ms >= 6900 && left_ms < 9000);
    else CHECK(left_ms >= 4900 && left_ms < 7500);
    CHECK(p.frames_during(1500) == 0);
    CHECK(p.up() && p.sa.closed == 0 && p.sb.closed == 0);
}

// A direct link that dies mid-session moves to the relay after 2.5 s without the game seeing a drop, and comes back
// when the path does. one_way: only a's datagrams are lost (b stops hearing a; a must follow b to the relay).
static void test_relay_failover(bool one_way) {
    RelayPair p(true, true, true);
    p.connect();
    CHECK(wait_until(1000, [&] { return p.up(); }));
    Chatter ch(p, one_way ? 90000 : 80000);
    std::this_thread::sleep_for(std::chrono::milliseconds(1500));
    CHECK(p.hub.frames == 0);
    auto t_cut = Clock::now();
    p.cut_a = true;
    p.cut_b = !one_way;
    CHECK(wait_until(5000, [&] { return p.hub.frames > 0; }));
    long long moved_ms = ms_since(t_cut);
    std::this_thread::sleep_for(std::chrono::milliseconds(4000));
    CHECK(p.up());
    int on_relay = p.frames_during(1000);
    std::printf("relay failover (%s): on the relay %lld ms after the cut, %d frames/s while there, %d datagrams in "
                "%d messages so far\n", one_way ? "one way" : "both ways", moved_ms, on_relay, int(p.hub.records),
                int(p.hub.frames));
    CHECK(moved_ms >= 2300 && moved_ms < 4000);
    CHECK(on_relay > 10);  // both carriers are there (each one pings at least once a second, the chatter at 50/s)
    p.cut_a = p.cut_b = false;
    std::this_thread::sleep_for(std::chrono::milliseconds(4500));  // 3 probes answered; hold long over
    CHECK(p.frames_during(1500) == 0);
    ch.finish();
    CHECK(p.up() && p.sa.closed == 0 && p.sb.closed == 0);
}

// Old peer (no "relay" in its hello / signal) or old lobby (no "relay" in the hello reply): exactly as before, never a
// relay frame; the connect fails at its timeout.
static void test_relay_old(bool server, bool b_asks, const char* what) {
    UdpCarrierOptions o;
    o.connect_timeout_ms = 3500;
    RelayPair p(server, true, b_asks, o);
    p.cut_a = p.cut_b = true;
    p.connect();
    CHECK(wait_until(5000, [&] { return p.a->state(p.ca) == LinkState::Closed && p.b->state(p.cb) == LinkState::Closed; }));
    CHECK(wait_until(1000, [&] {  // the state changes just before the sink is told
        std::lock_guard<std::mutex> la(p.sa.mu), lb(p.sb.mu);
        return p.sa.closed && p.sb.closed;
    }));
    std::printf("relay %s: %d relay frames, connect %s\n", what, int(p.hub.frames),
                p.sa.reason == CloseReason::Timeout ? "timed out" : "?");
    CHECK(p.hub.frames == 0 && p.sa.reason == CloseReason::Timeout && p.sb.reason == CloseReason::Timeout);
}

// DCP_FORCE_RELAY: relay only from the first SYN (no 2.5 s wait), direct datagrams never sent nor taken.
static void test_relay_forced() {
    UdpCarrierOptions o;
    o.force_relay = 1;
    RelayPair p(true, true, true, o);
    auto t0 = Clock::now();
    p.connect();
    CHECK(wait_until(2000, [&] { return p.up(); }));
    std::printf("relay forced: up after %lld ms\n", ms_since(t0));
    Chatter ch(p, 95000);
    std::this_thread::sleep_for(std::chrono::milliseconds(1500));
    ch.finish();
    CHECK(p.frames_during(1000) > 0);
}

// ---- RTT learning (a path slower than the RTO the link starts with) ----
// Two UDP sockets between carriers a and b that hold every datagram for delay_ms (one way). Once `moved`,
// b reaches a from another IP address and the old one is dead.
struct DelayPipe {
    SOCKET ra = socket(AF_INET, SOCK_DGRAM, 0), rb = socket(AF_INET, SOCK_DGRAM, 0);  // a talks to ra, b to rb
    SOCKET rc = socket(AF_INET, SOCK_DGRAM, 0);  // b's new address
    uint16_t pa = 0, pb = 0, pc = 0;
    std::atomic<bool> stop{false}, moved{false};
    std::thread th;
    DelayPipe(uint16_t a_port, uint16_t b_port, int delay_ms) {
        sockaddr_in any{};
        any.sin_family = AF_INET, any.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        for (auto [s, p] : {std::pair{ra, &pa}, std::pair{rb, &pb}, std::pair{rc, &pc}}) {
            sockaddr_in a = any;
            if (p == &pc) a.sin_addr.s_addr = htonl(INADDR_LOOPBACK + 1);
            int al = sizeof a;
            CHECK(bind(s, reinterpret_cast<sockaddr*>(&a), sizeof a) == 0);
            getsockname(s, reinterpret_cast<sockaddr*>(&a), &al);
            *p = ntohs(a.sin_port);
        }
        th = std::thread([this, any, a_port, b_port, delay_ms] {
            struct Held { Clock::time_point due; bool to_b; std::vector<char> d; };
            std::deque<Held> q;
            char buf[2048];
            while (!stop) {
                fd_set rs;
                FD_ZERO(&rs);
                FD_SET(ra, &rs);
                FD_SET(rb, &rs);
                FD_SET(rc, &rs);
                timeval tv{0, 1000};
                if (select(0, &rs, nullptr, nullptr, &tv) > 0)
                    for (SOCKET s : {ra, rb, rc})
                        if (FD_ISSET(s, &rs)) {
                            int n = recv(s, buf, sizeof buf, 0);
                            if (n > 0 && (s == rb || s == (moved ? rc : ra)))
                                q.push_back({Clock::now() + std::chrono::milliseconds(delay_ms), s != rb, {buf, buf + n}});
                        }
                for (auto now = Clock::now(); !q.empty() && q.front().due <= now; q.pop_front()) {
                    const bool to_b = q.front().to_b;
                    const auto& d = q.front().d;
                    sockaddr_in to = any;
                    to.sin_port = htons(to_b ? b_port : a_port);
                    sendto(to_b ? rb : moved ? rc : ra, d.data(), int(d.size()), 0, reinterpret_cast<const sockaddr*>(&to), sizeof to);
                }
            }
        });
    }
    ~DelayPipe() {
        stop = true;
        th.join();
        closesocket(ra), closesocket(rb), closesocket(rc);
    }
};

// The peer's address changes mid-session (another network). Its datagrams then come from an address no link has; only
// its probes still find the link, and are answered. The link must go over the relay instead of timing out, and come
// back to direct on the new address.
static void test_relay_new_address() {
    RelayHub hub(true, {{0x10, true}, {0x20, true}});
    Sink sa, sb;
    UdpCarrierOptions oa, ob;
    oa.relay = hub.port(0), ob.relay = hub.port(1);
    oa.back_hold_ms = ob.back_hold_ms = 1500;
    auto a = make_udp_carrier(oa, &sa), b = make_udp_carrier(ob, &sb);
    CHECK(a && b);
    if (!a || !b) return;
    DelayPipe pipe(a->local_port(), b->local_port(), 2);
    set_peer_address(0x20, htonl(INADDR_LOOPBACK), htons(pipe.pa));
    set_peer_address(0x10, htonl(INADDR_LOOPBACK), htons(pipe.pb));
    ConnId ca = a->connect(loopback(pipe.pa, 4649), 20), cb = b->connect(loopback(pipe.pb, 4649), 20);
    auto up = [&] { return a->state(ca) == LinkState::Connected && b->state(cb) == LinkState::Connected; };
    CHECK(wait_until(3000, up));
    int sent = 0, refused = 0;
    auto chat = [&](int ms) {
        const uint8_t m[3] = {9, 9, 9};
        for (auto end = Clock::now() + std::chrono::milliseconds(ms); Clock::now() < end; ++sent) {
            refused += !a->send(ca, m, 3), refused += !b->send(cb, m, 3);
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
    };
    chat(1200);
    CHECK(hub.frames == 0);
    pipe.moved = true;
    auto t0 = Clock::now();
    std::thread chatter([&] { chat(13000); });
    CHECK(wait_until(9000, [&] { return hub.frames > 0; }));
    long long moved_ms = ms_since(t0);
    std::this_thread::sleep_for(std::chrono::milliseconds(6000));  // 3 answered probes; the hold is over long before
    int f0 = hub.frames;
    std::this_thread::sleep_for(std::chrono::milliseconds(1500));
    int still = hub.frames - f0;
    chatter.join();
    CHECK(wait_until(3000, [&] { return int(sa.count()) == sent && int(sb.count()) == sent; }));
    std::printf("relay new address: on the relay %lld ms after the change, %d frames, %d of %d + %d of %d messages\n", moved_ms,
                f0, int(sa.count()), sent, int(sb.count()), sent);
    CHECK(moved_ms >= 3000 && moved_ms < 5500);
    CHECK(still == 0 && refused == 0);
    CHECK(up() && sa.closed == 0 && sb.closed == 0);
    a.reset(), b.reset();
    clear_peer_addresses();
}

// b starts long after a (a slower load), when a already sends its SYNs through the relay too. With a direct path the link
// must come up there and stay there; without one it comes up through the relay once b's first second is over.
static void test_relay_late_start(bool direct) {
    int frames = 0, rounds = direct ? 8 : 1;
    long long up_ms = 0;
    for (int i = 0; i < rounds; ++i) {
        RelayPair p(true, true, true, {}, 0, [](UdpCarrierOptions* oa) { oa->relay_after_ms = 200; });
        p.hub.delay_ms = 60;
        p.cut_a = p.cut_b = !direct;
        p.ca = p.a->connect(loopback(p.b->local_port(), 4649), 20);
        std::this_thread::sleep_for(std::chrono::milliseconds(500 + 31 * i));
        CHECK(p.hub.frames > 0);
        auto t0 = Clock::now();
        p.cb = p.b->connect(loopback(p.a->local_port(), 4649), 20);
        CHECK(wait_until(3000, [&] { return p.up(); }));
        up_ms = std::max(up_ms, ms_since(t0));
        std::this_thread::sleep_for(std::chrono::milliseconds(100));  // the last SYNs through the lobby arrive
        if (direct) {
            Chatter ch(p, 98000 + 100 * i);
            frames += p.frames_during(400);
            ch.finish();
        }
        CHECK(p.up() && p.sa.closed == 0 && p.sb.closed == 0);
    }
    std::printf("relay late start (%s): up after %lld ms at most, %d relay frames afterwards\n",
                direct ? "direct path" : "no direct path", up_ms, frames);
    if (direct) CHECK(frames == 0 && up_ms < 1000);
    else CHECK(up_ms >= 900 && up_ms < 2000);
}

// Three moves to the relay in a short time and the link stays there; with a while of steady direct play in between it goes
// back every time.
static void test_relay_forgets_moves(bool steady) {
    UdpCarrierOptions o;
    o.failover_ms = 400, o.probe_ms = 100, o.back_hold_ms = 300, o.steady_ms = steady ? 600 : 60000;
    RelayPair p(true, true, true, o);
    p.connect();
    CHECK(wait_until(1000, [&] { return p.up(); }));
    Chatter ch(p, 97000);
    int back = 0;
    for (int i = 0; i < 5; ++i) {
        int f0 = p.hub.frames;
        p.cut_a = p.cut_b = true;
        CHECK(wait_until(3000, [&] { return p.hub.frames > f0; }));
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        p.cut_a = p.cut_b = false;
        std::this_thread::sleep_for(std::chrono::milliseconds(1300));
        back += p.frames_during(500) == 0;
    }
    ch.finish();
    std::printf("relay moves (%s): back on the direct path after %d of 5\n", steady ? "steady in between" : "in a row", back);
    CHECK(steady ? back == 5 : back == 2);
    CHECK(p.up() && p.sa.closed == 0 && p.sb.closed == 0);
}

// What carrier a does: its smoothed RTT over time and the DATA datagrams it sends (messages here are > 40 bytes,
// every other datagram type is shorter). loss_pct of all its datagrams are lost.
struct RttWatch {
    std::mutex mu;
    std::vector<std::pair<Clock::time_point, double>> srtt;
    std::atomic<int> data{0};
    int loss_pct = 0;
    uint32_t rnd = 12345;
    void attach(UdpCarrierOptions* o) {
        o->on_rtt = [this](double s) { std::lock_guard<std::mutex> l(mu); srtt.push_back({Clock::now(), s}); };
        auto prev = o->drop_path;
        o->drop_path = [this, prev](size_t len, bool relay) {
            if (prev && prev(len, relay)) return true;
            if (len > 40) ++data;
            rnd = rnd * 1664525u + 1013904223u;
            return int((rnd >> 16) % 100) < loss_pct;
        };
    }
    // ms from t0 until srtt is within 25 % (at least 30 ms: clock ticks, relay batching) of rtt; -1 = never.
    long long learned_ms(Clock::time_point t0, int rtt) {
        std::lock_guard<std::mutex> l(mu);
        for (auto& [t, s] : srtt)
            if (t >= t0 && std::abs(s - rtt) <= std::max(30.0, rtt * 0.25))
                return std::chrono::duration_cast<std::chrono::milliseconds>(t - t0).count();
        return -1;
    }
    double last() { std::lock_guard<std::mutex> l(mu); return srtt.empty() ? 100 : srtt.back().second; }
};

// Game traffic as seen over the relay: camp = one small message every ~320 ms, stage = one per frame
// pair, join = the big state transfer (more than the relay window).
struct Traffic { const char* name; int gap_ms; size_t size; int count; };
constexpr Traffic kCamp{"camp", 320, 90, 32}, kStage{"stage", 33, 110, 250}, kJoin{"join", 1500, 60000, 5};

struct RttResult { long long learned; double srtt; int frags, data; bool ok; };
static double resend_pct(const RttResult& r) { return 100.0 * (r.data - r.frags) / r.frags; }

static RttResult run_rtt(const Traffic& tr, bool relay, int rtt, int loss_pct) {
    RttWatch wa, wb;
    wa.loss_pct = wb.loss_pct = loss_pct;
    wb.rnd = 777;
    Sink sa, sb;
    UdpCarrierOptions oa, ob;
    wa.attach(&oa), wb.attach(&ob);
    std::unique_ptr<RelayHub> hub;
    if (relay) {
        hub = std::make_unique<RelayHub>(true, std::vector<std::pair<uint16_t, bool>>{{0x10, true}, {0x20, true}});
        hub->delay_ms = rtt / 2;
        oa.relay = hub->port(0), ob.relay = hub->port(1);
        oa.force_relay = ob.force_relay = 1;
    }
    auto a = make_udp_carrier(oa, &sa), b = make_udp_carrier(ob, &sb);
    std::unique_ptr<DelayPipe> pipe;
    uint16_t to_b = b->local_port(), to_a = a->local_port();
    if (relay) {
        set_peer_address(0x20, htonl(INADDR_LOOPBACK), htons(to_b));
        set_peer_address(0x10, htonl(INADDR_LOOPBACK), htons(to_a));
    } else {
        pipe = std::make_unique<DelayPipe>(to_a, to_b, rtt / 2);
        to_b = pipe->pa, to_a = pipe->pb;
    }
    ConnId ca = a->connect(loopback(to_b, 4649), 20), cb = b->connect(loopback(to_a, 4649), 20);
    RttResult r{-1, 0, 0, 0, false};
    r.ok = wait_until(6000, [&] { return a->state(ca) == LinkState::Connected && b->state(cb) == LinkState::Connected; });
    auto t0 = Clock::now();
    for (int i = 0; i < tr.count; ++i) {
        auto m = pattern(tr.size, 40000 + i), n = pattern(tr.size, 50000 + i);
        a->send(ca, m.data(), m.size()), b->send(cb, n.data(), n.size());
        r.frags += int((tr.size + 1199) / 1200);
        std::this_thread::sleep_until(t0 + std::chrono::milliseconds(tr.gap_ms) * (i + 1));
    }
    r.ok &= wait_until(20000, [&] {
        return int(sa.count()) >= tr.count && int(sb.count()) >= tr.count && !a->queued_bytes(ca) && !b->queued_bytes(cb);
    });
    for (int i = 0; i < tr.count && r.ok; ++i)
        r.ok = sb.msgs[i] == pattern(tr.size, 40000 + i) && sa.msgs[i] == pattern(tr.size, 50000 + i);
    r.ok &= sa.closed == 0 && sb.closed == 0;
    r.learned = wa.learned_ms(t0, rtt), r.srtt = wa.last(), r.data = wa.data;
    a.reset(), b.reset();
    if (relay) clear_peer_addresses();
    std::printf("rtt %-5s %-6s %4d ms, loss %d%%: srtt right after %5lld ms (last %4.0f), %4d fragments, %4d datagrams "
                "(%.0f%% resent)%s\n", tr.name, relay ? "relay" : "direct", rtt, loss_pct, r.learned, r.srtt, r.frags,
                r.data, resend_pct(r), r.ok ? "" : "  NOT DELIVERED");
    std::fflush(stdout);
    return r;
}

// With an RTT of 800 ms every ACK gap is longer than the starting RTO (300 ms) in camp and join traffic. The link must
// still learn the RTT within a few round trips and then stop resending.
static void test_rtt_learning() {
    for (bool relay : {false, true})
        for (const Traffic* tr : {&kCamp, &kStage, &kJoin}) {
            RttResult r = run_rtt(*tr, relay, 800, 0);
            CHECK(r.ok);
            CHECK(r.learned >= 0 && r.learned < 4000);
            CHECK(resend_pct(r) < 60);
        }
}

// Direct link (loopback) -> relay with 800 ms -> direct again, in camp traffic: each path's RTT is learned anew.
static void test_rtt_path_switch() {
    RttWatch w;
    std::mutex mu;
    std::vector<std::pair<Clock::time_point, bool>> moves;  // a's DATA path changes (true = relay)
    std::atomic<bool> on_relay{false};
    UdpCarrierOptions o;
    RelayPair p(true, true, true, o, 0, [&](UdpCarrierOptions* oa) {
        w.attach(oa);
        auto prev = oa->drop_path;
        oa->drop_path = [&, prev](size_t len, bool relay) {
            if (len > 40 && relay != on_relay) {
                std::lock_guard<std::mutex> l(mu);
                on_relay = relay, moves.push_back({Clock::now(), relay});
            }
            return prev(len, relay);
        };
    });
    p.hub.delay_ms = 400;
    p.connect();
    CHECK(wait_until(1000, [&] { return p.up(); }));
    Chatter ch(p, 65000, 320);
    std::this_thread::sleep_for(std::chrono::milliseconds(2500));
    double before = w.last();
    p.cut_a = p.cut_b = true;
    CHECK(wait_until(6000, [&] { return on_relay.load(); }));
    int sent0 = ch.sent, data0 = w.data;
    std::this_thread::sleep_for(std::chrono::milliseconds(8000));
    double there = w.last();
    int sent1 = ch.sent - sent0, data1 = w.data - data0;
    p.cut_a = p.cut_b = false;
    CHECK(wait_until(10000, [&] { return !on_relay; }));
    std::this_thread::sleep_for(std::chrono::milliseconds(5000));
    double back = w.last();
    ch.finish();
    std::vector<std::pair<Clock::time_point, bool>> seen;
    {
        std::lock_guard<std::mutex> l(mu);  // not held over carrier calls: the hook takes it under the carrier's lock
        seen = moves;
    }
    CHECK(seen.size() == 2);
    if (seen.size() != 2) return;
    long long to_relay = w.learned_ms(seen[0].first, 800), to_direct = w.learned_ms(seen[1].first, 1);
    std::printf("rtt path switch: direct srtt %.0f; relay (800 ms) right after %lld ms, srtt %.0f, %d datagrams for %d "
                "messages; direct again right after %lld ms, srtt %.0f\n", before, to_relay, there, data1, sent1,
                to_direct, back);
    CHECK(to_relay >= 0 && to_relay < 4000);
    CHECK(to_direct >= 0 && to_direct < 3000);
    CHECK(p.up() && p.sa.closed == 0 && p.sb.closed == 0);
}

static void rtt_bench() {
    for (const Traffic* tr : {&kCamp, &kStage})
        for (bool relay : {false, true})
            for (auto [rtt, loss] : {std::pair{1, 0}, {50, 0}, {300, 0}, {800, 0}, {800, 5}, {50, 5}})
                if (!relay || rtt >= 300) run_rtt(*tr, relay, rtt, loss);
    run_rtt(kJoin, false, 50, 0), run_rtt(kJoin, false, 800, 0), run_rtt(kJoin, true, 800, 0);
}

int main(int argc, char** argv) {
    auto t0 = Clock::now();
    if (argc > 1 && std::strcmp(argv[1], "--live-stun") == 0) {
        live_stun();
        return g_fail ? 1 : 0;
    }
    if (argc > 2 && std::strcmp(argv[1], "--live-check") == 0) {  // launcher "Test connection" against a lobby URL
        OnlineCheck r = run_online_check(argv[2], "LiveCheck", true, 47998);
        std::printf("lobby: %s %s (%d ms)\nstun: %s %s:%u nat_same %d\nupnp: %s\nverdict: %s\n", r.lobby_msg.c_str(),
                    r.your_ip.c_str(), r.lobby_ms, r.stun_msg.c_str(), r.public_ip.c_str(), r.public_port, r.nat_same,
                    r.upnp_msg.c_str(), r.verdict.c_str());
        return r.lobby_ok && r.stun_ok ? 0 : 1;
    }
    if (argc > 1 && std::strcmp(argv[1], "--live-upnp") == 0) {
        live_upnp();
        return 0;
    }
    _putenv("DCP_STUN=0");  // the Rudp sockets below must not query real servers
    if (argc > 1 && std::strcmp(argv[1], "--rtt") == 0) {  // only the RTT cases
        test_rtt_learning();
        test_rtt_path_switch();
        return g_fail ? 1 : 0;
    }
    if (argc > 1 && std::strcmp(argv[1], "--rtt-bench") == 0) {
        rtt_bench();
        return 0;
    }
    const bool relay_only = argc > 1 && std::strcmp(argv[1], "--relay") == 0;
    if (!relay_only) {
    test_stun_codec();
    test_upnp_toggle();
    test_stun_carrier();
    test_stun_keepalive();
    test_upnp_hook();
    test_reflexive_port();
    test_reflexive_two_peers();
    test_own_echo();
    test_peer_port_change();
    test_lan_candidate();
    test_carrier_lossy();
    test_carrier_blackout();
    test_carrier_long_rtt();
    }
    test_relay_codec();
    test_relay_port();
    test_relay_forced();
    test_relay_stays_direct();
    test_relay_old(true, false, "old peer");
    test_relay_old(false, true, "old lobby");
    test_relay_fallback_and_back(false);
    test_relay_fallback_and_back(true);
    test_relay_failover(false);
    test_relay_failover(true);
    test_relay_new_address();
    test_relay_late_start(true);
    test_relay_late_start(false);
    test_relay_forgets_moves(true);
    test_relay_forgets_moves(false);
    test_rtt_learning();
    test_rtt_path_switch();
    if (!relay_only) {
        test_rudp();
        test_rebind();
        test_peer_table();
    }
    double ms = std::chrono::duration<double, std::milli>(Clock::now() - t0).count();
    std::printf("%s (%.0f ms)\n", g_fail ? "FAILED" : "all net tests passed", ms);
    return g_fail ? 1 : 0;
}
