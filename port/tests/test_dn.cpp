// 'DN' carrier tests on loopback: two DnCarriers, or one DnCarrier and a raw
// UDP socket playing the peer byte by byte. Carrier A always uses the global peer table, set up through the free
// functions in net/dn_peers.h exactly as the lobby side does; carrier B uses its own net::dn::Table (dn_table.h),
// because one process has only one global table and B needs a different own account. The relay is an in-process
// fake: each side's relay sender rewrites the member field to its own member id (as the lobby does) and hands the
// frame to the other side's relay_receive.
#include <winsock2.h>
#include <ws2tcpip.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "net/carrier.h"
#include "net/crypto.h"
#include "net/dn_carrier.h"
#include "net/dn_peers.h"
#include "net/dn_table.h"

using namespace dcp::net;
namespace dn = ::net::dn;
using Clock = std::chrono::steady_clock;

static int g_fail = 0, g_cases = 0, g_failed_cases = 0;
#define CHECK(c) do { if (!(c)) { std::printf("  FAIL %s:%d %s\n", __FILE__, __LINE__, #c); ++g_fail; } } while (0)

static const uint8_t kKey[16] = {0x8a, 0x31, 0x5c, 0x02, 0x11, 0x22, 0x33, 0x44,
                                 0x55, 0x66, 0x77, 0x88, 0x99, 0xaa, 0xbb, 0xcc};
constexpr uint64_t kAccA = 0x00c0ffee12345679ull, kAccB = 0x0000000000abcdefull, kAccR = 0x0123456789abcdefull;
constexpr uint16_t kMemA = 0x10, kMemB = 0x20;

static long long ms_since(Clock::time_point t) {
    return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - t).count();
}
static bool wait_until(int ms, const std::function<bool()>& pred) {
    auto end = Clock::now() + std::chrono::milliseconds(ms);
    while (!pred()) {
        if (Clock::now() > end) return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return true;
}
static void sleep_ms(int ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); }
static std::vector<uint8_t> pattern(size_t n, uint32_t seed) {
    std::vector<uint8_t> v(n);
    uint32_t x = seed * 2654435761u + 1;
    for (auto& b : v) x = x * 1664525u + 1013904223u, b = uint8_t(x >> 24);
    return v;
}
static std::vector<uint8_t> bytes(const char* s) { return std::vector<uint8_t>(s, s + std::strlen(s)); }
static void put32(uint8_t* p, uint32_t v) { for (int i = 0; i < 4; ++i) p[i] = uint8_t(v >> (8 * i)); }
static void put64(uint8_t* p, uint64_t v) { for (int i = 0; i < 8; ++i) p[i] = uint8_t(v >> (8 * i)); }
static uint32_t get32(const uint8_t* p) { return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24; }
static uint64_t get64(const uint8_t* p) { return uint64_t(get32(p)) | uint64_t(get32(p + 4)) << 32; }
static uint16_t be16(const uint8_t* p) { return uint16_t(p[0] << 8 | p[1]); }
static uint32_t be32(const uint8_t* p) { return uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | p[3]; }

static dn::Candidate cand(uint16_t port) { return {htonl(INADDR_LOOPBACK), htons(port)}; }
static PeerAddr addr(uint16_t port) {
    PeerAddr p;
    p.ip_be = htonl(INADDR_LOOPBACK), p.port_be = htons(port), p.vport = 4649;
    return p;
}
static PeerAddr relay_addr(uint16_t member) {
    PeerAddr p;
    p.ip_be = dn::relay_ip_be(), p.port_be = dn::relay_port_be(member), p.vport = 4649;
    return p;
}
static void reset_global() {
    dn::clear_room_secret();
    dn::set_relay_sender(nullptr);
    dn::set_relay_capability(false);
    dn::set_relay_paused(false);
}

struct Sink final : CarrierSink {
    std::mutex mu;
    int connected = 0, closed = 0;
    ConnId last_conn = -1;
    CloseReason reason = CloseReason::Local;
    std::vector<std::vector<uint8_t>> msgs;
    void on_connected(ConnId c) override { std::lock_guard<std::mutex> l(mu); ++connected, last_conn = c; }
    void on_message(ConnId, const uint8_t* d, size_t n) override {
        std::lock_guard<std::mutex> l(mu);
        msgs.emplace_back(d, d + n);
    }
    void on_closed(ConnId, CloseReason r) override { std::lock_guard<std::mutex> l(mu); ++closed, reason = r; }
    size_t count() { std::lock_guard<std::mutex> l(mu); return msgs.size(); }
    int n_conn() { std::lock_guard<std::mutex> l(mu); return connected; }
    int n_closed() { std::lock_guard<std::mutex> l(mu); return closed; }
};

// Two carriers: A on the global table, B on its own. introduce = each table knows the other side.
struct Pair {
    dn::Table tb;
    Sink sa, sb;
    std::unique_ptr<Carrier> a, b;
    std::atomic<int> a_to_b_bad_member{0}, relay_frames{0};
    bool make(DnCarrierOptions oa, DnCarrierOptions ob, bool introduce_a_to_b = true, const uint8_t* key_b = kKey) {
        reset_global();
        oa.table = nullptr;
        ob.table = &tb;
        a = make_dn_carrier(oa, &sa);
        b = make_dn_carrier(ob, &sb);
        CHECK(a && b);
        if (!a || !b) return false;
        dn::set_room_secret(kKey, kAccA);  // lobby side of A: create/join reply, then 'peer' events
        dn::set_peer_identity(kMemB, kAccB, {cand(b->local_port())});
        tb.set_room_secret(key_b, kAccB);
        if (introduce_a_to_b) tb.set_peer_identity(kMemA, kAccA, {cand(a->local_port())});
        return true;
    }
    void wire_relay() {
        dn::set_relay_capability(true);
        tb.set_relay_capability(true);
        dn::set_relay_sender([this](const uint8_t* f, size_t n) {
            std::vector<uint8_t> v(f, f + n);
            if (be16(v.data() + 8) != kMemB) ++a_to_b_bad_member;
            v[8] = 0, v[9] = kMemA;  // the lobby replaces the destination with the sender
            ++relay_frames;
            tb.relay_receive(v.data(), v.size());
            return true;
        });
        tb.set_relay_sender([this](const uint8_t* f, size_t n) {
            std::vector<uint8_t> v(f, f + n);
            if (be16(v.data() + 8) != kMemA) ++a_to_b_bad_member;
            v[8] = 0, v[9] = kMemB;
            ++relay_frames;
            dn::relay_receive(v.data(), v.size());
            return true;
        });
    }
    bool both_connected(ConnId ca, ConnId cb) {
        return a->state(ca) == LinkState::Connected && b->state(cb) == LinkState::Connected && sa.n_conn() == 1 &&
               sb.n_conn() == 1;
    }
};

