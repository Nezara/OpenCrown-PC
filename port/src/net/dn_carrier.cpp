// DnCarrier (dn_carrier.h). Wire format: the 'DN' datagrams, the lobby relay and
// the mapping onto sceRudp. 'DN' fields are little endian. Threads as in UdpCarrier: one I/O thread receives (UDP and
// relayed datagrams), runs the timers and dispatches sink events with no carrier lock held; send() transmits from the
// caller's thread when the window allows. Lock order: carrier -> peer table; the relay sender runs under the carrier
// lock (it must only queue), relayed datagrams come in through a separate inbox, never under the carrier lock.
#include "net/dn_carrier.h"

#include "net/crypto.h"
#include "net/dn_table.h"
#include "net/stun.h"

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <bcrypt.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

namespace dcp::net {
namespace {

namespace dn = ::net::dn;

enum : uint8_t { kHello = 1, kHelloAck = 2, kData = 3, kAck = 4, kPing = 5, kPong = 6, kClose = 7, kPunch = 8 };
enum : uint8_t { kCloseUnspecified = 0, kCloseGame = 1, kCloseSocket = 2, kCloseProtocol = 3 };
constexpr size_t kHdr = 12, kHelloLen = 48, kDataHdr = 25, kAckLen = 20, kPingLen = 16, kCloseLen = 13;
constexpr size_t kFragment = 1150;             // datagram <= 1175 bytes
constexpr size_t kMaxMessage = 0x40000;
constexpr size_t kSendQueueMax = 4 * kMaxMessage;
constexpr uint32_t kRxWindow = 2048;
constexpr uint32_t kWinMin = 64, kWinMax = 512, kHardCap = 1024;
constexpr uint64_t kInitialRto = 1000;
constexpr uint32_t kTimerSpan = 33;            // timer-eligible packets from the oldest unacknowledged one
constexpr int kMaxTransmissions = 30;          // a packet due for its 31st transmission closes the link
constexpr uint64_t kPingMs = 1000, kFastHelloMs = 3000, kRelayAfterMs = 2500, kPathSilenceMs = 3000;
constexpr size_t kInboxMax = 1024;

uint64_t now_ms() {
    return uint64_t(std::chrono::duration_cast<std::chrono::milliseconds>(
                         std::chrono::steady_clock::now().time_since_epoch()).count());
}
void put32(uint8_t* p, uint32_t v) { for (int i = 0; i < 4; ++i) p[i] = uint8_t(v >> (8 * i)); }
void put64(uint8_t* p, uint64_t v) { for (int i = 0; i < 8; ++i) p[i] = uint8_t(v >> (8 * i)); }
uint32_t get32(const uint8_t* p) { return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24; }
uint64_t get64(const uint8_t* p) { return uint64_t(get32(p)) | uint64_t(get32(p + 4)) << 32; }
bool seq_lt(uint32_t a, uint32_t b) { return int32_t(a - b) < 0; }

bool wsa_init() {
    static bool ok = [] { WSADATA d; return WSAStartup(MAKEWORD(2, 2), &d) == 0; }();
    return ok;
}
uint32_t rand_nz() {
    static std::atomic<uint32_t> ctr{0};
    uint32_t v = 0;
    if (!BCRYPT_SUCCESS(BCryptGenRandom(nullptr, reinterpret_cast<PUCHAR>(&v), 4, BCRYPT_USE_SYSTEM_PREFERRED_RNG))) {
        LARGE_INTEGER q;
        QueryPerformanceCounter(&q);
        v = uint32_t(q.QuadPart * 2654435761u) ^ (GetCurrentProcessId() << 16) ^ (++ctr * 0x9e3779b9u);
    }
    return v ? v : 0x5a5a5a5au;
}
bool env_on(const char* name) {
    const char* e = std::getenv(name);
    return e && *e && std::strcmp(e, "0") != 0;
}
bool trace_on() {
    static const bool on = env_on("DCP_NET_TRACE");
    return on;
}
std::string addr_str(uint32_t ip_be, uint16_t port_be) {
    char b[48];
    if (dn::is_relay_addr(ip_be)) std::snprintf(b, sizeof b, "relay (member 0x%x)", dn::relay_member(port_be));
    else std::snprintf(b, sizeof b, "%s:%u", stun::ip_str(ip_be).c_str(), ntohs(port_be));
    return b;
}
bool same_cands(const std::vector<dn::Candidate>& a, const std::vector<dn::Candidate>& b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i)
        if (a[i].ip_be != b[i].ip_be || a[i].port_be != b[i].port_be) return false;
    return true;
}

struct Pkt {
    uint32_t seq = 0;
    uint8_t flags = 0;  // 1 first fragment, 2 last fragment
    std::vector<uint8_t> data;
    uint64_t sent = 0;  // last transmission
    int tries = 0;      // transmissions so far
    bool sacked = false, due = false;
};

struct Link {
    uint32_t tag = 0, nonce = 0, peer_tag = 0, peer_nonce = 0;
    uint64_t account = 0;
    uint16_t member = 0;
    LinkState st = LinkState::Connecting;
    ConnId conn = -1;      // the Rudp connection using this link; -1 = opened by the peer, the game has not asked yet
    uint32_t ip = 0;       // current path (network order); the relay pseudo address = through the lobby
    uint16_t port = 0;
    uint64_t start = 0, head_start = 0, last_hello = 0, last_rx = 0, last_rx_path = 0, last_ping = 0;
    bool relay_hello_logged = false;
    std::vector<dn::Candidate> cands;
    // send
    uint32_t next_seq = 1;
    std::deque<Pkt> unsent;
    std::map<uint32_t, Pkt> inflight;
    size_t sacked = 0, queued = 0;
    uint32_t cwnd = kWinMin, recover = 0;
    bool in_loss = false;
    double srtt = 0, rttvar = 0;
    bool sampled = false;
    // receive
    uint32_t rx_next = 1;
    std::map<uint32_t, std::pair<uint8_t, std::vector<uint8_t>>> ooo;
    std::vector<uint8_t> assembling;
    bool ack_due = false;
    std::deque<std::vector<uint8_t>> held;  // whole messages that arrived before the game attached
    size_t held_bytes = 0;
    // diagnostics
    uint64_t sent_pkts = 0, timer_resends = 0, fast_resends = 0;
};

struct ConnRec {
    PeerAddr peer;
    uint64_t start = 0;
    uint32_t tag = 0;  // link; 0 = the lobby has not named this address yet
    bool closed = false;
    std::deque<std::vector<uint8_t>> early;  // send() before a link exists
    size_t early_bytes = 0;
};

struct Event {
    enum Kind { Connected, Message, Closed } kind;
    ConnId id;
    CloseReason reason = CloseReason::Local;
    std::vector<uint8_t> data;
};

struct Inbox {
    std::mutex mu;
    bool dead = false;
    std::deque<std::pair<uint16_t, std::vector<uint8_t>>> q;
};

class DnCarrier final : public Carrier {
public:
    DnCarrier(const DnCarrierOptions& o, CarrierSink* sink, SOCKET s)
        : opt_(o), sink_(sink), sock_(s), table_(o.table ? o.table : &dn::global_table()),
          force_relay_(o.force_relay < 0 ? env_on("DCP_DN_FORCE_RELAY") : o.force_relay != 0),
          inbox_(std::make_shared<Inbox>()) {
        sockaddr_in a{};
        int al = sizeof a;
        if (getsockname(sock_, reinterpret_cast<sockaddr*>(&a), &al) == 0) port_ = ntohs(a.sin_port);
        std::fprintf(stderr, "DNC UDP port %u%s\n", port_, force_relay_ ? " (relay only: DCP_DN_FORCE_RELAY)" : "");
        std::shared_ptr<Inbox> box = inbox_;
        table_->set_relay_deliver([box](uint16_t from, const uint8_t* d, size_t n) {
            std::lock_guard<std::mutex> lk(box->mu);
            if (!box->dead && box->q.size() < kInboxMax) box->q.emplace_back(from, std::vector<uint8_t>(d, d + n));
        });
        thread_ = std::thread([this] { run(); });
    }
    ~DnCarrier() override {
        stop_ = true;
        if (thread_.joinable()) thread_.join();
        {
            std::lock_guard<std::mutex> lk(inbox_->mu);
            inbox_->dead = true;
            inbox_->q.clear();
        }
        std::lock_guard<std::mutex> lk(mu_);
        for (auto& [tag, l] : links_)
            if (l.st == LinkState::Connected) send_close(l, kCloseSocket), log_link(l, "closed (socket closing)");
        closesocket(sock_);
    }

