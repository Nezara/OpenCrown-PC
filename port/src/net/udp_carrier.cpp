// UdpCarrier implementation; format and rules in udp_carrier.h. One I/O thread per carrier receives, retransmits and
// sends keepalives; send() transmits immediately from the caller's thread when the window allows. Sink events are
// collected under the lock and dispatched after it is released.
#include "net/udp_carrier.h"

#include "net/relay.h"
#include "net/stun.h"

#include <winsock2.h>
#include <ws2tcpip.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <atomic>
#include <cstring>
#include <deque>
#include <map>
#include <mutex>
#include <memory>
#include <string>
#include <thread>
#include <vector>

namespace dcp::net {
namespace {

constexpr uint16_t kMagic = 0x4344;
constexpr uint8_t kVersion = 1;
enum : uint8_t { kSyn = 1, kSynAck = 2, kData = 3, kAck = 4, kFin = 5, kPing = 6, kSide = 7, kProbe = 8, kProbeAck = 9 };
constexpr size_t kHeader = 12;
constexpr size_t kFragment = 1200;        // payload per DATA datagram (stays under common path MTUs)
constexpr size_t kMaxMessage = 4u << 20;  // reassembly cap
constexpr uint32_t kWindow = 256;         // DATA datagrams in flight
constexpr uint32_t kRxWindow = 1024;      // out-of-order datagrams buffered
constexpr int kMaxRetries = 40;           // timeouts of one fragment, or dark-link timeouts in a row = dead peer
constexpr uint64_t kMaxRto = 6000;        // backoff cap (ms): the idle timeout notices a dead peer, not the backoff
constexpr size_t kRtoBurst = 32;          // fragments resent per timeout while the link is dark
constexpr uint64_t kStallLogMs = 2000;    // log a link whose oldest unacked fragment / inbound gap is this old
constexpr uint64_t kNoSampleMs = 500;     // ACKs progressing this long with no RTT sample: the RTO is below the RTT
constexpr uint64_t kSilentLogMs = 2500;   // log a connected peer not heard for this long (it pings every second)
constexpr uint64_t kLinkTableMs = 15000;  // link table line period while any link exists
constexpr uint64_t kStunRefreshMs = 10000;  // re-ask the STUN server: a waiting host's NAT mapping must not expire
// Lobby relay (net/relay.h), only with a lobby and a peer that both have it.
constexpr uint64_t kRelaySynMs = 250;     // SYN period through the relay (each one is a billed lobby message)
constexpr uint32_t kRelayWindow = 32;     // DATA datagrams in flight on the relay path
constexpr uint64_t kFollowMs = 1000;      // peer talks through the relay and its direct datagrams stopped this long..
constexpr uint64_t kFollowProbeMs = 2500; // ..and no probe of ours was answered for this long: follow it
constexpr double kRelayRttMs = 150;       // RTT guess when a link moves to the relay (lobby round trip + batching)
constexpr int kBackProbes = 3;            // answered direct probes in a row before the link leaves the relay
constexpr int kMaxFailovers = 3;          // direct -> relay moves of one link; after that it stays on the relay
constexpr uint64_t kDirectFirstMs = 1000; // a new link takes no SYN from the relay before the direct path had this long

uint64_t now_ms() { return GetTickCount64(); }
void put16(uint8_t* p, uint16_t v) { std::memcpy(p, &v, 2); }
void put32(uint8_t* p, uint32_t v) { std::memcpy(p, &v, 4); }
uint16_t get16(const uint8_t* p) { uint16_t v; std::memcpy(&v, p, 2); return v; }
uint32_t get32(const uint8_t* p) { uint32_t v; std::memcpy(&v, p, 4); return v; }
bool seq_lt(uint32_t a, uint32_t b) { return int32_t(a - b) < 0; }

// $DCP_DEV_CUT_DIRECT=<file>: while that file exists every direct datagram we send is lost (two-copy failover tests;
// checked at most every 200 ms).
bool dev_cut_direct() {
    static const char* path = [] {
        const char* e = std::getenv("DCP_DEV_CUT_DIRECT");
        return e && *e ? e : nullptr;
    }();
    if (!path) return false;
    static std::atomic<uint64_t> checked{0};
    static std::atomic<bool> cut{false};
    uint64_t t = GetTickCount64();
    if (t - checked.load() >= 200) {
        checked = t;
        bool now = GetFileAttributesA(path) != INVALID_FILE_ATTRIBUTES;
        if (now != cut.exchange(now)) std::fprintf(stderr, "UDPC dev switch: direct path %s\n", now ? "CUT" : "restored");
    }
    return cut;
}

bool wsa_init() {
    static bool ok = [] { WSADATA d; return WSAStartup(MAKEWORD(2, 2), &d) == 0; }();
    return ok;
}

uint32_t new_session() {
    static std::atomic<uint32_t> ctr{0};
    LARGE_INTEGER q;
    QueryPerformanceCounter(&q);
    uint32_t s = uint32_t(q.QuadPart * 2654435761u) ^ (GetCurrentProcessId() << 16) ^ (++ctr * 0x9e3779b9u);
    return s ? s : 1;
}

struct Frag {
    uint32_t seq = 0;
    bool last = false;
    std::vector<uint8_t> data;
    uint64_t sent_ms = 0, first_ms = 0;  // last / first transmission
    int retries = 0;                     // timeout retransmissions (backoff, dead peer)
    bool resent = false;                 // any retransmission (Karn: no RTT sample)
};

struct Conn {
    ConnId id = -1;
    PeerAddr peer;
    PeerAddr alt;          // LAN candidate (get_alt_address) while connecting; ip_be 0 = none or settled
    PeerAddr adv;          // the endpoint the lobby gave us for the peer (peer may be re-targeted to what we observe)
    uint16_t lvport = 0;
    LinkState st = LinkState::Connecting;
    uint32_t my_session = 0, peer_session = 0;
    uint64_t start_ms = 0, last_rx_ms = 0, last_tx_ms = 0, last_syn_ms = 0;
    // send side
    uint32_t next_seq = 0;
    std::deque<Frag> unsent;
    std::map<uint32_t, Frag> inflight;
    size_t queued = 0;
    double srtt = 100, rttvar = 50;
    bool sampled = false;       // the first RTT sample replaces the guess above (RFC 6298 2.2)
    // Karn's rule takes no RTT sample from a retransmitted fragment. When the RTO is shorter than the path RTT every
    // fragment is resent before its ACK, so the RTO never learns and the link floods itself (bug report 57). So when
    // ACKs keep making progress with no sample for kNoSampleMs (and 2 RTOs), the time since the first transmission is
    // used: the RTT itself in that case, an overestimate (later samples correct it) when the first copy was lost.
    uint64_t sample_ms = 0;     // last RTT sample (or connect)
    uint64_t flow_ms = 0;       // first ACK on a dark link since the last sample: older fragments give no RTT sample
    // Retransmission: per-fragment timers while ACKs make progress. Once none has for a base RTO the link is "dark":
    // one connection timer then resends only the oldest kRtoBurst per (backed-off) timeout, so an outage is not hit
    // with the whole window every time, and hearing from the peer retries at once (probe(); bug report 26).
    uint64_t progress_ms = 0;   // last ACK that acked something, or a send into an empty window
    uint64_t rto_start = 0;     // dark: last connection timeout
    int backoff = 0;            // dark: connection timeouts since the last progress
    // receive side
    uint32_t rx_next = 0;
    std::map<uint32_t, std::pair<bool, std::vector<uint8_t>>> ooo;
    std::vector<uint8_t> assembling;
    bool ack_due = false;
    // diagnostics: stall lines while it happens, totals when the link closes (bug report logs)
    uint64_t stall_ms = 0;      // logged send stall: when it began (0 = none)
    uint64_t rx_gap_ms = 0;     // inbound: waiting for rx_next with later fragments buffered since (0 = no gap)
    bool rx_gap_logged = false;
    bool silent_logged = false;
    uint64_t syns = 0, connected_ms = 0;
    uint64_t rx_from_ip = 0;  // while connecting: datagrams of any kind from the peer's address (punches included)
    // Path (relay.h): DATA / ACK / PING go direct or through the lobby relay; both are accepted at any time.
    uint16_t member = 0;        // the peer's lobby seat (its relay address), 0 = not known: direct only
    bool via_relay = false;
    uint64_t direct_rx_ms = 0;  // last proof of the direct path: a datagram of the link, or an answered probe
    uint64_t link_rx_ms = 0;    // last direct datagram of the link (one way: the peer reaches us)
    uint64_t probe_ok_ms = 0;   // last answered probe (both ways)
    uint64_t path_ms = 0;       // last path change
    uint64_t relay_syn_ms = 0, probe_ms = 0;
    uint32_t probe_nonce = 0;   // the unanswered direct probe (0 = none)
    int probe_acks = 0;         // answered in a row
    PeerAddr probe_from;        // where the last answer came from (the direct address to go back to)
    PeerAddr seen;              // a source the peer's own probes came from, when it is not `peer`
    int failovers = 0, relay_moves = 0;  // moves to the relay: recent ones (steady_ms), all
    bool relay_logged = false;
    mutable uint64_t relay_tx = 0;
    uint64_t relay_rx = 0;
    uint64_t sent_frags = 0, timeouts = 0, rto_resends = 0, fast_resends = 0, probes = 0, longest_stall = 0;
};

struct Event {
    enum Kind { Connected, Message, Closed, Side } kind;
    ConnId id;
    CloseReason reason = CloseReason::Local;
    std::vector<uint8_t> data;
};

class UdpCarrier final : public Carrier {
public:
    UdpCarrier(const UdpCarrierOptions& o, CarrierSink* sink, SOCKET s)
        : opt_(o), sink_(sink), sock_(s), relay_(o.relay ? o.relay : &relay::global()),
          force_relay_(o.force_relay < 0 ? relay::forced() : o.force_relay != 0) {
        sockaddr_in a{};
        int al = sizeof a;
        if (getsockname(sock_, reinterpret_cast<sockaddr*>(&a), &al) == 0) port_ = ntohs(a.sin_port);
        if (force_relay_) std::fprintf(stderr, "UDPC UDP port %u: relay only (DCP_FORCE_RELAY)\n", port_);
        // Relayed datagrams arrive on the lobby thread: into the inbox, and one byte to our own port wakes the loop.
        inbox_->wake = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        inbox_->port_be = htons(port_);
        relay_id_ = relay_->add_deliver([box = inbox_](uint16_t from, const uint8_t* d, size_t n) {
            std::lock_guard<std::mutex> lk(box->mu);
            if (box->q.size() >= 4096) return;
            box->q.emplace_back(from, std::vector<uint8_t>(d, d + n));
            if (box->wake == INVALID_SOCKET) return;
            sockaddr_in to{};
            to.sin_family = AF_INET, to.sin_port = box->port_be, to.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
            sendto(box->wake, "", 1, 0, reinterpret_cast<sockaddr*>(&to), sizeof to);
        });
        thread_ = std::thread([this] { run(); });
    }
    ~UdpCarrier() override {
        relay_->remove_deliver(relay_id_);
        stop_ = true;
        if (thread_.joinable()) thread_.join();
        {
            std::lock_guard<std::mutex> lk(inbox_->mu);
            if (inbox_->wake != INVALID_SOCKET) closesocket(inbox_->wake);
            inbox_->wake = INVALID_SOCKET;
        }
        std::lock_guard<std::mutex> lk(mu_);
        for (auto& [id, c] : conns_)
            if (c.st == LinkState::Connected) send_ctl(c, kFin);
        relay_->tick(true);
        closesocket(sock_);
    }