// Exchanges n messages each way and checks order and content.
static void exchange(Pair& p, ConnId ca, ConnId cb, int n, size_t max_size, int wait_ms, uint32_t seed) {
    size_t a0 = p.sa.count(), b0 = p.sb.count();
    auto size_of = [&](int i) { return size_t(1 + (i * 7919u) % max_size); };
    for (int i = 0; i < n; ++i) {
        auto m = pattern(size_of(i), seed + i);
        CHECK(p.a->send(ca, m.data(), m.size()));
        auto r = pattern(size_of(i) / 2 + 1, seed + 50000 + i);
        CHECK(p.b->send(cb, r.data(), r.size()));
    }
    CHECK(wait_until(wait_ms, [&] { return p.sb.count() == b0 + n && p.sa.count() == a0 + n; }));
    std::lock_guard<std::mutex> l1(p.sa.mu), l2(p.sb.mu);
    for (int i = 0; i < n && b0 + i < p.sb.msgs.size(); ++i) CHECK(p.sb.msgs[b0 + i] == pattern(size_of(i), seed + i));
    for (int i = 0; i < n && a0 + i < p.sa.msgs.size(); ++i)
        CHECK(p.sa.msgs[a0 + i] == pattern(size_of(i) / 2 + 1, seed + 50000 + i));
}

// ---------------------------------------------------------------- carrier pairs

// One side calls connect first and is connected by the other side's HELLO_ACK before that side's game asks; the
// other side's link waits (opened by the peer) with the first messages held until its connect() attaches.
static void one_side_first(bool a_first) {
    Pair p;
    if (!p.make({}, {})) return;
    Carrier& first = a_first ? *p.a : *p.b;
    Carrier& second = a_first ? *p.b : *p.a;
    Sink& s1 = a_first ? p.sa : p.sb;
    Sink& s2 = a_first ? p.sb : p.sa;
    ConnId c1 = first.connect(addr(second.local_port()), 20);
    CHECK(c1 >= 0 && first.state(c1) != LinkState::Closed);
    CHECK(wait_until(1000, [&] { return s1.n_conn() == 1; }));
    auto m1 = bytes("first message"), m2 = pattern(5000, 7);
    CHECK(first.send(c1, m1.data(), m1.size()));
    CHECK(first.send(c1, m2.data(), m2.size()));
    CHECK(wait_until(1000, [&] { return first.queued_bytes(c1) == 0; }));  // acked by the waiting link
    CHECK(s2.n_conn() == 0 && s2.count() == 0);
    ConnId c2 = second.connect(addr(first.local_port()), 20);
    CHECK(c2 >= 0);
    CHECK(wait_until(1000, [&] { return s2.n_conn() == 1 && s2.count() == 2; }));
    if (s2.count() == 2) CHECK(s2.msgs[0] == m1 && s2.msgs[1] == m2);
    auto r = bytes("answer");
    CHECK(second.send(c2, r.data(), r.size()));
    CHECK(wait_until(1000, [&] { return s1.count() == 1; }));
    CHECK(s1.n_conn() == 1 && s2.n_conn() == 1 && s1.n_closed() == 0 && s2.n_closed() == 0);
}

static void case_connect_a_to_b() { one_side_first(true); }
static void case_connect_b_to_a() { one_side_first(false); }

static void case_simultaneous() {
    Pair p;
    if (!p.make({}, {})) return;
    auto t0 = Clock::now();
    ConnId ca = p.a->connect(addr(p.b->local_port()), 20), cb = p.b->connect(addr(p.a->local_port()), 20);
    CHECK(ca >= 0 && cb >= 0);
    CHECK(wait_until(1000, [&] { return p.both_connected(ca, cb); }));
    std::printf("  connected in %lld ms\n", ms_since(t0));
    exchange(p, ca, cb, 50, 3000, 2000, 100);
    sleep_ms(50);
    CHECK(p.sa.n_conn() == 1 && p.sb.n_conn() == 1);
    // A second connect to the same peer (same address, or its relay pseudo address) is refused: one link per account.
    CHECK(p.a->connect(addr(p.b->local_port()), 20) == -1);
    CHECK(p.a->connect(relay_addr(kMemB), 20) == -1);
}

static void case_wrong_key() {
    uint8_t other[16];
    std::memcpy(other, kKey, 16);
    other[5] ^= 1;
    DnCarrierOptions o;
    o.connect_timeout_ms = 1000;
    Pair p;
    if (!p.make(o, o, true, other)) return;
    ConnId ca = p.a->connect(addr(p.b->local_port()), 20), cb = p.b->connect(addr(p.a->local_port()), 20);
    CHECK(wait_until(2500, [&] { return p.sa.n_closed() == 1 && p.sb.n_closed() == 1; }));
    CHECK(p.sa.n_conn() == 0 && p.sb.n_conn() == 0);
    CHECK(p.sa.reason == CloseReason::Timeout && p.sb.reason == CloseReason::Timeout);
    CHECK(p.a->state(ca) == LinkState::Closed && p.b->state(cb) == LinkState::Closed);
}

// B's lobby never introduced A: A's HELLOs are dropped, B's connect to A's address stays pending, then fails.
static void case_not_introduced() {
    DnCarrierOptions oa, ob;
    oa.connect_timeout_ms = 1200;
    ob.pending_timeout_ms = 800;
    Pair p;
    if (!p.make(oa, ob, false)) return;
    auto t0 = Clock::now();
    ConnId ca = p.a->connect(addr(p.b->local_port()), 20), cb = p.b->connect(addr(p.a->local_port()), 20);
    CHECK(ca >= 0 && cb >= 0 && p.b->state(cb) == LinkState::Connecting);
    CHECK(wait_until(2000, [&] { return p.sb.n_closed() == 1; }));
    long long tb = ms_since(t0);
    CHECK(wait_until(2000, [&] { return p.sa.n_closed() == 1; }));
    CHECK(tb >= 700 && tb < 1100);
    CHECK(p.sa.n_conn() == 0 && p.sb.n_conn() == 0 && p.sa.reason == CloseReason::Timeout &&
          p.sb.reason == CloseReason::Timeout);
}