    ConnId connect(const PeerAddr& peer, uint16_t local_vport) override {
        (void)local_vport;  // never on the wire: a link is the peer's account
        std::lock_guard<std::mutex> lk(mu_);
        for (auto& [id, r] : conns_)
            if (!r.closed && r.peer.ip_be == peer.ip_be && r.peer.port_be == peer.port_be) return -1;
        ConnId id = next_id_++;
        ConnRec& r = conns_[id];
        r.peer = peer;
        r.start = now_ms();
        Resolve res = resolve(id, r, r.start);
        if (res == Resolve::Duplicate) {
            std::fprintf(stderr, "DNC conn %d: %s already has a connection\n", id,
                         addr_str(peer.ip_be, peer.port_be).c_str());
            conns_.erase(id);
            return -1;
        }
        if (res == Resolve::Pending)
            std::fprintf(stderr, "DNC conn %d: %s not known yet, waiting for the lobby\n", id,
                         addr_str(peer.ip_be, peer.port_be).c_str());
        return id;
    }

    bool send(ConnId id, const uint8_t* data, size_t len) override {
        std::lock_guard<std::mutex> lk(mu_);
        auto it = conns_.find(id);
        if (it == conns_.end() || it->second.closed || len > kMaxMessage) return false;
        ConnRec& r = it->second;
        if (!r.tag) {
            if (r.early_bytes + len > kSendQueueMax) return false;
            r.early.emplace_back(data, data + len);
            r.early_bytes += len;
            return true;
        }
        auto l = links_.find(r.tag);
        if (l == links_.end() || l->second.st == LinkState::Closed) return false;
        if (l->second.queued + len > kSendQueueMax) return false;
        queue_message(l->second, data, len);
        pump_send(l->second, now_ms());
        return true;
    }