    ConnId connect(const PeerAddr& peer, uint16_t local_vport) override {
        std::lock_guard<std::mutex> lk(mu_);
        for (auto& [id, c] : conns_)
            if (c.st != LinkState::Closed && same(c, peer.ip_be, peer.port_be, local_vport)) return -1;
        Conn c;
        c.id = next_id_++;
        c.peer = c.adv = peer;
        c.lvport = local_vport;
        c.my_session = new_session();
        c.start_ms = c.last_rx_ms = c.sample_ms = now_ms();
        // The peer's lobby seat, for the relay: the member told with this endpoint (housemates can share one: the
        // first that no other link has).
        for (uint16_t m : members_at(peer.ip_be, peer.port_be)) {
            bool taken = false;
            for (auto& [id, k] : conns_) taken |= k.st != LinkState::Closed && k.member == m && k.lvport == local_vport;
            if (!taken) { c.member = m; break; }
        }
        std::fprintf(stderr, "UDPC conn %d: connecting to %s, Rudp port %u (our UDP port %u, member 0x%x)\n", c.id,
                     where(peer).c_str(), local_vport, port_, c.member);
        if (get_alt_address(peer.ip_be, peer.port_be, &c.alt.ip_be, &c.alt.port_be))
            std::fprintf(stderr, "UDPC conn %d: also trying the LAN candidate %s:%u (%s)\n", c.id,
                         stun::ip_str(c.alt.ip_be).c_str(), ntohs(c.alt.port_be), where(c.alt).c_str());
        send_syn(c);
        c.last_syn_ms = c.start_ms;
        ConnId id = c.id;
        conns_.emplace(id, std::move(c));
        return id;
    }

    bool send(ConnId id, const uint8_t* data, size_t len) override {
        std::lock_guard<std::mutex> lk(mu_);
        auto it = conns_.find(id);
        if (it == conns_.end() || it->second.st == LinkState::Closed || len > kMaxMessage) return false;
        Conn& c = it->second;
        size_t off = 0;
        do {
            size_t n = std::min(kFragment, len - off);
            Frag f;
            f.seq = c.next_seq++;
            f.last = off + n == len;
            f.data.assign(data + off, data + off + n);
            c.queued += n;
            c.unsent.push_back(std::move(f));
            off += n;
        } while (off < len);
        if (c.st == LinkState::Connected) pump_send(c, now_ms());
        return true;
    }

    bool send_side(ConnId id, const uint8_t* data, size_t len) override {
        std::lock_guard<std::mutex> lk(mu_);
        auto it = conns_.find(id);
        if (it == conns_.end() || it->second.st != LinkState::Connected || len > kSideMax) return false;
        uint8_t b[kHeader + kSideMax];
        header(b, it->second, kSide);
        std::memcpy(b + kHeader, data, len);
        raw_send(it->second, b, kHeader + len);
        return true;
    }

    size_t queued_bytes(ConnId id) override {
        std::lock_guard<std::mutex> lk(mu_);
        auto it = conns_.find(id);
        return it == conns_.end() ? 0 : it->second.queued;
    }
    LinkState state(ConnId id) override {
        std::lock_guard<std::mutex> lk(mu_);
        auto it = conns_.find(id);
        return it == conns_.end() ? LinkState::Closed : it->second.st;
    }
    void disconnect(ConnId id) override {
        std::lock_guard<std::mutex> lk(mu_);
        auto it = conns_.find(id);
        if (it == conns_.end()) return;
        if (it->second.st == LinkState::Connected) send_ctl(it->second, kFin), log_link(it->second, "closed here");
        else if (it->second.st == LinkState::Connecting) log_never(it->second, "given up here");  // the game's own timeout
        conns_.erase(it);
    }
    uint16_t local_port() const override { return port_; }