// connect() before the lobby has named the address: pending, then attached when the 'peer' event lands.
static void case_pending_then_known() {
    Pair p;
    if (!p.make({}, {}, false)) return;
    ConnId cb = p.b->connect(addr(p.a->local_port()), 20);
    ConnId ca = p.a->connect(addr(p.b->local_port()), 20);
    auto m = bytes("sent while pending");
    CHECK(p.b->send(cb, m.data(), m.size()));
    CHECK(p.b->queued_bytes(cb) == m.size());
    sleep_ms(300);
    CHECK(p.sa.n_conn() == 0 && p.sb.n_conn() == 0);
    p.tb.set_peer_identity(kMemA, kAccA, {cand(p.a->local_port())});
    CHECK(wait_until(1000, [&] { return p.both_connected(ca, cb); }));
    CHECK(wait_until(1000, [&] { return p.sa.count() == 1; }));
    if (p.sa.count() == 1) CHECK(p.sa.msgs[0] == m);
}

static void case_message_cap() {
    Pair p;
    if (!p.make({}, {})) return;
    ConnId ca = p.a->connect(addr(p.b->local_port()), 20), cb = p.b->connect(addr(p.a->local_port()), 20);
    CHECK(wait_until(1000, [&] { return p.both_connected(ca, cb); }));
    auto big = pattern(0x40000, 77), over = pattern(0x40001, 78);
    CHECK(p.a->send(ca, big.data(), big.size()));
    CHECK(!p.a->send(ca, over.data(), over.size()));
    CHECK(p.a->send(ca, nullptr, 0));  // empty message: one packet, flags 3
    CHECK(wait_until(3000, [&] { return p.sb.count() == 2; }));
    if (p.sb.count() == 2) CHECK(p.sb.msgs[0] == big && p.sb.msgs[1].empty());
    CHECK(p.a->state(ca) == LinkState::Connected);
}

// One datagram in three is lost, at random with a fixed seed: with exactly every third one lost, a packet whose resends
// fall into step with the pattern (data, ACK, ping, data, ..) is lost 30 times in a row, which closes the link.
static void case_loss() {
    struct Loss {
        uint32_t r;
        bool operator()() { return r = r * 1664525u + 1013904223u, (r >> 16) % 3 == 0; }
    } la{12345}, lb{777};
    DnCarrierOptions oa, ob;
    oa.drop = [&](const uint8_t*, size_t, bool) { return la(); };
    ob.drop = [&](const uint8_t*, size_t, bool) { return lb(); };
    Pair p;
    if (!p.make(oa, ob)) return;
    ConnId ca = p.a->connect(addr(p.b->local_port()), 20), cb = p.b->connect(addr(p.a->local_port()), 20);
    CHECK(wait_until(2000, [&] { return p.both_connected(ca, cb); }));
    auto t0 = Clock::now();
    // Load kept modest: with a third of all datagrams lost both ways, a big burst drains at the pace of the map's own
    // rules (RTO floor 100 ms, 33 timer-eligible packets, fast retransmit only across a 10 ms send gap).
    exchange(p, ca, cb, 80, 3000, 30000, 300);
    auto big = pattern(0x10000, 99);
    CHECK(p.a->send(ca, big.data(), big.size()));
    CHECK(wait_until(20000, [&] { return p.sb.count() == 81; }));
    if (p.sb.count() == 81) CHECK(p.sb.msgs[80] == big);
    std::printf("  80 messages each way + 64 KiB, 1 in 3 datagrams lost: %lld ms\n", ms_since(t0));
    CHECK(p.sa.n_closed() == 0 && p.sb.n_closed() == 0);
}

static void case_blackout() {
    std::atomic<bool> dark{false};
    DnCarrierOptions oa, ob;
    oa.drop = ob.drop = [&](const uint8_t*, size_t, bool) { return dark.load(); };
    Pair p;
    if (!p.make(oa, ob)) return;
    ConnId ca = p.a->connect(addr(p.b->local_port()), 20), cb = p.b->connect(addr(p.a->local_port()), 20);
    CHECK(wait_until(1000, [&] { return p.both_connected(ca, cb); }));
    exchange(p, ca, cb, 20, 200, 1000, 700);  // RTT samples
    size_t b0 = p.sb.count();
    dark = true;
    for (int i = 0; i < 200; ++i) {  // 400 packets: more than the 64 window
        auto m = pattern(1500, 800 + i);
        CHECK(p.a->send(ca, m.data(), m.size()));
    }
    sleep_ms(3000);
    dark = false;
    auto lit = Clock::now();
    CHECK(wait_until(4000, [&] { return p.sb.count() == b0 + 200; }));
    std::printf("  3 s blackout: backlog of 200 messages in %lld ms after it\n", ms_since(lit));
    {
        std::lock_guard<std::mutex> l(p.sb.mu);
        for (int i = 0; i < 200 && b0 + i < p.sb.msgs.size(); ++i) CHECK(p.sb.msgs[b0 + i] == pattern(1500, 800 + i));
    }
    CHECK(p.a->state(ca) == LinkState::Connected && p.b->state(cb) == LinkState::Connected);
    CHECK(p.sa.n_closed() == 0 && p.sb.n_closed() == 0);
}

static void case_idle_close() {
    std::atomic<bool> mute_b{false};
    DnCarrierOptions oa, ob;
    oa.idle_timeout_ms = 2000;  // default 10000; shortened for the test
    ob.drop = [&](const uint8_t*, size_t, bool) { return mute_b.load(); };
    Pair p;
    if (!p.make(oa, ob)) return;
    ConnId ca = p.a->connect(addr(p.b->local_port()), 20), cb = p.b->connect(addr(p.a->local_port()), 20);
    CHECK(wait_until(1000, [&] { return p.both_connected(ca, cb); }));
    sleep_ms(2500);  // PINGs keep an idle link alive
    CHECK(p.a->state(ca) == LinkState::Connected && p.sa.n_closed() == 0);
    mute_b = true;
    auto t0 = Clock::now();
    CHECK(wait_until(4000, [&] { return p.sa.n_closed() == 1; }));
    long long ms = ms_since(t0);
    std::printf("  closed %lld ms after the peer went silent\n", ms);
    CHECK(ms >= 900 && ms < 2300);  // 2000 ms after B's last PING, which went out up to 1 s before the mute
    CHECK(p.sa.reason == CloseReason::Timeout && p.a->state(ca) == LinkState::Closed);
    CHECK(!p.a->send(ca, reinterpret_cast<const uint8_t*>("x"), 1));
}