    size_t queued_bytes(ConnId id) override {
        std::lock_guard<std::mutex> lk(mu_);
        auto it = conns_.find(id);
        if (it == conns_.end() || it->second.closed) return 0;
        if (!it->second.tag) return it->second.early_bytes;
        auto l = links_.find(it->second.tag);
        return l == links_.end() ? 0 : l->second.queued;
    }
    LinkState state(ConnId id) override {
        std::lock_guard<std::mutex> lk(mu_);
        auto it = conns_.find(id);
        if (it == conns_.end() || it->second.closed) return LinkState::Closed;
        if (!it->second.tag) return LinkState::Connecting;
        auto l = links_.find(it->second.tag);
        return l == links_.end() ? LinkState::Closed : l->second.st;
    }
    void disconnect(ConnId id) override {
        std::lock_guard<std::mutex> lk(mu_);
        auto it = conns_.find(id);
        if (it == conns_.end()) return;
        if (it->second.tag) {
            auto l = links_.find(it->second.tag);
            if (l != links_.end() && l->second.st != LinkState::Closed) {
                if (l->second.st == LinkState::Connected) send_close(l->second, kCloseGame);
                log_link(l->second, "closed here");
                l->second.st = LinkState::Closed;  // erased by the I/O thread's sweep
                l->second.conn = -1;
            }
        }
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
        }
        // Detached, results through a shared box: a slow DNS server must not hold up the socket close.
        std::thread([box = resolving_, servers] {
            std::vector<std::pair<uint32_t, uint16_t>> t;
            std::vector<std::string> names;
            for (auto& s : servers) {
                uint32_t ip;
                uint16_t port;
                if (stun::resolve(s, &ip, &port)) t.push_back({ip, port}), names.push_back(s);
                else std::fprintf(stderr, "STUN cannot resolve %s\n", s.c_str());
            }
            std::lock_guard<std::mutex> lk(box->mu);
            box->targets = std::move(t), box->names = std::move(names), box->done = true;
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
    // Map 8.8: three PUNCH datagrams to every candidate of the peer behind this address.
    void punch(uint32_t ip_be, uint16_t port_be) override {
        if (dn::is_relay_addr(ip_be) || force_relay_) return;
        std::vector<dn::Candidate> to;
        dn::PeerInfo p;
        if (table_->peer_by_addr(ip_be, port_be, &p)) to = p.candidates;
        else to.push_back({ip_be, port_be});
        std::lock_guard<std::mutex> lk(mu_);
        for (auto& c : to) send_punch(c.ip_be, c.port_be);
    }

private:
    enum class Resolve { Attached, Pending, Duplicate };

    // ---- sending ----
    bool raw_send(uint32_t ip, uint16_t port, const uint8_t* b, size_t n) {
        bool relay = dn::is_relay_addr(ip);
        if (opt_.drop && opt_.drop(b, n, relay)) return true;
        if (relay) return table_->relay_send(dn::relay_member(port), b, n);
        sockaddr_in a{};
        a.sin_family = AF_INET, a.sin_port = port, a.sin_addr.s_addr = ip;
        return sendto(sock_, reinterpret_cast<const char*>(b), int(n), 0, reinterpret_cast<sockaddr*>(&a), sizeof a) ==
               int(n);
    }
    static void hdr(uint8_t* b, uint8_t type, uint32_t dst, uint32_t src) {
        b[0] = 'D', b[1] = 'N', b[2] = 1, b[3] = type;
        put32(b + 4, dst);
        put32(b + 8, src);
    }
    void send_punch(uint32_t ip, uint16_t port) {
        uint8_t b[kHdr];
        hdr(b, kPunch, 0, 0);
        for (int i = 0; i < 3; ++i) raw_send(ip, port, b, kHdr);
    }
    static void build_hello(uint8_t* b, uint8_t type, uint32_t dst, const Link& l, const dn::RoomSecret& s) {
        hdr(b, type, dst, l.tag);
        put64(b + 12, s.self_account);
        put64(b + 20, l.account);
        put32(b + 28, l.nonce);
        auto mac = ::net::hmac_sha256(s.key, 16, b, 32);
        std::memcpy(b + 32, mac.data(), 16);
    }
    // Map 8.2: every direct candidate each round; the relay too after the 2.5 s head start, or at once without a direct
    // candidate. Candidates are re-read each round (the lobby may send new ones; that restarts the head start).
    void send_hellos(Link& l, uint64_t t) {
        dn::RoomSecret s = table_->room_secret();
        if (!s.valid) return;
        dn::PeerInfo p;
        if (table_->peer_by_account(l.account, &p)) {
            if (!same_cands(p.candidates, l.cands)) {
                if (t - l.head_start < kRelayAfterMs) l.head_start = t;
                l.cands = p.candidates;
            }
            l.member = p.member_id;
        }
        uint8_t b[kHelloLen];
        build_hello(b, kHello, 0, l, s);
        bool direct = false;
        if (!force_relay_)
            for (auto& c : l.cands) raw_send(c.ip_be, c.port_be, b, sizeof b), direct = true;
        if ((!direct || t - l.head_start >= kRelayAfterMs) && table_->relay_usable()) {
            raw_send(dn::relay_ip_be(), dn::relay_port_be(l.member), b, sizeof b);
            if (!l.relay_hello_logged) {
                l.relay_hello_logged = true;
                std::fprintf(stderr, "DNC link %08x: %s, HELLO through the relay too\n", l.tag,
                             direct ? "no direct answer after 2.5 s" : "no direct candidate");
            }
        }
        l.last_hello = t;
    }
    void send_close(Link& l, uint8_t reason) {
        if (l.st != LinkState::Connected) return;
        uint8_t b[kCloseLen];
        hdr(b, kClose, l.peer_tag, l.tag);
        b[12] = reason;
        for (int i = 0; i < 3; ++i) raw_send(l.ip, l.port, b, sizeof b);
    }
    void send_ping(Link& l, uint64_t t) {
        uint8_t b[kPingLen];
        hdr(b, kPing, l.peer_tag, l.tag);
        put32(b + 12, uint32_t(t));
        raw_send(l.ip, l.port, b, sizeof b);
        l.last_ping = t;
    }
    uint32_t sack_bits(const Link& l) const {
        uint32_t bits = 0;
        for (uint32_t i = 0; i < 32; ++i)
            if (l.ooo.count(l.rx_next + 1 + i)) bits |= 1u << i;
        return bits;
    }
    void send_ack(Link& l) {
        uint8_t b[kAckLen];
        hdr(b, kAck, l.peer_tag, l.tag);
        put32(b + 12, l.rx_next);
        put32(b + 16, sack_bits(l));
        raw_send(l.ip, l.port, b, sizeof b);
        l.ack_due = false;
    }
    // A retransmission is the same packet with ack / sack rewritten.
    void send_data(Link& l, Pkt& p, uint64_t t) {
        uint8_t b[kDataHdr + kFragment];
        hdr(b, kData, l.peer_tag, l.tag);
        put32(b + 12, p.seq);
        put32(b + 16, l.rx_next);
        put32(b + 20, sack_bits(l));
        b[24] = p.flags;
        if (!p.data.empty()) std::memcpy(b + kDataHdr, p.data.data(), p.data.size());
        raw_send(l.ip, l.port, b, kDataHdr + p.data.size());
        p.sent = t;
        ++p.tries;
        p.due = false;
        l.ack_due = false;  // the DATA carries the same ack / sack
    }
    void queue_message(Link& l, const uint8_t* d, size_t len) {
        size_t off = 0;
        do {
            size_t n = std::min(kFragment, len - off);
            Pkt p;
            p.seq = l.next_seq++;
            p.flags = uint8_t((off == 0 ? 1 : 0) | (off + n == len ? 2 : 0));
            p.data.assign(d + off, d + off + n);
            l.unsent.push_back(std::move(p));
            off += n;
        } while (off < len);
        l.queued += len;
    }
    void pump_send(Link& l, uint64_t t) {
        if (l.st != LinkState::Connected) return;
        while (!l.unsent.empty()) {
            if (l.inflight.size() - l.sacked >= l.cwnd) break;
            uint32_t lo = l.inflight.empty() ? l.unsent.front().seq : l.inflight.begin()->first;
            if (l.unsent.front().seq - lo >= kHardCap) break;
            Pkt p = std::move(l.unsent.front());
            l.unsent.pop_front();
            uint32_t s = p.seq;
            ++l.sent_pkts;
            send_data(l, l.inflight.emplace(s, std::move(p)).first->second, t);
        }
    }

    // ---- timers / RTT ----
    static uint64_t rto(const Link& l) {
        if (!l.sampled) return kInitialRto;
        double r = l.srtt + std::max(4 * l.rttvar, 50.0);
        return uint64_t(std::clamp(r, 100.0, 2000.0));
    }
    static void sample(Link& l, double r) {
        if (!l.sampled) {  // RFC 6298 2.2
            l.srtt = r, l.rttvar = r / 2, l.sampled = true;
        } else {
            l.rttvar = 0.75 * l.rttvar + 0.25 * std::abs(l.srtt - r);
            l.srtt = 0.875 * l.srtt + 0.125 * r;
        }
    }
    static void on_loss(Link& l) {
        if (l.in_loss) return;  // once per loss episode: until everything sent before it is acknowledged
        l.cwnd = std::max(kWinMin, l.cwnd / 2);
        l.in_loss = true;
        l.recover = l.next_seq;
    }
    // False: the packet would be on its 31st transmission, the link is closed (no CLOSE).
    bool resend(Link& l, Pkt& p, uint64_t t) {
        if (p.tries >= kMaxTransmissions) {
            close_link(l, CloseReason::Timeout, "the peer stopped acknowledging");
            return false;
        }
        on_loss(l);
        send_data(l, p, t);
        return true;
    }

    // ---- links ----
    Link* live_link(uint64_t account) {
        for (auto& [tag, l] : links_)
            if (l.account == account && l.st != LinkState::Closed) return &l;
        return nullptr;
    }
    Link& new_link(const dn::PeerInfo& p, uint64_t t) {
        uint32_t tag;
        do tag = rand_nz();
        while (links_.count(tag));
        Link& l = links_[tag];
        l.tag = tag;
        l.nonce = rand_nz();
        l.account = p.account;
        l.member = p.member_id;
        l.cands = p.candidates;
        l.start = l.head_start = t;
        return l;
    }
    void emit(Event::Kind k, ConnId id, CloseReason r = CloseReason::Local, std::vector<uint8_t> d = {}) {
        events_.push_back({k, id, r, std::move(d)});
    }
    void attach(ConnId id, ConnRec& r, Link& l, uint64_t t) {
        l.conn = id;
        r.tag = l.tag;
        for (auto& m : r.early) queue_message(l, m.data(), m.size());
        r.early.clear(), r.early_bytes = 0;
        if (l.st == LinkState::Connected) {
            std::fprintf(stderr, "DNC conn %d: on link %08x (opened by the peer, %zu messages waiting)\n", id, l.tag,
                         l.held.size());
            emit(Event::Connected, id);
            for (auto& m : l.held) emit(Event::Message, id, CloseReason::Local, std::move(m));
            l.held.clear(), l.held_bytes = 0;
            pump_send(l, t);
        }
    }
    // Map 10: the address the game gave sceRudpInitiate -> the peer's account -> its one link.
    Resolve resolve(ConnId id, ConnRec& r, uint64_t t) {
        dn::PeerInfo p;
        if (!table_->peer_by_addr(r.peer.ip_be, r.peer.port_be, &p)) return Resolve::Pending;
        Link* l = live_link(p.account);
        if (l && l->conn >= 0 && l->conn != id) return Resolve::Duplicate;
        if (!l) {
            l = &new_link(p, t);
            std::fprintf(stderr, "DNC conn %d: link %08x to account %llx (member 0x%x), %zu direct candidates\n", id,
                         l->tag, (unsigned long long)p.account, p.member_id, force_relay_ ? 0 : p.candidates.size());
            attach(id, r, *l, t);
            send_hellos(*l, t);
            return Resolve::Attached;
        }
        attach(id, r, *l, t);
        return Resolve::Attached;
    }
    void log_link(const Link& l, const char* why) {
        std::fprintf(stderr,
                     "DNC link %08x (account %llx, conn %d) %s: %llu packets sent, resends %llu timed / %llu fast, "
                     "srtt %.0f ms, window %u\n",
                     l.tag, (unsigned long long)l.account, l.conn, why, (unsigned long long)l.sent_pkts,
                     (unsigned long long)l.timer_resends, (unsigned long long)l.fast_resends, l.srtt, l.cwnd);
    }
    void close_link(Link& l, CloseReason r, const char* why) {
        if (l.st == LinkState::Closed) return;
        log_link(l, why);
        l.st = LinkState::Closed;
        l.unsent.clear(), l.inflight.clear(), l.queued = 0, l.sacked = 0;
        if (l.conn >= 0) {
            auto it = conns_.find(l.conn);
            if (it != conns_.end() && !it->second.closed) {
                it->second.closed = true;
                emit(Event::Closed, l.conn, r);
            }
        }
    }
    void connected(Link& l, uint32_t ip, uint16_t port, uint64_t t) {
        l.st = LinkState::Connected;
        l.ip = ip, l.port = port;
        l.last_rx = l.last_rx_path = t;
        std::fprintf(stderr, "DNC link %08x (account %llx, conn %d) connected via %s after %llu ms\n", l.tag,
                     (unsigned long long)l.account, l.conn, addr_str(ip, port).c_str(),
                     (unsigned long long)(t - l.start));
        if (l.conn >= 0) emit(Event::Connected, l.conn);
        send_ping(l, t);  // first PING at connect
        pump_send(l, t);
    }
    void deliver(Link& l, std::vector<uint8_t>&& m) {
        if (l.conn >= 0) {
            emit(Event::Message, l.conn, CloseReason::Local, std::move(m));
        } else if (l.held_bytes + m.size() <= kSendQueueMax) {
            l.held_bytes += m.size();
            l.held.push_back(std::move(m));
        } else {
            std::fprintf(stderr, "DNC link %08x: game has not opened this connection, message dropped\n", l.tag);
        }
    }

    // ---- receiving ----
    // Map 8.2. relay_from: sender's member id when it came through the relay, else 0.
    void on_handshake(const uint8_t* b, size_t n, uint32_t ip, uint16_t port, uint16_t relay_from) {
        uint8_t type = b[3];
        const char* what = type == kHello ? "HELLO" : "HELLO_ACK";
        auto drop = [&](const char* why) {
            if (trace_on())
                std::fprintf(stderr, "NETTRACE dn %s from %s dropped: %s\n", what, addr_str(ip, port).c_str(), why);
        };
        if (n != kHelloLen) return drop("length");
        dn::RoomSecret s = table_->room_secret();
        if (!s.valid || !s.self_account) return drop("no room key");
        auto mac = ::net::hmac_sha256(s.key, 16, b, 32);
        if (std::memcmp(mac.data(), b + 32, 16) != 0) return drop("MAC (other room key)");
        uint32_t dst = get32(b + 4), src = get32(b + 8), nonce = get32(b + 28);
        uint64_t sender = get64(b + 12), target = get64(b + 20);
        if (target != s.self_account) return drop("not for our account");
        dn::PeerInfo p;
        if (!table_->peer_by_account(sender, &p)) return drop("account not introduced by the lobby");
        if (!src) return drop("source tag 0");
        if (relay_from && relay_from != p.member_id) return drop("relay member is not the sender's");
        uint64_t t = now_ms();
        if (type == kHello) {
            Link* l = live_link(sender);
            if (l && l->st == LinkState::Connected && l->peer_nonce != nonce) {
                std::fprintf(stderr, "DNC link %08x: the peer restarted (new nonce), replaced\n", l->tag);
                close_link(*l, CloseReason::Reset, "replaced");
                l = nullptr;
            }
            if (!l) l = &new_link(p, t);
            l->peer_tag = src, l->peer_nonce = nonce;
            uint8_t a[kHelloLen];
            build_hello(a, kHelloAck, src, *l, s);
            raw_send(ip, port, a, sizeof a);  // every valid HELLO is answered, to where it came from
            if (l->st == LinkState::Connecting) connected(*l, ip, port, t);
            else l->last_rx = t;
            return;
        }
        auto it = links_.find(dst);
        if (it == links_.end() || it->second.st == LinkState::Closed || it->second.account != sender)
            return drop("no such link");
        Link& l = it->second;
        if (l.st == LinkState::Connected) {
            if (l.peer_nonce == nonce) l.last_rx = t;
            return;
        }
        l.peer_tag = src, l.peer_nonce = nonce;
        connected(l, ip, port, t);
    }

    // Map 8.10: move to a new direct address after 3 s of silence on the old one; follow the peer to the relay.
    void path(Link& l, uint32_t ip, uint16_t port, uint16_t relay_from, uint8_t type, uint64_t t) {
        if (ip == l.ip && port == l.port) {
            l.last_rx_path = t;
            return;
        }
        if (relay_from) {
            if (!dn::is_relay_addr(l.ip) && (type == kData || type == kAck) && table_->relay_usable()) {
                std::fprintf(stderr, "DNC link %08x: the peer moved to the relay, following (was %s)\n", l.tag,
                             addr_str(l.ip, l.port).c_str());
                l.ip = ip, l.port = port, l.last_rx_path = t;
                l.cwnd = kWinMin;
            }
            return;
        }
        if (dn::is_relay_addr(l.ip)) return;  // no move back from the relay
        if (t - l.last_rx_path > kPathSilenceMs) {
            std::fprintf(stderr, "DNC link %08x: path %s -> %s\n", l.tag, addr_str(l.ip, l.port).c_str(),
                         addr_str(ip, port).c_str());
            l.ip = ip, l.port = port, l.last_rx_path = t;
        }
    }

    void apply_ack(Link& l, uint32_t ack, uint32_t sack, uint64_t t) {
        uint32_t cum = 0;
        bool retx = false, once = false;
        uint64_t newest = 0;  // send time of the newest once-sent packet this ACK confirms
        auto confirm = [&](Pkt& p) {
            l.queued -= p.data.size();
            if (p.tries > 1) retx = true;
            else if (!once || p.sent > newest) newest = p.sent, once = true;
        };
        for (auto it = l.inflight.begin(); it != l.inflight.end() && seq_lt(it->first, ack);) {
            if (it->second.sacked) --l.sacked;
            else confirm(it->second);
            ++cum;
            it = l.inflight.erase(it);
        }
        for (uint32_t i = 0; sack && i < 32; ++i)
            if (sack & (1u << i)) {
                auto it = l.inflight.find(ack + 1 + i);
                if (it != l.inflight.end() && !it->second.sacked) {
                    confirm(it->second);
                    it->second.sacked = true;
                    ++l.sacked;
                }
            }
        if (once && !retx) sample(l, double(t - newest));
        l.cwnd = std::min(kWinMax, l.cwnd + cum);
        if (l.in_loss && !seq_lt(ack, l.recover)) l.in_loss = false;
        if (once) {  // fast retransmit
            double thr = l.sampled ? std::max(10.0, l.srtt / 4) : 50.0;
            for (auto& [s, p] : l.inflight)
                if (!p.sacked && double(p.sent) + thr < double(newest)) {
                    if (!resend(l, p, t)) return;
                    ++l.fast_resends;
                }
        }
        pump_send(l, t);
    }

    void on_data(Link& l, const uint8_t* b, size_t n, uint64_t t) {
        if (n < kDataHdr) return;
        uint32_t seq = get32(b + 12);
        apply_ack(l, get32(b + 16), get32(b + 20), t);
        if (l.st != LinkState::Connected) return;
        l.ack_due = true;
        if (seq_lt(seq, l.rx_next) || seq - l.rx_next >= kRxWindow) return;
        l.ooo.emplace(seq, std::make_pair(b[24], std::vector<uint8_t>(b + kDataHdr, b + n)));
        for (auto it = l.ooo.find(l.rx_next); it != l.ooo.end(); it = l.ooo.find(l.rx_next)) {
            auto& [fl, d] = it->second;
            if (fl & 1) l.assembling.clear();
            if (l.assembling.size() + d.size() > kMaxMessage) {
                send_close(l, kCloseProtocol);
                close_link(l, CloseReason::Error, "oversized message from the peer");
                return;
            }
            l.assembling.insert(l.assembling.end(), d.begin(), d.end());
            bool last = fl & 2;
            l.ooo.erase(it);
            ++l.rx_next;
            if (last) {
                deliver(l, std::move(l.assembling));
                l.assembling.clear();
            }
        }
    }

    void on_datagram(const uint8_t* b, size_t n, uint32_t ip, uint16_t port, uint16_t relay_from) {
        if (n < kHdr || b[0] != 'D' || b[1] != 'N' || b[2] != 1) return;
        uint8_t type = b[3];
        if (type == kHello || type == kHelloAck) return on_handshake(b, n, ip, port, relay_from);
        if (type == kPunch) return;
        auto it = links_.find(get32(b + 4));
        if (it == links_.end() || it->second.st != LinkState::Connected || it->second.peer_tag != get32(b + 8)) return;
        Link& l = it->second;
        if (relay_from) {
            dn::PeerInfo p;
            if (!table_->peer_by_member(relay_from, &p) || p.account != l.account) return;
        }
        uint64_t t = now_ms();
        path(l, ip, port, relay_from, type, t);
        // Catch-up: after a silence, packets already sent twice or more are due at once.
        if (t - l.last_rx >= std::max<uint64_t>(rto(l), 500))
            for (auto& [s, p] : l.inflight)
                if (!p.sacked && p.tries >= 2) p.due = true;
        l.last_rx = t;
        switch (type) {
        case kData: on_data(l, b, n, t); break;
        case kAck:
            if (n >= kAckLen) apply_ack(l, get32(b + 12), get32(b + 16), t);
            break;
        case kPing: {
            uint8_t a[kPingLen];
            hdr(a, kPong, l.peer_tag, l.tag);
            if (n >= kPingLen) std::memcpy(a + 12, b + 12, 4);
            else put32(a + 12, 0);
            if (relay_from) raw_send(ip, port, a, sizeof a);  // answered on the path the PING came from
            else raw_send(l.ip, l.port, a, sizeof a);
            break;
        }
        case kPong:
            if (n >= kPingLen) {
                uint32_t d = uint32_t(t) - get32(b + 12);
                if (d < 30000) sample(l, double(d));
            }
            break;
        case kClose: {
            uint8_t reason = n >= kCloseLen ? b[12] : uint8_t(kCloseUnspecified);
            static const char* const kWhy[] = {"closed by the peer (reason 0)", "closed by the peer (game)",
                                               "closed by the peer (socket closing)", "closed by the peer (protocol)"};
            close_link(l, reason == kCloseProtocol ? CloseReason::Error : CloseReason::PeerClosed,
                       reason < 4 ? kWhy[reason] : "closed by the peer");
            break;
        }
        default: break;  // COMMS (9) and unknown types: alive, otherwise ignored
        }
    }

    // ---- STUN (net/stun.h), as UdpCarrier: one server at a time, resend at 0/250/750/1750 ms ----
    static constexpr unsigned kStunPerServerMs = 3000;
    struct Stun {
        StunState st = StunState::Idle;
        bool resolved = false;
        std::vector<std::pair<uint32_t, uint16_t>> targets;
        std::vector<std::string> names;
        size_t idx = 0;
        stun::TxId tx;
        uint64_t server_start = 0, next = 0;
        unsigned gap = 250;
        uint32_t ip = 0;
        uint16_t port = 0;
    };
    void stun_tick(uint64_t t) {
        stun_take_names();
        if (stun_.st != StunState::Running || !stun_.resolved) return;
        if (stun_.server_start && t - stun_.server_start >= kStunPerServerMs) {
            std::fprintf(stderr, "STUN no answer from server %zu\n", stun_.idx);
            ++stun_.idx, stun_.server_start = 0;
        }
        if (stun_.idx >= stun_.targets.size()) {
            stun_.st = StunState::Failed;
            std::fprintf(stderr, "STUN failed (UDP port %u): no server answered\n", port_);
            return;
        }
        if (!stun_.server_start) stun_.server_start = stun_.next = t, stun_.gap = 250, stun_.tx = stun::new_txid();
        if (t < stun_.next) return;
        auto req = stun::encode_binding_request(stun_.tx);
        sockaddr_in a{};
        a.sin_family = AF_INET, a.sin_addr.s_addr = stun_.targets[stun_.idx].first,
        a.sin_port = stun_.targets[stun_.idx].second;
        sendto(sock_, reinterpret_cast<const char*>(req.data()), int(req.size()), 0, reinterpret_cast<sockaddr*>(&a),
               sizeof a);
        stun_.next = t + stun_.gap, stun_.gap *= 2;
    }
    void on_stun(const uint8_t* b, size_t n) {
        if (stun_.st != StunState::Running) return;
        uint32_t ip;
        uint16_t port;
        auto r = stun::decode_binding_response(b, n, stun_.tx, &ip, &port);
        if (r == stun::Parse::Ok) {
            stun_.st = StunState::Done, stun_.ip = ip, stun_.port = port;
            std::fprintf(stderr, "STUN UDP port %u is %s:%u in public (via %s)\n", port_, stun::ip_str(ip).c_str(),
                         ntohs(port), stun_.idx < stun_.names.size() ? stun_.names[stun_.idx].c_str() : "?");
        } else if (r == stun::Parse::Error) {
            ++stun_.idx, stun_.server_start = 0;
        }
    }

    void timers(uint64_t t) {
        stun_tick(t);
        for (auto& [id, r] : conns_) {
            if (r.closed || r.tag) continue;
            Resolve res = resolve(id, r, t);
            if (res == Resolve::Duplicate || (res == Resolve::Pending && t - r.start >= opt_.pending_timeout_ms)) {
                std::fprintf(stderr, "DNC conn %d: %s\n", id,
                             res == Resolve::Duplicate ? "the peer already has a connection"
                                                       : "the lobby never named this address, giving up");
                r.closed = true;
                emit(Event::Closed, id, res == Resolve::Duplicate ? CloseReason::Error : CloseReason::Timeout);
            }
        }
        for (auto& [tag, l] : links_) {
            if (l.st == LinkState::Connecting) {
                if (t - l.start >= opt_.connect_timeout_ms) {
                    close_link(l, CloseReason::Timeout, "no answer to HELLO");
                    continue;
                }
                if (t - l.last_hello >= (t - l.start < kFastHelloMs ? 100u : 250u)) send_hellos(l, t);
                continue;
            }
            if (l.st != LinkState::Connected) continue;
            if (t - l.last_rx >= opt_.idle_timeout_ms) {
                close_link(l, CloseReason::Timeout, "timed out (peer silent)");
                continue;
            }
            if (!l.inflight.empty()) {
                uint64_t r = rto(l);
                int b = t - l.last_rx < r ? 1 : 4;
                uint32_t lo = l.inflight.begin()->first;
                for (auto it = l.inflight.begin(); it != l.inflight.end() && it->first - lo < kTimerSpan; ++it) {
                    Pkt& p = it->second;
                    if (p.sacked) continue;
                    if (p.due || t - p.sent >= (r << std::min(p.tries - 1, b))) {
                        if (!resend(l, p, t)) break;
                        ++l.timer_resends;
                    }
                }
                if (l.st != LinkState::Connected) continue;
            }
            pump_send(l, t);
            if (l.ack_due) send_ack(l);
            if (t - l.last_ping >= kPingMs) send_ping(l, t);
        }
    }

    void run() {
        {
            std::lock_guard<std::mutex> lk(mu_);
            if (!force_relay_)  // punch every known peer when the socket is bound
                for (unsigned m = 1; m < 0x100; ++m) {
                    dn::PeerInfo p;
                    if (table_->peer_by_member(uint16_t(m), &p))
                        for (auto& c : p.candidates) send_punch(c.ip_be, c.port_be);
                }
        }
        std::vector<uint8_t> buf(65536);
        while (!stop_) {
            fd_set rs;
            FD_ZERO(&rs);
            FD_SET(sock_, &rs);
            timeval tv{0, 5000};
            int r = select(0, &rs, nullptr, nullptr, &tv);
            std::deque<std::pair<uint16_t, std::vector<uint8_t>>> relayed;
            {
                std::lock_guard<std::mutex> lk(inbox_->mu);
                relayed.swap(inbox_->q);
            }
            std::vector<Event> ev;
            {
                std::lock_guard<std::mutex> lk(mu_);
                if (r > 0) {
                    for (;;) {  // drain: socket is nonblocking
                        sockaddr_in from{};
                        int fl = sizeof from;
                        int n = recvfrom(sock_, reinterpret_cast<char*>(buf.data()), int(buf.size()), 0,
                                         reinterpret_cast<sockaddr*>(&from), &fl);
                        if (n < 0) break;
                        if (stun::looks_like_stun(buf.data(), size_t(n))) { on_stun(buf.data(), size_t(n)); continue; }
                        if (force_relay_) continue;  // test switch: a peer's direct HELLO must not win either
                        on_datagram(buf.data(), size_t(n), from.sin_addr.s_addr, from.sin_port, 0);
                    }
                }
                for (auto& [m, d] : relayed)
                    on_datagram(d.data(), d.size(), dn::relay_ip_be(), dn::relay_port_be(m), m);
                timers(now_ms());
                for (auto it = links_.begin(); it != links_.end();)
                    it = it->second.st == LinkState::Closed ? links_.erase(it) : std::next(it);
                ev.swap(events_);
            }
            for (auto& e : ev) {
                if (e.kind == Event::Connected) sink_->on_connected(e.id);
                else if (e.kind == Event::Message) sink_->on_message(e.id, e.data.data(), e.data.size());
                else sink_->on_closed(e.id, e.reason);
            }
        }
    }

    DnCarrierOptions opt_;
    CarrierSink* sink_;
    SOCKET sock_;
    dn::Table* table_;
    bool force_relay_;
    std::shared_ptr<Inbox> inbox_;
    uint16_t port_ = 0;
    std::mutex mu_;
    std::map<uint32_t, Link> links_;  // by own tag
    std::map<ConnId, ConnRec> conns_;
    std::vector<Event> events_;       // dispatched by the I/O thread at the end of its pass, in order
    ConnId next_id_ = 1;
    std::atomic<bool> stop_{false};
    std::thread thread_;
    struct Resolving {  // shared with the (detached) DNS thread
        std::mutex mu;
        bool done = false;
        std::vector<std::pair<uint32_t, uint16_t>> targets;
        std::vector<std::string> names;
    };
    std::shared_ptr<Resolving> resolving_;
    void stun_take_names() {  // I/O thread, mu_ held
        if (!resolving_ || stun_.resolved) return;
        std::lock_guard<std::mutex> lk(resolving_->mu);
        if (!resolving_->done) return;
        stun_.targets = std::move(resolving_->targets), stun_.names = std::move(resolving_->names);
        stun_.resolved = true;
        if (stun_.targets.empty()) stun_.st = StunState::Failed;
    }
    Stun stun_;
};

SOCKET bind_udp(uint16_t port) {
    SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s == INVALID_SOCKET) return s;
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons(port);
    a.sin_addr.s_addr = htonl(INADDR_ANY);
    if (bind(s, reinterpret_cast<sockaddr*>(&a), sizeof a) != 0) {
        closesocket(s);
        return INVALID_SOCKET;
    }
    return s;
}

}  // namespace

std::unique_ptr<Carrier> make_dn_carrier(const DnCarrierOptions& opt, CarrierSink* sink) {
    if (!wsa_init()) return nullptr;
    SOCKET s = bind_udp(opt.port);
    if (s == INVALID_SOCKET && opt.port) {
        std::fprintf(stderr, "DNC UDP port %u busy, using a system-chosen port\n", opt.port);
        s = bind_udp(0);
    }
    if (s == INVALID_SOCKET) return nullptr;
    u_long nb = 1;
    ioctlsocket(s, FIONBIO, &nb);
    BOOL no_reset = FALSE;  // ICMP port-unreachable must not break recvfrom (peer not up yet)
    DWORD ret = 0;
    WSAIoctl(s, _WSAIOW(IOC_VENDOR, 12) /*SIO_UDP_CONNRESET*/, &no_reset, sizeof no_reset, nullptr, 0, &ret, nullptr,
             nullptr);
    return std::make_unique<DnCarrier>(opt, sink, s);
}

}  // namespace dcp::net