    void start_stun(const std::vector<std::string>& servers) override {
        {
            std::lock_guard<std::mutex> lk(mu_);
            if (stun_.st == StunState::Running || resolving_) return;
            stun_ = Stun{};
            stun_.st = servers.empty() ? StunState::Failed : StunState::Running;
            if (servers.empty()) return;
            resolving_ = std::make_shared<Resolving>();
            resolving_->names.resize(servers.size());
            resolving_->start_ms = now_ms();
        }
        // DNS off the I/O thread, one name per thread: a name the DNS server is slow to answer holds up neither the
        // other servers (stun_take_names) nor a socket close.
        for (size_t i = 0; i < servers.size(); ++i)
            std::thread([box = resolving_, i, s = servers[i]] {
                Resolving::Name n;
                n.name = s;
                n.st = stun::resolve(s, &n.ip, &n.port) ? 1 : 2;
                if (n.st == 2) std::fprintf(stderr, "STUN cannot resolve %s\n", s.c_str());
                std::lock_guard<std::mutex> lk(box->mu);
                box->names[i] = std::move(n);
            }).detach();
    }
    StunState stun_result(uint32_t* ip_be, uint16_t* port_be) override {
        std::lock_guard<std::mutex> lk(mu_);
        if (stun_.st == StunState::Done) {
            if (ip_be) *ip_be = stun_.ip;
            if (port_be) *port_be = stun_.port;
        }
        return stun_.st;
    }
    void punch(uint32_t ip_be, uint16_t port_be) override {
        static const uint8_t kPunch[4] = {'D', 'C', 'P', 'H'};  // < kHeader: dropped by on_datagram
        sockaddr_in a{};
        a.sin_family = AF_INET, a.sin_port = port_be, a.sin_addr.s_addr = ip_be;
        std::lock_guard<std::mutex> lk(mu_);
        for (int i = 0; i < 3 && !force_relay_; ++i)
            sendto(sock_, reinterpret_cast<const char*>(kPunch), 4, 0, reinterpret_cast<sockaddr*>(&a), sizeof a);
    }

private:
    // A connection is (peer UDP endpoint, Rudp port); both ends use the same Rudp port (the game binds every context
    // to port 20, asm bd98c). PeerAddr::vport (the peer socket's vport, 4649) is informational: one UDP port per socket.
    static bool same(const Conn& c, uint32_t ip, uint16_t port, uint16_t rport) {
        return c.peer.ip_be == ip && c.peer.port_be == port && c.lvport == rport;
    }