static void case_close_notice() {
    Pair p;
    if (!p.make({}, {})) return;
    ConnId ca = p.a->connect(addr(p.b->local_port()), 20), cb = p.b->connect(addr(p.a->local_port()), 20);
    CHECK(wait_until(1000, [&] { return p.both_connected(ca, cb); }));
    auto t0 = Clock::now();
    p.a->disconnect(ca);
    CHECK(wait_until(500, [&] { return p.sb.n_closed() == 1; }));
    std::printf("  peer saw the CLOSE after %lld ms\n", ms_since(t0));
    CHECK(p.sb.reason == CloseReason::PeerClosed && p.b->state(cb) == LinkState::Closed);
    sleep_ms(50);
    CHECK(p.sa.n_closed() == 0);  // no on_closed for a disconnected connection
    CHECK(p.a->state(ca) == LinkState::Closed);
    // Socket closing (carrier destroyed): reason 2, also a PeerClosed.
    p.b->disconnect(cb);
    ca = p.a->connect(addr(p.b->local_port()), 20), cb = p.b->connect(addr(p.a->local_port()), 20);
    CHECK(wait_until(1000, [&] { return p.sa.n_conn() == 2 && p.sb.n_conn() == 2; }));
    p.b.reset();
    CHECK(wait_until(500, [&] { return p.sa.n_closed() == 1; }));
    CHECK(p.sa.reason == CloseReason::PeerClosed);
}

// Direct path blocked both ways: HELLO goes through the relay after the 2.5 s head start.
static void case_relay_fallback() {
    std::atomic<int> direct{0};
    DnCarrierOptions o;
    o.drop = [&](const uint8_t*, size_t, bool relay) { return !relay && (++direct, true); };
    Pair p;
    if (!p.make(o, o)) return;
    p.wire_relay();
    auto t0 = Clock::now();
    ConnId ca = p.a->connect(addr(p.b->local_port()), 20), cb = p.b->connect(addr(p.a->local_port()), 20);
    CHECK(wait_until(5000, [&] { return p.both_connected(ca, cb); }));
    long long ms = ms_since(t0);
    std::printf("  connected through the relay after %lld ms (%d direct datagrams lost)\n", ms, direct.load());
    CHECK(ms >= 2400 && ms < 3500);
    exchange(p, ca, cb, 20, 5000, 3000, 900);
    CHECK(p.a_to_b_bad_member == 0);
    p.a->disconnect(ca);
    CHECK(wait_until(500, [&] { return p.sb.n_closed() == 1 && p.sb.reason == CloseReason::PeerClosed; }));
}

// DCP_DN_FORCE_RELAY: no direct datagram at all, relay at once; the game may also give the pseudo relay address.
static void case_force_relay() {
    std::atomic<int> direct{0};
    DnCarrierOptions o;
    o.force_relay = 1;
    o.drop = [&](const uint8_t*, size_t, bool relay) { return !relay && (++direct, false); };
    Pair p;
    if (!p.make(o, o)) return;
    p.wire_relay();
    auto t0 = Clock::now();
    ConnId ca = p.a->connect(relay_addr(kMemB), 20), cb = p.b->connect(addr(p.a->local_port()), 20);
    p.a->punch(htonl(INADDR_LOOPBACK), htons(p.b->local_port()));
    CHECK(wait_until(1000, [&] { return p.both_connected(ca, cb); }));
    std::printf("  connected through the relay in %lld ms\n", ms_since(t0));
    exchange(p, ca, cb, 20, 3000, 3000, 1100);
    CHECK(direct == 0);
    // relay.closed: the relay stops for this room (lobby side), the link then times out like any silent link.
    CHECK(dn::relay_usable());
    dn::relay_closed();
    CHECK(!dn::relay_usable());
    dn::set_room_secret(kKey, kAccA);  // a new room / resumed socket starts clean
    CHECK(dn::relay_usable());
}

// ---------------------------------------------------------------- relay frames and budget (Table only)

static std::vector<uint8_t> dn_packet(uint8_t type, size_t len) {
    std::vector<uint8_t> v(len, 0x5a);
    v[0] = 'D', v[1] = 'N', v[2] = 1, v[3] = type;
    return v;
}

static void case_relay_budget() {
    dn::Table t;
    std::atomic<int> frames{0};
    t.set_room_secret(kKey, kAccA);
    t.set_peer_identity(kMemB, kAccB, {});
    t.set_relay_capability(true);
    t.set_relay_sender([&](const uint8_t*, size_t) { ++frames; return true; });
    auto data = dn_packet(3, 100), ping = dn_packet(5, 16);
    int sent_data = 0, sent_ping = 0;
    for (int i = 0; i < 1000; ++i) sent_data += t.relay_send(kMemB, data.data(), data.size());
    for (int i = 0; i < 200; ++i) sent_ping += t.relay_send(kMemB, ping.data(), ping.size());
    std::printf("  frame budget: %d DATA then %d PING of 1000 / 200 tries\n", sent_data, sent_ping);
    CHECK(sent_data >= 540 && sent_data <= 548);  // burst 600 minus the 60-frame reserve
    CHECK(sent_ping >= 58 && sent_ping <= 66);    // the reserve
    CHECK(frames == sent_data + sent_ping);
    sleep_ms(400);                                 // 300 frames/s: ~120 back
    int again = 0;
    for (int i = 0; i < 300; ++i) again += t.relay_send(kMemB, data.data(), data.size());
    CHECK(again >= 50 && again <= 80);

    dn::Table u;
    u.set_room_secret(kKey, kAccA);
    u.set_peer_identity(kMemB, kAccB, {});
    u.set_relay_capability(true);
    u.set_relay_sender([](const uint8_t*, size_t) { return true; });
    auto big = dn_packet(3, 1200), big_ctl = dn_packet(1, 1200);
    int sent_big = 0, sent_ctl = 0;
    for (int i = 0; i < 300; ++i) sent_big += u.relay_send(kMemB, big.data(), big.size());
    for (int i = 0; i < 50; ++i) sent_ctl += u.relay_send(kMemB, big_ctl.data(), big_ctl.size());
    std::printf("  byte budget: %d DATA then %d other of 1216-byte frames\n", sent_big, sent_ctl);
    CHECK(sent_big >= 154 && sent_big <= 157);  // (192 KiB - 8 KiB reserve) / 1216
    CHECK(sent_ctl >= 7 && sent_ctl <= 9);

    // Refusals: size, unknown member, paused, closed, no capability.
    auto too_big = dn_packet(5, 1201);
    CHECK(!t.relay_send(kMemB, too_big.data(), too_big.size()));
    CHECK(!t.relay_send(kMemB, ping.data(), 0));
    sleep_ms(300);
    CHECK(!t.relay_send(0x30, ping.data(), ping.size()));
    t.set_relay_paused(true);
    CHECK(!t.relay_usable() && !t.relay_send(kMemB, ping.data(), ping.size()));
    t.set_relay_paused(false);
    CHECK(t.relay_send(kMemB, ping.data(), ping.size()));
    t.relay_closed();
    CHECK(!t.relay_send(kMemB, ping.data(), ping.size()));
    t.set_room_secret(kKey, kAccA);
    t.set_relay_capability(false);
    CHECK(!t.relay_send(kMemB, ping.data(), ping.size()));
}