    bool dropped(size_t len, bool relay) {  // test hooks
        if (!relay && dev_cut_direct()) return true;
        if (opt_.drop_every_n > 0 && ++tx_count_ % unsigned(opt_.drop_every_n) == 0) return true;
        if (opt_.drop && opt_.drop(len)) return true;
        return opt_.drop_path && opt_.drop_path(len, relay);
    }
    void udp_send(const PeerAddr& to, const uint8_t* buf, size_t len) {
        if (force_relay_ || dropped(len, false)) return;
        sockaddr_in a{};
        a.sin_family = AF_INET;
        a.sin_port = to.port_be;
        a.sin_addr.s_addr = to.ip_be;
        sendto(sock_, reinterpret_cast<const char*>(buf), int(len), 0, reinterpret_cast<sockaddr*>(&a), sizeof a);
    }
    bool relay_send(const Conn& c, const uint8_t* buf, size_t len) {
        if (dropped(len, true)) return true;
        if (!relay_->send(c.member, buf, len)) return false;
        ++c.relay_tx;
        return true;
    }
    // The link's current path. A relay that cannot take it right now (lobby link down) leaves the direct try.
    void raw_send(const Conn& c, const uint8_t* buf, size_t len) {
        if (!c.via_relay) return udp_send(c.peer, buf, len);
        if (!relay_send(c, buf, len) && !relay_->usable(c.member)) udp_send(c.peer, buf, len);
    }
    void header(uint8_t* b, const Conn& c, uint8_t type) {
        put16(b, kMagic);
        b[2] = kVersion;
        b[3] = type;
        put16(b + 4, c.lvport);
        put16(b + 6, c.lvport);
        put32(b + 8, c.my_session);
    }
    void send_ctl(Conn& c, uint8_t type) {
        uint8_t b[kHeader];
        header(b, c, type);
        raw_send(c, b, sizeof b);
        c.last_tx_ms = now_ms();
    }
    // SYN / SYNACK: header, then our own advertised endpoint (ip 4, port 2, network order) when known. Older builds
    // ignore the extra bytes.
    // to = nullptr: through the relay.
    void send_hello(Conn& c, const PeerAddr* to, uint8_t type) {
        uint8_t b[kHeader + 6];
        header(b, c, type);
        size_t n = kHeader;
        uint32_t ip = 0;
        uint16_t port = 0;
        if (opt_.claim_port) ip = htonl(INADDR_LOOPBACK), port = htons(opt_.claim_port);
        if (opt_.claim_port || get_own_endpoint(&ip, &port)) std::memcpy(b + n, &ip, 4), std::memcpy(b + n + 4, &port, 2), n += 6;
        if (to) udp_send(*to, b, n);
        else relay_send(c, b, n);
        c.last_tx_ms = now_ms();
    }
    // While connecting, SYNs also go to the LAN candidate (same NAT as the peer: its public endpoint may need a
    // hairpin the router lacks). on_datagram settles on whichever address the peer answers from.
    void send_syn(Conn& c) {
        ++c.syns;
        send_hello(c, &c.peer, kSyn);
        if (c.alt.ip_be) send_hello(c, &c.alt, kSyn);
    }
    // Nothing answered the direct SYNs for relay_after_ms: the same SYN also goes through the lobby relay, and the
    // first path that answers carries the link.
    void relay_syn(Conn& c, uint64_t t) {
        if (!c.member || (!force_relay_ && t - c.start_ms < opt_.relay_after_ms)) return;
        if (!relay_->usable(c.member)) {
            if (!c.relay_logged)
                std::fprintf(stderr, "UDPC conn %d: no answer after %llu ms and no relay to try (%s)\n", c.id,
                             (unsigned long long)(t - c.start_ms), relay_->why_not(c.member));
            c.relay_logged = true;
            return;
        }
        if (t - c.relay_syn_ms < kRelaySynMs) return;
        if (!c.relay_logged || !c.relay_syn_ms)
            std::fprintf(stderr, "UDPC conn %d: no answer after %llu ms, SYNs through the lobby relay too (member 0x%x)\n",
                         c.id, (unsigned long long)(t - c.start_ms), c.member);
        c.relay_logged = true, c.relay_syn_ms = t;
        send_hello(c, nullptr, kSyn);
    }
    // Path moves of a connected link.
    void to_relay(Conn& c, uint64_t t, const char* why) {
        if (c.via_relay) return;
        c.via_relay = true, c.path_ms = t, c.probe_acks = 0;
        ++c.failovers, ++c.relay_moves;
        std::fprintf(stderr, "UDPC conn %d: %s: moving to the lobby relay (last direct datagram %llu ms ago, last answered "
                             "probe %llu ms ago, member 0x%x, %zu in flight)\n", c.id, why,
                     (unsigned long long)(t - c.link_rx_ms), (unsigned long long)(t - c.probe_ok_ms), c.member,
                     c.inflight.size());
        // The relay is slower than the direct path: an RTO learned there would resend everything before its ACK. The
        // dark-link state belongs to the dead path; what it swallowed goes out again now (no RTT samples from it).
        if (c.srtt < kRelayRttMs) c.srtt = kRelayRttMs, c.rttvar = std::max(c.rttvar, kRelayRttMs / 2);
        c.sampled = false;  // another path: its first sample replaces the guess
        c.sample_ms = c.flow_ms = c.progress_ms = t, c.backoff = 0;
        size_t n = 0;
        for (auto it = c.inflight.begin(); it != c.inflight.end() && n < kRtoBurst; ++it, ++n) {
            it->second.resent = true, it->second.retries = 0;
            send_frag(c, it->second, t);
        }
        send_ctl(c, kPing);
    }
    void to_direct(Conn& c, uint64_t t) {
        if (c.probe_from.ip_be) c.peer.ip_be = c.probe_from.ip_be, c.peer.port_be = c.probe_from.port_be;
        c.alt = {}, c.seen = {};
        std::fprintf(stderr, "UDPC conn %d: direct path answers (%d probes in a row, %s): leaving the relay after %llu s\n",
                     c.id, c.probe_acks, where(c.peer).c_str(), (unsigned long long)((t - c.path_ms) / 1000));
        c.via_relay = false, c.path_ms = c.direct_rx_ms = c.link_rx_ms = t;
        c.sampled = false, c.sample_ms = c.flow_ms = t;  // learn this path anew
        send_ctl(c, kPing);
    }
    // Direct probes run on every connected link whose peer and lobby have the relay: an answer proves the direct path
    // both ways (a datagram of the peer alone proves one). On the relay path, kBackProbes answers in a row take the
    // link back to direct.
    void probe_tick(Conn& c, uint64_t t) {
        if (force_relay_ || !c.member || t - c.probe_ms < opt_.probe_ms) return;
        if (!c.via_relay && !relay_->usable(c.member)) return;
        if (c.probe_nonce) c.probe_acks = 0;  // the last one went unanswered
        c.probe_ms = t;
        c.probe_nonce = new_session();
        uint8_t b[kHeader + 4];
        header(b, c, kProbe);
        put32(b + kHeader, c.probe_nonce);
        udp_send(c.peer, b, sizeof b);
        if (c.alt.ip_be) udp_send(c.alt, b, sizeof b);
        if (c.seen.ip_be) udp_send(c.seen, b, sizeof b);
    }
    void on_probe(Conn& c, uint8_t type, const uint8_t* b, size_t n, const sockaddr_in& from, uint64_t t) {
        if (n < kHeader + 4) return;
        PeerAddr src;
        src.ip_be = from.sin_addr.s_addr, src.port_be = from.sin_port;
        if (type == kProbe) {  // answered where it came from
            uint8_t r[kHeader + 4];
            header(r, c, kProbeAck);
            std::memcpy(r + kHeader, b + kHeader, 4);
            udp_send(src, r, sizeof r);
            if (src.ip_be != c.peer.ip_be || src.port_be != c.peer.port_be) c.seen = src;
            return;
        }
        if (!c.probe_nonce || get32(b + kHeader) != c.probe_nonce) return;
        c.probe_nonce = 0;
        c.direct_rx_ms = c.probe_ok_ms = t;
        if (!c.via_relay) return;
        c.probe_from = src;
        if (++c.probe_acks < kBackProbes || t - c.path_ms < opt_.back_hold_ms) return;
        if (c.failovers >= kMaxFailovers) {
            if (c.probe_acks == kBackProbes)
                std::fprintf(stderr, "UDPC conn %d: the direct path answers again but failed %d times: staying on the relay\n",
                             c.id, c.failovers);
            return;
        }
        to_direct(c, t);
    }
    // A datagram of the link arrived (relay_from: the sending seat when it came through the relay, else 0).
    void path_rx(Conn& c, uint16_t relay_from, uint8_t type, uint64_t t) {
        if (!relay_from) {
            c.direct_rx_ms = c.link_rx_ms = t;
            return;
        }
        ++c.relay_rx;
        if (c.st != LinkState::Connected || c.via_relay) return;
        // The peer uses the relay: it does not hear us directly (its SYN still comes that way), or it moved there and
        // the direct path has nothing to show for itself. Answered probes say the peer still hears us: it is about to
        // come back (it leaves the relay on its own probes, maybe a period after us), so do not follow it there.
        if (type == kSyn) to_relay(c, t, "the peer came through the relay");
        else if (t - c.link_rx_ms >= kFollowMs && t - c.probe_ok_ms >= kFollowProbeMs)
            to_relay(c, t, "the peer moved to the relay");
    }
    void send_ack(Conn& c) {
        uint8_t b[kHeader + 8];
        header(b, c, kAck);
        uint32_t bits = 0;
        for (uint32_t i = 0; i < 32; ++i)
            if (c.ooo.count(c.rx_next + 1 + i)) bits |= 1u << i;
        put32(b + kHeader, c.rx_next);
        put32(b + kHeader + 4, bits);
        raw_send(c, b, sizeof b);
        c.last_tx_ms = now_ms();
        c.ack_due = false;
    }
    void send_frag(Conn& c, Frag& f, uint64_t t) {
        uint8_t b[kHeader + 5 + kFragment];
        header(b, c, kData);
        put32(b + kHeader, f.seq);
        b[kHeader + 4] = f.last ? 1 : 0;
        std::memcpy(b + kHeader + 5, f.data.data(), f.data.size());
        raw_send(c, b, kHeader + 5 + f.data.size());
        f.sent_ms = t;
        c.last_tx_ms = t;
    }
    // Move unsent fragments into flight while the window allows.
    void pump_send(Conn& c, uint64_t t) {
        if (c.inflight.empty() && !c.unsent.empty()) c.progress_ms = t;
        while (!c.unsent.empty() && c.inflight.size() < (c.via_relay ? kRelayWindow : kWindow)) {
            Frag f = std::move(c.unsent.front());
            c.unsent.pop_front();
            uint32_t s = f.seq;
            f.first_ms = t;
            ++c.sent_frags;
            send_frag(c, c.inflight.emplace(s, std::move(f)).first->second, t);
        }
    }
    uint64_t rto(const Conn& c, int retries) const {
        // A steady path drives rttvar to ~0 and the RTO onto the RTT itself; the margin covers timer ticks and jitter.
        double base = c.srtt + std::max(4 * c.rttvar, c.srtt / 8 + 20);
        if (base < 30) base = 30;
        if (base > 4000) base = 4000;  // long paths (bug report 57: 2.6 s to the lobby) must still get a real RTO
        return std::min(uint64_t(base) << (retries < 6 ? retries : 6), kMaxRto);
    }
    void sample(Conn& c, double r, uint64_t t) {
        if (!c.sampled) {  // RFC 6298 2.2
            c.srtt = r, c.rttvar = r / 2, c.sampled = true;
        } else {
            c.rttvar = 0.75 * c.rttvar + 0.25 * (r > c.srtt ? r - c.srtt : c.srtt - r);
            c.srtt = 0.875 * c.srtt + 0.125 * r;
        }
        c.sample_ms = t;
        if (opt_.on_rtt) opt_.on_rtt(c.srtt);
    }
    bool dark(const Conn& c, uint64_t t) const { return !c.inflight.empty() && t - c.progress_ms >= rto(c, 0); }
    // Heard from the peer while the link is dark: the path works again, so retry the oldest fragment now instead of
    // at the next backed-off timeout (at most once per base RTO).
    void probe(Conn& c, uint64_t t) {
        if (!dark(c, t)) return;
        Frag& h = c.inflight.begin()->second;
        if (t - h.sent_ms < rto(c, 0)) return;
        h.resent = true;
        send_frag(c, h, t);
        ++c.probes;
    }
    // One line when the oldest unacked fragment (or an inbound gap) passes kStallLogMs, one when the stall is over.
    void stall_log(Conn& c, uint64_t t) {
        uint64_t head = c.inflight.empty() ? 0 : c.inflight.begin()->second.first_ms;
        if (!c.stall_ms && head && t - head >= kStallLogMs) {
            c.stall_ms = head;
            std::fprintf(stderr,
                         "UDPC conn %d: send stall, oldest unacked fragment %llu ms old (%zu in flight, %zu queued, "
                         "srtt %.0f ms, rttvar %.0f, %d timeouts in a row, peer heard %llu ms ago)\n",
                         c.id, (unsigned long long)(t - head), c.inflight.size(), c.unsent.size(), c.srtt, c.rttvar,
                         c.backoff, (unsigned long long)(t - c.last_rx_ms));
        } else if (c.stall_ms && (!head || t - head < kStallLogMs)) {
            c.longest_stall = std::max(c.longest_stall, t - c.stall_ms);
            std::fprintf(stderr,
                         "UDPC conn %d: send stall over after %llu ms (so far %llu timeouts, resends %llu timed / %llu "
                         "fast / %llu probe)\n",
                         c.id, (unsigned long long)(t - c.stall_ms), (unsigned long long)c.timeouts,
                         (unsigned long long)c.rto_resends, (unsigned long long)c.fast_resends,
                         (unsigned long long)c.probes);
            c.stall_ms = 0;
        }
        if (c.rx_gap_ms && !c.rx_gap_logged && t - c.rx_gap_ms >= kStallLogMs) {
            c.rx_gap_logged = true;
            std::fprintf(stderr, "UDPC conn %d: inbound gap, waiting %llu ms for fragment %u (%zu later ones buffered)\n",
                         c.id, (unsigned long long)(t - c.rx_gap_ms), c.rx_next, c.ooo.size());
        }
    }
    void log_link(Conn& c, const char* why) {
        if (!c.sent_frags) return;
        if (c.stall_ms) c.longest_stall = std::max(c.longest_stall, now_ms() - c.stall_ms);
        std::fprintf(stderr,
                     "UDPC conn %d %s: %llu fragments sent, %llu timeouts, resends %llu timed / %llu fast / %llu probe, "
                     "longest stall %llu ms, srtt %.0f ms\n",
                     c.id, why, (unsigned long long)c.sent_frags, (unsigned long long)c.timeouts,
                     (unsigned long long)c.rto_resends, (unsigned long long)c.fast_resends,
                     (unsigned long long)c.probes, (unsigned long long)c.longest_stall, c.srtt);
        if (c.relay_tx || c.relay_rx)
            std::fprintf(stderr, "UDPC conn %d relay use: %llu datagrams out, %llu in, %d move(s) to the relay, ended on %s\n",
                         c.id, (unsigned long long)c.relay_tx, (unsigned long long)c.relay_rx, c.relay_moves,
                         c.via_relay ? "the relay" : "the direct path");
    }
    // A link that never came up. Datagrams from the peer's address but no link = its packets arrive and ours do not
    // (or it answers from a port we were not told); none at all = nothing of the peer gets through to us.
    void log_never(Conn& c, const char* why) {
        std::fprintf(stderr, "UDPC conn %d: connect %s after %llu ms, %llu SYNs to %s%s%s, nothing answered; %llu "
                             "datagrams came from that address%s\n", c.id, why,
                     (unsigned long long)(now_ms() - c.start_ms), (unsigned long long)c.syns, where(c.peer).c_str(),
                     c.alt.ip_be ? " and its LAN candidate" : "",
                     c.relay_syn_ms ? " and through the lobby relay" : c.member && relay_->usable(c.member) ? "" : " (no relay)",
                     (unsigned long long)c.rx_from_ip,
                     stun_.mapping == 0 ? "; our NAT is symmetric" : stun_.mapping == 1 ? "; our NAT is not symmetric" : "");
    }
    void close(Conn& c, CloseReason r, std::vector<Event>& ev) {
        if (c.st == LinkState::Closed) return;
        static const char* const kWhy[] = {"closed here", "closed by the peer", "timed out", "reset", "failed"};
        if (c.st == LinkState::Connecting) log_never(c, kWhy[int(r)]);
        else if (c.st == LinkState::Connected)
            std::fprintf(stderr, "UDPC conn %d: %s after %llu s up, peer heard %llu ms ago\n", c.id, kWhy[int(r)],
                         (unsigned long long)((now_ms() - c.connected_ms) / 1000),
                         (unsigned long long)(now_ms() - c.last_rx_ms));
        log_link(c, kWhy[int(r)]);
        c.st = LinkState::Closed;
        c.unsent.clear();
        c.inflight.clear();
        c.queued = 0;
        ev.push_back({Event::Closed, c.id, r, {}});
    }
    void connected(Conn& c, uint32_t peer_session, std::vector<Event>& ev, uint16_t relay_from) {
        c.st = LinkState::Connected;
        c.peer_session = peer_session;
        c.connected_ms = c.path_ms = c.direct_rx_ms = c.link_rx_ms = c.probe_ok_ms = now_ms();
        c.via_relay = relay_from != 0;
        if (c.via_relay)
            std::fprintf(stderr, "UDPC conn %d connected after %llu ms (%llu SYNs) through the lobby relay (member 0x%x)\n",
                         c.id, (unsigned long long)(c.connected_ms - c.start_ms), (unsigned long long)c.syns, c.member);
        else
            std::fprintf(stderr, "UDPC conn %d connected after %llu ms (%llu SYNs) with %s\n", c.id,
                         (unsigned long long)(c.connected_ms - c.start_ms), (unsigned long long)c.syns,
                         where(c.peer).c_str());
        ev.push_back({Event::Connected, c.id, CloseReason::Local, {}});
        pump_send(c, now_ms());
    }