static void case_relay_frame_layout() {
    dn::Table t;
    std::vector<uint8_t> f;
    t.set_room_secret(kKey, kAccA);
    t.set_peer_identity(kMemB, kAccB, {});
    t.set_relay_capability(true);
    t.set_relay_sender([&](const uint8_t* d, size_t n) { f.assign(d, d + n); return true; });
    auto pkt = dn_packet(5, 16);
    CHECK(t.relay_send(kMemB, pkt.data(), pkt.size()));
    CHECK(f.size() == 32);
    if (f.size() == 32) {
        const uint8_t head[4] = {0x44, 0x52, 0x01, 0x01};
        CHECK(std::memcmp(f.data(), head, 4) == 0);
        CHECK(be32(f.data() + 4) == 0x8a315c02u);  // token = first 4 key bytes ("8a315c02"), big endian
        CHECK(be16(f.data() + 8) == kMemB);        // destination member
        CHECK(be32(f.data() + 10) == 1);           // frame counter from 1
        CHECK(be16(f.data() + 14) == 16);
        CHECK(std::memcmp(f.data() + 16, pkt.data(), 16) == 0);
    }
    CHECK(t.relay_send(kMemB, pkt.data(), pkt.size()) && f.size() == 32 && be32(f.data() + 10) == 2);
    CHECK(dn::is_relay_addr(htonl(0x7F524C59)) && dn::relay_member(dn::relay_port_be(0x30)) == 0x30 &&
          dn::relay_port_be(0x30) == htons(0x30));

    // Receive checks: token, known member, length, not STUN.
    std::vector<std::pair<uint16_t, std::vector<uint8_t>>> got;
    t.set_relay_deliver([&](uint16_t m, const uint8_t* d, size_t n) { got.push_back({m, {d, d + n}}); });
    auto frame = [&](uint16_t member, const std::vector<uint8_t>& payload) {
        std::vector<uint8_t> v(16 + payload.size());
        v[0] = 'D', v[1] = 'R', v[2] = 1, v[3] = 1;
        std::memcpy(v.data() + 4, kKey, 4);
        v[8] = uint8_t(member >> 8), v[9] = uint8_t(member);
        v[13] = 9;
        v[14] = uint8_t(payload.size() >> 8), v[15] = uint8_t(payload.size());
        std::memcpy(v.data() + 16, payload.data(), payload.size());
        return v;
    };
    auto ok = frame(kMemB, pkt);
    t.relay_receive(ok.data(), ok.size());
    CHECK(got.size() == 1 && got[0].first == kMemB && got[0].second == pkt);
    auto bad = ok;
    bad[5] ^= 1;  // token
    t.relay_receive(bad.data(), bad.size());
    bad = frame(0x30, pkt);  // member not introduced
    t.relay_receive(bad.data(), bad.size());
    bad = ok;
    bad.pop_back();  // length mismatch
    t.relay_receive(bad.data(), bad.size());
    bad = ok;
    bad[3] = 2;  // type
    t.relay_receive(bad.data(), bad.size());
    std::vector<uint8_t> stun_like(20, 0);
    stun_like[1] = 1, stun_like[4] = 0x21, stun_like[5] = 0x12, stun_like[6] = 0xA4, stun_like[7] = 0x42;
    bad = frame(kMemB, stun_like);
    t.relay_receive(bad.data(), bad.size());
    CHECK(got.size() == 1);
}

// ---------------------------------------------------------------- a raw UDP socket as the peer

struct Raw {
    SOCKET s = INVALID_SOCKET;
    uint16_t port = 0;
    Raw() {
        s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        sockaddr_in a{};
        a.sin_family = AF_INET, a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        bind(s, reinterpret_cast<sockaddr*>(&a), sizeof a);
        int al = sizeof a;
        getsockname(s, reinterpret_cast<sockaddr*>(&a), &al);
        port = ntohs(a.sin_port);
        BOOL no_reset = FALSE;
        DWORD ret = 0;
        WSAIoctl(s, _WSAIOW(IOC_VENDOR, 12), &no_reset, sizeof no_reset, nullptr, 0, &ret, nullptr, nullptr);
    }
    ~Raw() { closesocket(s); }
    void send(uint16_t to, const std::vector<uint8_t>& b) {
        sockaddr_in a{};
        a.sin_family = AF_INET, a.sin_addr.s_addr = htonl(INADDR_LOOPBACK), a.sin_port = htons(to);
        sendto(s, reinterpret_cast<const char*>(b.data()), int(b.size()), 0, reinterpret_cast<sockaddr*>(&a), sizeof a);
    }
    // Next 'DN' datagram of this type within ms (others are skipped); empty if none.
    std::vector<uint8_t> recv(uint8_t type, int ms) {
        auto end = Clock::now() + std::chrono::milliseconds(ms);
        std::vector<uint8_t> buf(2048);
        while (Clock::now() < end) {
            fd_set rs;
            FD_ZERO(&rs);
            FD_SET(s, &rs);
            timeval tv{0, 5000};
            if (select(0, &rs, nullptr, nullptr, &tv) <= 0) continue;
            int n = recvfrom(s, reinterpret_cast<char*>(buf.data()), int(buf.size()), 0, nullptr, nullptr);
            if (n >= 4 && buf[0] == 'D' && buf[1] == 'N' && buf[3] == type) return {buf.begin(), buf.begin() + n};
        }
        return {};
    }
    void flush() { while (!recv(0xff, 20).empty()) {} }
};

static std::vector<uint8_t> hello(uint8_t type, uint32_t dst, uint32_t src, uint64_t sender, uint64_t target,
                                  uint32_t nonce, const uint8_t* key = kKey) {
    std::vector<uint8_t> b(48);
    b[0] = 0x44, b[1] = 0x4E, b[2] = 1, b[3] = type;
    put32(&b[4], dst), put32(&b[8], src);
    put64(&b[12], sender), put64(&b[20], target), put32(&b[28], nonce);
    auto mac = ::net::hmac_sha256(key, 16, b.data(), 32);
    std::memcpy(&b[32], mac.data(), 16);
    return b;
}
static std::vector<uint8_t> data_pkt(uint32_t dst, uint32_t src, uint32_t seq, uint32_t ack, uint32_t sack,
                                     uint8_t flags, const std::vector<uint8_t>& payload) {
    std::vector<uint8_t> b(25 + payload.size());
    b[0] = 0x44, b[1] = 0x4E, b[2] = 1, b[3] = 3;
    put32(&b[4], dst), put32(&b[8], src), put32(&b[12], seq), put32(&b[16], ack), put32(&b[20], sack);
    b[24] = flags;
    if (!payload.empty()) std::memcpy(&b[25], payload.data(), payload.size());
    return b;
}
static bool mac_ok(const std::vector<uint8_t>& h) {
    auto mac = ::net::hmac_sha256(kKey, 16, h.data(), 32);
    return h.size() == 48 && std::memcmp(mac.data(), h.data() + 32, 16) == 0;
}
static bool hdr_is(const std::vector<uint8_t>& b, uint8_t type, uint32_t dst, uint32_t src, size_t len) {
    return b.size() == len && b[0] == 0x44 && b[1] == 0x4E && b[2] == 1 && b[3] == type && get32(&b[4]) == dst &&
           get32(&b[8]) == src;
}

constexpr uint32_t kTagR = 0x11223344, kNonceR = 0x55667788;

// A (global table) connects to the raw peer; returns A's link tag (0 on failure).
static uint32_t raw_handshake(Raw& r, Carrier& a, Sink& sa, ConnId* ca, int expect_conn = 1) {
    *ca = a.connect(addr(r.port), 20);
    auto h = r.recv(1, 1000);
    if (h.size() != 48) return 0;
    uint32_t ta = get32(&h[8]);
    r.send(a.local_port(), hello(2, ta, kTagR, kAccR, kAccA, kNonceR));
    if (!wait_until(1000, [&] { return sa.n_conn() == expect_conn; })) return 0;
    return ta;
}
static void raw_setup(Raw& r) {
    reset_global();
    dn::set_room_secret(kKey, kAccA);
    dn::set_peer_identity(kMemB, kAccR, {cand(r.port)});
}

static void case_wire_layout() {
    // The HMAC used to check the carrier's MACs is ::net::hmac_sha256: RFC 4231 test case 2 first.
    {
        const char* k = "Jefe";
        const char* d = "what do ya want for nothing?";
        auto m = ::net::hmac_sha256(k, 4, d, std::strlen(d));
        CHECK(::net::to_hex(m.data(), m.size()) == "5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843");
    }
    Raw r;
    raw_setup(r);
    Sink sa;
    auto a = make_dn_carrier({}, &sa);
    CHECK(a != nullptr);
    if (!a) return;
    ConnId ca = a->connect(addr(r.port), 20);
    // HELLO: 48 bytes, dst 0, own tag, sender, target, nonce, HMAC over 0..31 truncated to 16.
    auto h = r.recv(1, 1000);
    auto t1 = Clock::now();
    auto h2 = r.recv(1, 1000);
    for (int i = 0; i < 4; ++i) r.recv(1, 1000);
    long long gap = ms_since(t1) / 5;  // over five of them: a busy PC delays single ones
    CHECK(hdr_is(h, 1, 0, h.size() == 48 ? get32(&h[8]) : 1, 48));
    if (h.size() != 48) return;
    uint32_t ta = get32(&h[8]);
    CHECK(ta != 0 && get64(&h[12]) == kAccA && get64(&h[20]) == kAccR && get32(&h[28]) != 0);
    CHECK(mac_ok(h));
    CHECK(h2.size() == 48 && std::memcmp(h.data(), h2.data(), 48) == 0);  // repeats are identical
    CHECK(gap >= 50 && gap <= 200);                                        // every 100 ms in the first 3 s
    std::printf("  HELLO: tag %08x nonce %08x, repeat after %lld ms\n", ta, get32(&h[28]), gap);
    // HELLO_ACK from the peer connects; the first PING follows at once.
    r.send(a->local_port(), hello(2, ta, kTagR, kAccR, kAccA, kNonceR));
    CHECK(wait_until(1000, [&] { return sa.n_conn() == 1; }));
    auto ping = r.recv(5, 500);
    CHECK(hdr_is(ping, 5, kTagR, ta, 16));
    // DATA: seq from 1, ack 1 (nothing received), sack 0, flags 3, payload.
    auto abc = bytes("abc");
    CHECK(a->send(ca, abc.data(), abc.size()));
    auto d1 = r.recv(3, 500);
    CHECK(hdr_is(d1, 3, kTagR, ta, 28));
    if (d1.size() == 28) {
        CHECK(get32(&d1[12]) == 1 && get32(&d1[16]) == 1 && get32(&d1[20]) == 0 && d1[24] == 3);
        CHECK(std::memcmp(&d1[25], "abc", 3) == 0);
    }
    // 2000 bytes: two fragments, 1150 + 850, flags 1 then 2.
    auto two = pattern(2000, 5);
    CHECK(a->send(ca, two.data(), two.size()));
    auto d2 = r.recv(3, 500), d3 = r.recv(3, 500);
    CHECK(d2.size() == 25 + 1150 && d3.size() == 25 + 850);
    if (d2.size() == 1175 && d3.size() == 875) {
        CHECK(get32(&d2[12]) == 2 && d2[24] == 1 && get32(&d3[12]) == 3 && d3[24] == 2);
        CHECK(std::memcmp(&d2[25], two.data(), 1150) == 0 && std::memcmp(&d3[25], two.data() + 1150, 850) == 0);
    }
    CHECK(a->queued_bytes(ca) == 2003);
    // Peer DATA seq 1 acks all three: A answers with an ACK (20 bytes, next expected 2, sack 0).
    r.send(a->local_port(), data_pkt(ta, kTagR, 1, 4, 0, 3, bytes("xy")));
    auto ack = r.recv(4, 500);
    CHECK(hdr_is(ack, 4, kTagR, ta, 20));
    if (ack.size() == 20) CHECK(get32(&ack[12]) == 2 && get32(&ack[16]) == 0);
    CHECK(wait_until(500, [&] { return a->queued_bytes(ca) == 0; }));
    // A hole: seq 3 before 2 -> ack 2, sack bit 0 (= seq 3); then 2 fills it, both delivered in order.
    r.send(a->local_port(), data_pkt(ta, kTagR, 3, 4, 0, 3, bytes("z")));
    ack = r.recv(4, 500);
    if (ack.size() == 20) CHECK(get32(&ack[12]) == 2 && get32(&ack[16]) == 1);
    r.send(a->local_port(), data_pkt(ta, kTagR, 2, 4, 0, 3, bytes("w")));
    ack = r.recv(4, 500);
    if (ack.size() == 20) CHECK(get32(&ack[12]) == 4 && get32(&ack[16]) == 0);
    CHECK(wait_until(500, [&] { return sa.count() == 3; }));
    if (sa.count() == 3) CHECK(sa.msgs[0] == bytes("xy") && sa.msgs[1] == bytes("w") && sa.msgs[2] == bytes("z"));
    // PING -> PONG with the same 4 bytes.
    std::vector<uint8_t> pg(16);
    pg[0] = 0x44, pg[1] = 0x4E, pg[2] = 1, pg[3] = 5;
    put32(&pg[4], ta), put32(&pg[8], kTagR), put32(&pg[12], 0xA1B2C3D4);
    r.send(a->local_port(), pg);
    auto pong = r.recv(6, 500);
    CHECK(hdr_is(pong, 6, kTagR, ta, 16));
    if (pong.size() == 16) CHECK(get32(&pong[12]) == 0xA1B2C3D4);
    // Unknown type (0x41) and COMMS (9) on the link: ignored, no answer, link stays.
    std::vector<uint8_t> odd(16, 0);
    odd[0] = 0x44, odd[1] = 0x4E, odd[2] = 1, odd[3] = 0x41;
    put32(&odd[4], ta), put32(&odd[8], kTagR);
    r.send(a->local_port(), odd);
    odd[3] = 9;
    r.send(a->local_port(), odd);
    // PUNCH: 12 bytes, both tags 0, three times to every candidate.
    a->punch(htonl(INADDR_LOOPBACK), htons(r.port));
    int punches = 0;
    for (int i = 0; i < 3; ++i) {
        auto pu = r.recv(8, 300);
        punches += hdr_is(pu, 8, 0, 0, 12);
    }
    CHECK(punches == 3);
    CHECK(a->state(ca) == LinkState::Connected && sa.n_closed() == 0);
    // disconnect: CLOSE (13 bytes, reason 1) three times.
    a->disconnect(ca);
    int closes = 0;
    for (int i = 0; i < 3; ++i) {
        auto c = r.recv(7, 300);
        closes += hdr_is(c, 7, kTagR, ta, 13) && c[12] == 1;
    }
    CHECK(closes == 3);
}