    int stray_logged_ = 0;  // I/O thread only
    // relay_from: the sending seat when the datagram came through the lobby relay (`from` is unused then), else 0.
    void on_datagram(const uint8_t* b, size_t n, const sockaddr_in& from, std::vector<Event>& ev, uint16_t relay_from = 0) {
        if (!relay_from && force_relay_) return;  // test switch: nothing direct counts
        if (!relay_from)
            for (auto& [id, k] : conns_)
                if (k.st == LinkState::Connecting && k.peer.ip_be == from.sin_addr.s_addr) ++k.rx_from_ip;
        if (n < kHeader || get16(b) != kMagic || b[2] != kVersion) return;
        uint8_t type = b[3];
        uint16_t src_vport = get16(b + 4), dst_vport = get16(b + 6);
        uint32_t session = get32(b + 8);
        Conn* c = nullptr;
        if (src_vport != dst_vport) return;
        // Our own datagram come back: a peer's advertised endpoint leads to us (a housemate told with a port the
        // router maps to this PC, reached through the router's hairpin). Never a peer; keep trying the other paths.
        for (auto& [id, k] : conns_)
            if (k.my_session == session) return;
        // Direct path probes: the link is found by the peer's session, whatever address they come from.
        if (type == kProbe || type == kProbeAck) {
            if (relay_from) return;
            for (auto& [id, k] : conns_)
                if (k.st == LinkState::Connected && k.peer_session == session && k.lvport == dst_vport)
                    return on_probe(k, type, b, n, from, now_ms());
            return;
        }
        if (relay_from) {  // the lobby names the sending seat: no address to match
            for (auto& [id, k] : conns_)
                if (k.st != LinkState::Closed && k.member == relay_from && k.lvport == dst_vport) c = &k;
            if (!c) return;  // no link to that seat (yet): its SYN comes again
            if (c->st == LinkState::Connected && type != kSyn && type != kSynAck && session != c->peer_session) return;
        }
        for (auto& [id, k] : conns_)
            if (!c && k.st != LinkState::Closed && same(k, from.sin_addr.s_addr, from.sin_port, dst_vport)) c = &k;
        if (c && !relay_from) c->alt = {};  // the public endpoint works: stop trying the LAN candidate
        // On the relay path the peer's direct datagrams may come from an address we were never told (it found a way
        // back first): its session names the link.
        if (!c && session && type != kSyn && type != kSynAck)
            for (auto& [id, k] : conns_)
                if (k.st == LinkState::Connected && k.via_relay && k.peer_session == session && k.lvport == dst_vport) c = &k;
        // LAN candidate answered (SYN or SYNACK from it): the peer is behind our NAT, talk to it there from now on.
        if (!c && (type == kSyn || type == kSynAck))
            for (auto& [id, k] : conns_)
                if (k.st == LinkState::Connecting && k.alt.ip_be == from.sin_addr.s_addr &&
                    k.alt.port_be == from.sin_port && k.lvport == dst_vport) {
                    std::fprintf(stderr, "UDPC conn %d: peer reached on its LAN address %s:%u\n", k.id,
                                 stun::ip_str(k.alt.ip_be).c_str(), ntohs(k.alt.port_be));
                    k.peer.ip_be = k.alt.ip_be, k.peer.port_be = k.alt.port_be, k.alt = {};
                    c = &k;
                    break;
                }
        // Peer-reflexive port (as in ICE): a SYN from the right IP but another port, while we are still connecting to
        // that IP, means the peer's NAT mapped it elsewhere (or its STUN endpoint update reached us after we started).
        // Adopt the observed port; the SYN proves the peer is trying to reach us on this Rudp port.
        // The advertised port the sender put in its SYN / SYNACK (the one the lobby told us) picks the link when several
        // peers share that IP (two players in one home), and lets a SYNACK re-target too.
        if (!c && (type == kSyn || type == kSynAck)) {
            Conn* cand = nullptr;
            int n_cand = 0;
            uint16_t cl_port = 0;
            if (n >= kHeader + 6) std::memcpy(&cl_port, b + kHeader + 4, 2);
            for (auto& [id, k] : conns_) {
                if (k.st != LinkState::Connecting || k.peer.ip_be != from.sin_addr.s_addr || k.lvport != dst_vport)
                    continue;
                if (cl_port && k.adv.port_be == cl_port) {
                    cand = &k, n_cand = 1;
                    break;
                }
                if (type == kSyn) cand = &k, ++n_cand;
            }
            if (n_cand == 1) {
                std::fprintf(stderr, "UDPC conn %d: peer port %u -> %u (seen from its %s)\n", cand->id,
                             ntohs(cand->peer.port_be), ntohs(from.sin_port), type == kSyn ? "SYN" : "SYNACK");
                cand->peer.port_be = from.sin_port;
                c = cand;
            }
        }
        // A connected peer whose router gave it another public port mid-link (bug reports 41-44: one link went
        // silent both ways while the others lived): same address, the session it has used all along. Follow it, or
        // each side would wait 10 s for a peer that is still talking.
        if (!c && session && type != kSyn && type != kSynAck)
            for (auto& [id, k] : conns_)
                if (k.st == LinkState::Connected && k.peer.ip_be == from.sin_addr.s_addr && k.lvport == dst_vport &&
                    k.peer_session == session) {
                    std::fprintf(stderr, "UDPC conn %d: peer now sends from port %u (was port %u): following it\n", k.id,
                                 ntohs(from.sin_port), ntohs(k.peer.port_be));
                    k.peer.port_be = from.sin_port;
                    c = &k;
                    break;
                }
        if (!c) {  // unsolicited: the peer keeps retrying its SYN until we connect() too
            if (type != kSyn && stray_logged_ < 8 && ++stray_logged_)
                std::fprintf(stderr, "UDPC datagram type %u from a source no link has (port %u): dropped\n", type,
                             ntohs(from.sin_port));
            return;
        }
        uint64_t t = now_ms();
        if (type == kSyn) {
            // A peer that started earlier already tries the relay too. Our side has only just started, so the direct path
            // gets its chance first; the SYN comes again.
            if (relay_from && !force_relay_ && t - c->start_ms < kDirectFirstMs) return;
            c->last_rx_ms = t;
            if (c->st == LinkState::Connecting) connected(*c, session, ev, relay_from);
            else if (session != c->peer_session) { close(*c, CloseReason::Reset, ev); return; }
            path_rx(*c, relay_from, type, t);
            send_hello(*c, relay_from ? nullptr : &c->peer, kSynAck);  // on the path the SYN took
            return;
        }
        if (type == kSynAck) {
            c->last_rx_ms = t;
            if (c->st == LinkState::Connecting) connected(*c, session, ev, relay_from);
            else if (session == c->peer_session) path_rx(*c, relay_from, type, t);
            return;
        }
        if (c->st != LinkState::Connected || session != c->peer_session) return;
        c->last_rx_ms = t;
        path_rx(*c, relay_from, type, t);
        if (type != kAck) probe(*c, t);
        switch (type) {
        case kData: {
            if (n < kHeader + 5) return;
            uint32_t seq = get32(b + kHeader);
            bool last = b[kHeader + 4] & 1;
            c->ack_due = true;
            if (seq_lt(seq, c->rx_next) || seq - c->rx_next >= kRxWindow) return;
            uint32_t rx_was = c->rx_next;
            c->ooo.emplace(seq, std::make_pair(last, std::vector<uint8_t>(b + kHeader + 5, b + n)));
            for (auto it = c->ooo.find(c->rx_next); it != c->ooo.end(); it = c->ooo.find(c->rx_next)) {
                auto& [l, d] = it->second;
                if (c->assembling.size() + d.size() > kMaxMessage) { close(*c, CloseReason::Error, ev); return; }
                c->assembling.insert(c->assembling.end(), d.begin(), d.end());
                if (l) {
                    ev.push_back({Event::Message, c->id, CloseReason::Local, std::move(c->assembling)});
                    c->assembling.clear();
                }
                c->ooo.erase(it);
                ++c->rx_next;
            }
            if (c->rx_gap_ms && (c->rx_next != rx_was || c->ooo.empty())) {
                if (c->rx_gap_logged)
                    std::fprintf(stderr, "UDPC conn %d: inbound gap filled after %llu ms\n", c->id,
                                 (unsigned long long)(t - c->rx_gap_ms));
                c->rx_gap_ms = 0, c->rx_gap_logged = false;
            }
            if (!c->ooo.empty() && !c->rx_gap_ms) c->rx_gap_ms = t;
            break;
        }
        case kAck: {
            if (n < kHeader + 8) return;
            uint32_t next = get32(b + kHeader), bits = get32(b + kHeader + 4);
            size_t progress = 0, samples = 0;
            double since_first = -1;  // smallest time since the first transmission among retransmitted fragments acked
            // ACK on a dark link: what was sent before now went into the outage (its age is the outage, not the RTT;
            // in dark mode most of it was never resent, so Karn alone would take it as a sample).
            // Only once per sample: on a path slower than the RTO every ACK gap looks dark, and moving flow_ms each
            // time would exclude every fragment for good (seen: srtt stuck for 44 s).
            if (dark(*c, t) && c->sample_ms >= c->flow_ms) c->flow_ms = t;
            auto acked = [&](std::map<uint32_t, Frag>::iterator it) {
                if (it->second.first_ms < c->flow_ms) {
                    // sent into the outage: no sample
                } else if (!it->second.resent) {  // Karn: RTT samples only from first transmissions
                    sample(*c, double(t - it->second.sent_ms), t);
                    ++samples;
                } else {
                    double r = double(t - it->second.first_ms);
                    if (since_first < 0 || r < since_first) since_first = r;
                }
                c->queued -= it->second.data.size();
                ++progress;
                return c->inflight.erase(it);
            };
            for (auto it = c->inflight.begin(); it != c->inflight.end();)
                it = seq_lt(it->first, next) ? acked(it) : std::next(it);
            for (uint32_t i = 0; i < 32; ++i)
                if (bits & (1u << i)) {
                    auto it = c->inflight.find(next + 1 + i);
                    if (it != c->inflight.end()) acked(it);
                }
            if (!samples && since_first >= 0 && t - c->sample_ms >= std::max<uint64_t>(2 * rto(*c, 0), kNoSampleMs))
                sample(*c, since_first, t);
            if (progress) c->progress_ms = t, c->backoff = 0;
            probe(*c, t);  // an ACK that acked nothing on a dark link
            // Fast retransmit: holes below the highest selectively acked seq are resent without waiting for the RTO
            // (at most once per smoothed RTT each).
            if (bits) {
                uint32_t top = next + 1 + uint32_t(31 - __builtin_clz(bits));
                for (uint32_t s = next; seq_lt(s, top); ++s) {
                    auto it = c->inflight.find(s);
                    if (it != c->inflight.end() && double(t - it->second.sent_ms) >= std::max(c->srtt, 5.0)) {
                        it->second.resent = true;
                        send_frag(*c, it->second, t);
                        ++c->fast_resends;
                    }
                }
            }
            pump_send(*c, t);
            break;
        }
        case kFin: close(*c, CloseReason::PeerClosed, ev); break;
        case kSide: ev.push_back({Event::Side, c->id, CloseReason::Local, std::vector<uint8_t>(b + kHeader, b + n)}); break;
        default: break;  // kPing: keepalive only; unknown types (newer peers) are dropped
        }
    }