// Unknown account, other room key, wrong target, short HELLO: no answer. Then a good one is answered (HELLO_ACK
// layout) even though the game has not called connect: the link is opened by the peer.
static void case_raw_rejects() {
    Raw r;
    raw_setup(r);
    Sink sa;
    auto a = make_dn_carrier({}, &sa);
    if (!a) { CHECK(false); return; }
    uint8_t other[16];
    std::memcpy(other, kKey, 16);
    other[15] ^= 0x80;
    r.send(a->local_port(), hello(1, 0, kTagR, 0x0777, kAccA, kNonceR));         // not introduced
    r.send(a->local_port(), hello(1, 0, kTagR, kAccR, kAccA, kNonceR, other));   // other room key
    r.send(a->local_port(), hello(1, 0, kTagR, kAccR, kAccB, kNonceR));         // not our account
    r.send(a->local_port(), hello(1, 0, 0, kAccR, kAccA, kNonceR));             // source tag 0
    auto shortened = hello(1, 0, kTagR, kAccR, kAccA, kNonceR);
    shortened.pop_back();
    r.send(a->local_port(), shortened);
    CHECK(r.recv(2, 400).empty());
    r.send(a->local_port(), hello(1, 0, kTagR, kAccR, kAccA, kNonceR));
    auto ack = r.recv(2, 500);
    CHECK(ack.size() == 48 && mac_ok(ack));
    if (ack.size() == 48) {
        CHECK(ack[3] == 2 && get32(&ack[4]) == kTagR && get32(&ack[8]) != 0);
        CHECK(get64(&ack[12]) == kAccA && get64(&ack[20]) == kAccR && get32(&ack[28]) != 0);
    }
    CHECK(sa.n_conn() == 0);  // nothing for the game until it calls connect
    ConnId ca = a->connect(addr(r.port), 20);
    CHECK(wait_until(500, [&] { return sa.n_conn() == 1 && a->state(ca) == LinkState::Connected; }));
}

// A HELLO with a new nonce on a connected link: the old link closes locally (no CLOSE), a fresh one answers.
static void case_replaced_nonce() {
    Raw r;
    raw_setup(r);
    Sink sa;
    auto a = make_dn_carrier({}, &sa);
    if (!a) { CHECK(false); return; }
    ConnId ca;
    uint32_t ta = raw_handshake(r, *a, sa, &ca);
    CHECK(ta != 0);
    r.flush();
    r.send(a->local_port(), hello(1, 0, 0x99990001, kAccR, kAccA, kNonceR));  // same nonce: harmless repeat
    auto ack = r.recv(2, 500);
    CHECK(ack.size() == 48 && get32(&ack[8]) == ta);
    sleep_ms(50);
    CHECK(sa.n_closed() == 0);
    r.send(a->local_port(), hello(1, 0, 0x99990002, kAccR, kAccA, 0x0badf00d));  // the peer restarted
    ack = r.recv(2, 500);
    CHECK(ack.size() == 48 && mac_ok(ack));
    uint32_t ta2 = ack.size() == 48 ? get32(&ack[8]) : 0;
    CHECK(ta2 != 0 && ta2 != ta && get32(&ack[4]) == 0x99990002);
    CHECK(wait_until(500, [&] { return sa.n_closed() == 1; }));
    CHECK(sa.reason == CloseReason::Reset && a->state(ca) == LinkState::Closed);
    CHECK(r.recv(7, 200).empty());  // replaced: no CLOSE
    a->disconnect(ca);
    ConnId ca2 = a->connect(addr(r.port), 20);  // the game opens again: attaches to the fresh link
    CHECK(wait_until(500, [&] { return sa.n_conn() == 2 && a->state(ca2) == LinkState::Connected; }));
    auto ping = r.recv(5, 1500);
    CHECK(ping.size() == 16 && get32(&ping[4]) == 0x99990002 && get32(&ping[8]) == ta2);
    // A HELLO_ACK with yet another nonce on the connected link is ignored.
    r.send(a->local_port(), hello(2, ta2, 0x99990003, kAccR, kAccA, 0x12121212));
    sleep_ms(100);
    CHECK(sa.n_closed() == 1 && a->state(ca2) == LinkState::Connected);
}

// The peer moves a direct link to the relay: DATA arrives through the lobby, so we follow it there.
static void case_follow_to_relay() {
    Raw r;
    raw_setup(r);
    std::mutex mu;
    std::vector<std::vector<uint8_t>> frames;
    dn::set_relay_capability(true);
    dn::set_relay_sender([&](const uint8_t* f, size_t n) {
        std::lock_guard<std::mutex> l(mu);
        frames.emplace_back(f, f + n);
        return true;
    });
    Sink sa;
    auto a = make_dn_carrier({}, &sa);
    if (!a) { CHECK(false); return; }
    ConnId ca;
    uint32_t ta = raw_handshake(r, *a, sa, &ca);
    CHECK(ta != 0);
    {
        std::lock_guard<std::mutex> l(mu);
        frames.clear();  // HELLOs to the relay are not expected here (direct answered at once), but be safe
    }
    auto pkt = data_pkt(ta, kTagR, 1, 1, 0, 3, bytes("via relay"));
    std::vector<uint8_t> f(16 + pkt.size());
    f[0] = 'D', f[1] = 'R', f[2] = 1, f[3] = 1;
    std::memcpy(&f[4], kKey, 4);
    f[8] = 0, f[9] = kMemB;  // the lobby puts the sender's member here
    f[13] = 1;
    f[14] = uint8_t(pkt.size() >> 8), f[15] = uint8_t(pkt.size());
    std::memcpy(&f[16], pkt.data(), pkt.size());
    dn::relay_receive(f.data(), f.size());
    CHECK(wait_until(500, [&] { return sa.count() == 1; }));
    std::vector<uint8_t> ackf;
    CHECK(wait_until(500, [&] {
        std::lock_guard<std::mutex> l(mu);
        for (auto& x : frames)
            if (x.size() == 36 && x[16 + 3] == 4) return ackf = x, true;
        return false;
    }));
    if (ackf.size() == 36) {
        CHECK(ackf[0] == 0x44 && ackf[1] == 0x52 && ackf[2] == 1 && ackf[3] == 1);
        CHECK(std::memcmp(&ackf[4], kKey, 4) == 0 && be16(&ackf[8]) == kMemB && be16(&ackf[14]) == 20);
        CHECK(get32(&ackf[16 + 4]) == kTagR && get32(&ackf[16 + 8]) == ta && get32(&ackf[16 + 12]) == 2);
    }
    // Everything goes through the relay now (no move back).
    auto m = bytes("after the move");
    CHECK(a->send(ca, m.data(), m.size()));
    CHECK(wait_until(500, [&] {
        std::lock_guard<std::mutex> l(mu);
        for (auto& x : frames)
            if (x.size() == 16 + 25 + m.size() && x[16 + 3] == 3) return true;
        return false;
    }));
    CHECK(r.recv(3, 200).empty());
}

// Reassembly past 0x40000: CLOSE reason 3 three times, link closed (Error). Carrier destroyed: CLOSE reason 2.
static void case_close_reasons() {
    Raw r;
    raw_setup(r);
    Sink sa;
    auto a = make_dn_carrier({}, &sa);
    if (!a) { CHECK(false); return; }
    ConnId ca;
    uint32_t ta = raw_handshake(r, *a, sa, &ca);
    CHECK(ta != 0);
    auto chunk = pattern(1150, 3);
    for (uint32_t s = 1; s <= 229; ++s) {  // 229 * 1150 = 263350 > 0x40000, no last flag
        r.send(a->local_port(), data_pkt(ta, kTagR, s, 1, 0, s == 1 ? 1 : 0, chunk));
        if (s % 16 == 0) sleep_ms(1);  // not more at once than the receive buffer holds
    }
    int closes = 0;
    for (int i = 0; i < 3; ++i) {
        auto c = r.recv(7, 1000);
        closes += hdr_is(c, 7, kTagR, ta, 13) && c[12] == 3;
    }
    CHECK(closes == 3);
    CHECK(wait_until(500, [&] { return sa.n_closed() == 1; }));
    CHECK(sa.reason == CloseReason::Error && sa.count() == 0);
    a->disconnect(ca);
    ta = raw_handshake(r, *a, sa, &ca, 2);
    CHECK(ta != 0);
    a.reset();
    closes = 0;
    for (int i = 0; i < 3; ++i) {
        auto c = r.recv(7, 500);
        closes += hdr_is(c, 7, kTagR, ta, 13) && c[12] == 2;
    }
    CHECK(closes == 3);
}

// ---------------------------------------------------------------- main

static void run(const char* name, void (*fn)()) {
    int before = g_fail;
    auto t0 = Clock::now();
    fn();
    ++g_cases;
    bool ok = g_fail == before;
    if (!ok) ++g_failed_cases;
    std::printf("%s %s (%lld ms)\n", ok ? "ok  " : "FAIL", name, ms_since(t0));
    std::fflush(stdout);
}

int main() {
    WSADATA d;
    WSAStartup(MAKEWORD(2, 2), &d);
    auto t0 = Clock::now();
    run("wire layout: HELLO (independent HMAC), HELLO_ACK, DATA, ACK+SACK, PING/PONG, PUNCH, CLOSE", case_wire_layout);
    run("relay frame layout + receive checks", case_relay_frame_layout);
    run("relay budget (300/s burst 600, 96 KiB/s burst 192 KiB, reserve)", case_relay_budget);
    run("connect A->B (B attaches later, held messages)", case_connect_a_to_b);
    run("connect B->A (A attaches later, held messages)", case_connect_b_to_a);
    run("simultaneous connect + one link per account", case_simultaneous);
    run("wrong room key rejected (connect timeout)", case_wrong_key);
    run("HELLO from an account not introduced rejected", case_not_introduced);
    run("raw HELLO rejects + link opened by the peer", case_raw_rejects);
    run("connect pending until the lobby names the peer", case_pending_then_known);
    run("message 0x40000 ok, 0x40001 refused, empty message", case_message_cap);
    run("loss 1 in 3, in order", case_loss);
    run("3 s blackout then recovery", case_blackout);
    run("idle close", case_idle_close);
    run("CLOSE notice (disconnect reason 1, socket closing reason 2)", case_close_notice);
    run("CLOSE reasons on the wire (3 oversized, 2 socket closing)", case_close_reasons);
    run("replaced nonce", case_replaced_nonce);
    run("relay fallback after 2.5 s (direct blocked)", case_relay_fallback);
    run("force relay (pseudo address, no direct datagrams) + relay.closed", case_force_relay);
    run("follow the peer to the relay", case_follow_to_relay);
    reset_global();
    std::printf("%s: %d/%d cases passed, %d checks failed (%lld ms)\n", g_fail ? "FAILED" : "all dn tests passed",
                g_cases - g_failed_cases, g_cases, g_fail, ms_since(t0));
    return g_fail ? 1 : 0;
}