    // STUN (net/stun.h): one server at a time, resend at 0/250/750/1750 ms, kStunPerServerMs per server, then the next.
    static constexpr unsigned kStunPerServerMs = 3000;
    static constexpr int kStunMaxMoves = 3;
    struct Stun {
        StunState st = StunState::Idle;
        bool resolved = false;      // every name has its answer
        std::vector<std::pair<uint32_t, uint16_t>> targets;
        std::vector<std::string> names;
        size_t idx = 0;
        stun::TxId tx;
        uint64_t server_start = 0, next = 0;
        unsigned gap = 250;
        uint32_t ip = 0;
        uint16_t port = 0;
        stun::TxId refresh_tx;      // Done: the last refresh request
        uint64_t refresh_at = 0;
        int moves = 0;              // times a refresh showed another public endpoint
        // Done: one more server is asked once. The same public endpoint from both = the router gives this socket one
        // mapping for everybody (hole punching can work); another one = symmetric NAT (a peer cannot guess our port).
        int check_idx = -1, check_tries = 0;
        stun::TxId check_tx;
        uint64_t check_next = 0;
        bool checked = false;
        int mapping = -1;           // -1 unknown, 1 same for every destination, 0 symmetric
    };
    void stun_request(const stun::TxId& tx, size_t idx) {
        auto req = stun::encode_binding_request(tx);
        sockaddr_in a{};
        a.sin_family = AF_INET, a.sin_addr.s_addr = stun_.targets[idx].first, a.sin_port = stun_.targets[idx].second;
        sendto(sock_, reinterpret_cast<const char*>(req.data()), int(req.size()), 0, reinterpret_cast<sockaddr*>(&a), sizeof a);
    }
    void stun_request(const stun::TxId& tx) { stun_request(tx, stun_.idx); }
    // Servers are used in the configured order; one whose name is still being looked up is passed over only after
    // kNameGraceMs.
    static constexpr uint64_t kNameGraceMs = 1000;
    void stun_take_names(uint64_t t) {
        if (!resolving_ || stun_.resolved) return;
        std::lock_guard<std::mutex> lk(resolving_->mu);
        bool earlier_pending = false, any_pending = false;
        for (auto& n : resolving_->names) {
            if (n.st == 0) earlier_pending = any_pending = true;
            if (n.st != 1 || (earlier_pending && t - resolving_->start_ms < kNameGraceMs)) continue;
            stun_.targets.push_back({n.ip, n.port}), stun_.names.push_back(n.name);
            n.st = 3;
        }
        for (auto& n : resolving_->names) any_pending |= n.st == 1;
        if (!any_pending) stun_.resolved = true;
    }
    // Bug-report logs redact a.b.c.d:port, so the ports are printed on their own.
    void stun_check_tick(uint64_t t) {
        for (size_t i = 0; i < stun_.targets.size() && stun_.check_idx < 0 && !stun_.checked; ++i)
            if (i != stun_.idx && stun_.targets[i] != stun_.targets[stun_.idx]) stun_.check_idx = int(i), stun_.checked = true;
        if (stun_.check_idx < 0 || t < stun_.check_next) return;
        if (stun_.check_tries >= 4) {
            stun_.check_idx = -1;
            std::fprintf(stderr, "STUN NAT check (UDP port %u): no second server answered, NAT type unknown\n", port_);
            return;
        }
        if (!stun_.check_tries++) stun_.check_tx = stun::new_txid();
        stun_request(stun_.check_tx, size_t(stun_.check_idx));
        stun_.check_next = t + 500;
    }
    void stun_check_answer(uint32_t ip, uint16_t port) {
        stun_.check_idx = -1;
        stun_.mapping = ip == stun_.ip && port == stun_.port ? 1 : 0;
        if (stun_.mapping)
            std::fprintf(stderr, "STUN NAT check (UDP port %u): a second server sees the same public port %u (%s): "
                                 "hole punching can work\n", port_, ntohs(port),
                         ntohs(port) == port_ ? "the router keeps our port" : "the router changed our port");
        else
            std::fprintf(stderr, "STUN NAT check (UDP port %u): SYMMETRIC NAT, the first server saw public port %u, a "
                                 "second sees %u%s. A peer cannot reach us unless it has an open port itself\n", port_,
                         ntohs(stun_.port), ntohs(port), ip == stun_.ip ? "" : " on another address");
    }
    void stun_tick(uint64_t t) {
        stun_take_names(t);
        // A room's host can wait minutes with no P2P traffic; routers drop an unused UDP mapping after 30 s or more,
        // and the next one may get another public port than the lobby has. Asking again keeps it, and shows a change.
        if (stun_.st == StunState::Done && refresh_ms_ && stun_.moves < kStunMaxMoves && t >= stun_.refresh_at) {
            stun_.refresh_tx = stun::new_txid();
            stun_request(stun_.refresh_tx);
            stun_.refresh_at = t + refresh_ms_;
        }
        if (stun_.st == StunState::Done) stun_check_tick(t);
        if (stun_.st != StunState::Running) return;
        if (stun_.server_start && t - stun_.server_start >= kStunPerServerMs) {
            std::fprintf(stderr, "STUN no answer from server %zu\n", stun_.idx);
            ++stun_.idx, stun_.server_start = 0;
        }
        if (stun_.idx >= stun_.targets.size()) {
            if (!stun_.resolved) return;  // a name is still being looked up
            stun_.st = StunState::Failed;
            std::fprintf(stderr, "STUN failed (UDP port %u): no server answered\n", port_);
            return;
        }
        if (!stun_.server_start) stun_.server_start = stun_.next = t, stun_.gap = 250, stun_.tx = stun::new_txid();
        if (t < stun_.next) return;
        stun_request(stun_.tx);
        stun_.next = t + stun_.gap, stun_.gap *= 2;
    }
    void on_stun(const uint8_t* b, size_t n) {
        uint32_t ip;
        uint16_t port;
        if (stun_.st == StunState::Done) {  // answer to the check or to a refresh (only a changed mapping matters)
            if (stun_.check_idx >= 0 && stun_.check_tries &&
                stun::decode_binding_response(b, n, stun_.check_tx, &ip, &port) == stun::Parse::Ok) {
                stun_check_answer(ip, port);
                return;
            }
            if (stun::decode_binding_response(b, n, stun_.refresh_tx, &ip, &port) != stun::Parse::Ok) return;
            if (ip == stun_.ip && port == stun_.port) return;
            // A router that gives another port on every question would make us report a new endpoint each time.
            const bool last = ++stun_.moves >= kStunMaxMoves;
            std::fprintf(stderr, "STUN UDP port %u: the router moved us from public port %u to %u%s%s\n", port_,
                         ntohs(stun_.port), ntohs(port), ip == stun_.ip ? "" : " and to another address",
                         last ? "; it keeps moving, not asked again" : "");
            stun_.ip = ip, stun_.port = port;
            return;
        }
        if (stun_.st != StunState::Running) return;
        auto r = stun::decode_binding_response(b, n, stun_.tx, &ip, &port);
        if (r == stun::Parse::Ok) {
            stun_.st = StunState::Done, stun_.ip = ip, stun_.port = port;
            stun_.refresh_at = now_ms() + refresh_ms_;
            std::fprintf(stderr, "STUN UDP port %u is %s:%u in public (via %s)\n", port_, stun::ip_str(ip).c_str(),
                         ntohs(port), stun_.idx < stun_.names.size() ? stun_.names[stun_.idx].c_str() : "?");
        } else if (r == stun::Parse::Error) {
            ++stun_.idx, stun_.server_start = 0;  // error response: try the next server
        }
    }

    void timers(std::vector<Event>& ev) {
        uint64_t t = now_ms();
        stun_tick(t);
        for (auto& [id, c] : conns_) {
            if (c.st == LinkState::Connecting) {
                if (t - c.start_ms > opt_.connect_timeout_ms) { close(c, CloseReason::Timeout, ev); continue; }
                if (t - c.last_syn_ms >= 100) send_syn(c), c.last_syn_ms = t;
                relay_syn(c, t);
                continue;
            }
            if (c.st != LinkState::Connected) continue;
            if (t - c.last_rx_ms > opt_.idle_timeout_ms) { close(c, CloseReason::Timeout, ev); continue; }
            // A connected direct link gone quiet (the peer pings every second): carry on through the lobby relay
            // instead of waiting for the idle timeout to drop the player.
            if (!c.via_relay && t - c.direct_rx_ms >= opt_.failover_ms && c.member && relay_->usable(c.member))
                to_relay(c, t, "peer silent");
            // Probes find the link by its session, its other datagrams only by the peer's address: when that changed
            // (another network, housemates who picked different addresses of each other) the probes are still answered
            // and nothing else arrives. The way back from the relay takes the address the answers come from.
            else if (!c.via_relay && t - c.last_rx_ms >= opt_.mute_ms && c.member && relay_->usable(c.member))
                to_relay(c, t, "only probes get through");
            if (!c.via_relay && c.failovers && t - c.path_ms >= opt_.steady_ms) c.failovers = 0;
            probe_tick(c, t);
            bool dead = false;
            if (dark(c, t)) {
                if (c.backoff == 0 || t - c.rto_start >= rto(c, c.backoff)) {
                    if (++c.backoff > kMaxRetries) { close(c, CloseReason::Timeout, ev); continue; }
                    ++c.timeouts;
                    c.rto_start = t;
                    size_t n = 0;
                    for (auto it = c.inflight.begin(); it != c.inflight.end() && n < kRtoBurst; ++it, ++n) {
                        ++it->second.retries;
                        it->second.resent = true;
                        send_frag(c, it->second, t);
                    }
                    c.rto_resends += n;
                }
            } else {
                for (auto& [s, f] : c.inflight)
                    if (t - f.sent_ms >= rto(c, f.retries)) {
                        if (++f.retries > kMaxRetries) { dead = true; break; }
                        f.resent = true;
                        send_frag(c, f, t);
                        ++c.rto_resends;
                    }
            }
            if (dead) { close(c, CloseReason::Timeout, ev); continue; }
            stall_log(c, t);
            silence_log(c, t);
            pump_send(c, t);
            if (c.ack_due) send_ack(c);
            if (t - c.last_tx_ms >= 1000) send_ctl(c, kPing);
        }
        link_table(t);
    }

    // Bug-report logs redact a.b.c.d[:port]; these lines name a peer by a per-process tag, its port and its kind, so
    // a report still shows which links share an address and which path each one took.
    std::map<uint32_t, int> ip_tags_;  // under mu_
    static const char* ip_kind(uint32_t ip_be) {
        uint32_t h = ntohl(ip_be);
        if ((h >> 24) == 10 || (h >> 20) == 0xac1 || (h >> 16) == 0xc0a8) return "LAN";
        if ((h >> 24) == 127) return "this PC";
        if ((h >> 22) == (100u << 2 | 1)) return "carrier NAT";
        return "public";
    }
    std::string where(const PeerAddr& p) {
        auto it = ip_tags_.find(p.ip_be);
        if (it == ip_tags_.end()) it = ip_tags_.emplace(p.ip_be, int(ip_tags_.size()) + 1).first;
        char b[64];
        std::snprintf(b, sizeof b, "ip#%d port %u %s", it->second, ntohs(p.port_be), ip_kind(p.ip_be));
        return b;
    }
    // A connected peer pings at least every second: one line when it has been quiet for kSilentLogMs, one when it
    // is heard again (bug reports 41-48: one link of four went quiet long before the game noticed).
    void silence_log(Conn& c, uint64_t t) {
        uint64_t q = t - c.last_rx_ms;
        if (!c.silent_logged && q >= kSilentLogMs) {
            c.silent_logged = true;
            std::fprintf(stderr, "UDPC conn %d: peer silent for %llu ms (%s, %zu in flight, last sent %llu ms ago)\n",
                         c.id, (unsigned long long)q, where(c.peer).c_str(), c.inflight.size(),
                         (unsigned long long)(t - c.last_tx_ms));
        } else if (c.silent_logged && q < kSilentLogMs) {
            c.silent_logged = false;
            std::fprintf(stderr, "UDPC conn %d: peer heard again\n", c.id);
        }
    }
    uint64_t last_table_ms_ = 0;
    void link_table(uint64_t t) {
        if (conns_.empty()) last_table_ms_ = t;  // the first table comes kLinkTableMs after the first link
        if (conns_.empty() || t - last_table_ms_ < kLinkTableMs) return;
        last_table_ms_ = t;
        std::string s = "UDPC links (UDP port " + std::to_string(port_) + "):";
        char b[200];
        for (auto& [id, c] : conns_) {
            if (c.st == LinkState::Connecting)
                std::snprintf(b, sizeof b, " | conn %d connecting %llu ms to %s", id,
                              (unsigned long long)(t - c.start_ms), where(c.peer).c_str());
            else if (c.st == LinkState::Connected)
                std::snprintf(b, sizeof b, " | conn %d up %llu s, %s%s, heard %llu ms ago, srtt %.0f, %zu in flight", id,
                              (unsigned long long)((t - c.connected_ms) / 1000), where(c.peer).c_str(),
                              c.via_relay ? " via the relay" : "", (unsigned long long)(t - c.last_rx_ms), c.srtt,
                              c.inflight.size());
            else
                std::snprintf(b, sizeof b, " | conn %d closed", id);
            s += b;
        }
        std::fprintf(stderr, "%s\n", s.c_str());
    }

    void run() {
        std::vector<uint8_t> buf(65536);
        while (!stop_) {
            fd_set rs;
            FD_ZERO(&rs);
            FD_SET(sock_, &rs);
            timeval tv{0, 5000};
            int r = select(0, &rs, nullptr, nullptr, &tv);
            std::vector<Event> ev;
            {
                std::lock_guard<std::mutex> lk(mu_);
                if (r > 0) {
                    for (;;) {  // drain: socket is nonblocking
                        sockaddr_in from{};
                        int fl = sizeof from;
                        int n = recvfrom(sock_, reinterpret_cast<char*>(buf.data()), int(buf.size()), 0,
                                         reinterpret_cast<sockaddr*>(&from), &fl);
                        if (n < 0) break;  // WSAEWOULDBLOCK, or WSAECONNRESET (ICMP port unreachable): ignore
                        if (n < 4) continue;  // the inbox wake byte
                        if (stun::looks_like_stun(buf.data(), size_t(n))) { on_stun(buf.data(), size_t(n)); continue; }
                        on_datagram(buf.data(), size_t(n), from, ev);
                    }
                }
                std::deque<std::pair<uint16_t, std::vector<uint8_t>>> relayed;
                {
                    std::lock_guard<std::mutex> ik(inbox_->mu);
                    relayed.swap(inbox_->q);
                }
                for (auto& [m, d] : relayed) on_datagram(d.data(), d.size(), sockaddr_in{}, ev, m);
                for (auto& [id, c] : conns_)  // ack promptly after a receive batch
                    if (c.ack_due && c.st == LinkState::Connected) send_ack(c);
                timers(ev);
            }
            relay_->tick();
            for (auto& e : ev) {
                if (e.kind == Event::Connected) sink_->on_connected(e.id);
                else if (e.kind == Event::Message) sink_->on_message(e.id, e.data.data(), e.data.size());
                else if (e.kind == Event::Side) sink_->on_side(e.id, e.data.data(), e.data.size());
                else sink_->on_closed(e.id, e.reason);
            }
        }
    }

    UdpCarrierOptions opt_;
    const uint64_t refresh_ms_ = opt_.stun_refresh_ms < 0 ? kStunRefreshMs : uint64_t(opt_.stun_refresh_ms);
    CarrierSink* sink_;
    SOCKET sock_;
    relay::Port* relay_;
    const bool force_relay_;
    int relay_id_ = 0;
    struct Inbox {  // shared with the relay port's deliver callback (lobby thread)
        std::mutex mu;
        std::deque<std::pair<uint16_t, std::vector<uint8_t>>> q;
        SOCKET wake = INVALID_SOCKET;
        uint16_t port_be = 0;
    };
    std::shared_ptr<Inbox> inbox_ = std::make_shared<Inbox>();
    uint16_t port_ = 0;
    std::mutex mu_;
    std::map<ConnId, Conn> conns_;
    ConnId next_id_ = 1;
    unsigned tx_count_ = 0;
    std::atomic<bool> stop_{false};
    std::thread thread_;
    struct Resolving {  // shared with the (detached) DNS threads
        struct Name {
            int st = 0;  // 0 being looked up, 1 has an address, 2 failed, 3 taken by the I/O thread
            uint32_t ip = 0;
            uint16_t port = 0;
            std::string name;
        };
        std::mutex mu;
        std::vector<Name> names;  // in the configured order
        uint64_t start_ms = 0;
    };
    std::shared_ptr<Resolving> resolving_;
    Stun stun_;
};

}  // namespace

std::unique_ptr<Carrier> make_udp_carrier(const UdpCarrierOptions& opt, CarrierSink* sink) {
    if (!wsa_init()) return nullptr;
    SOCKET s;
    if (opt.adopt_socket != ~uintptr_t(0)) {
        s = SOCKET(opt.adopt_socket);
    } else {
        s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        if (s == INVALID_SOCKET) return nullptr;
        sockaddr_in a{};
        a.sin_family = AF_INET;
        a.sin_port = htons(opt.port);
        a.sin_addr.s_addr = htonl(INADDR_ANY);
        if (bind(s, reinterpret_cast<sockaddr*>(&a), sizeof a) != 0) { closesocket(s); return nullptr; }
    }
    u_long nb = 1;
    ioctlsocket(s, FIONBIO, &nb);
    BOOL no_reset = FALSE;  // ICMP port-unreachable must not break recvfrom (peer not up yet)
    DWORD ret = 0;
    WSAIoctl(s, _WSAIOW(IOC_VENDOR, 12) /*SIO_UDP_CONNRESET*/, &no_reset, sizeof no_reset, nullptr, 0, &ret, nullptr,
             nullptr);
    return std::make_unique<UdpCarrier>(opt, sink, s);
}

}  // namespace dcp::net
