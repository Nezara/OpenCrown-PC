// See matching2_saulob.h.
#include "hle/matching2_saulob.h"

#include <winsock2.h>
#include <ws2tcpip.h>

#include <algorithm>
#include <cstdio>
#include <vector>

#include "common.h"
#include "net/dn_peers.h"
#include "net/rudp.h"
#include "net/saulob_dialect.h"

namespace dcp::hle::m2_saulob {

namespace {

using net::Json;
using net::LobbyClient;
using net::LobbyMessage;
namespace dn = ::net::dn;

bool g_room_armed = false;         // a room key is in the 'DN' table
bool g_clean_required = false;     // hello capabilities.clean_online_required
int g_limits = 0;                  // `limit` answers on this socket
constexpr int kLimitBurst = 10;    // after this many, hold non-urgent requests ...
constexpr int kLimitHoldMs = 5000; // ... this long (plan "Error mapping")

uint32_t ip_from(const std::string& s) {
    in_addr a{};
    if (s.empty() || inet_pton(AF_INET, s.c_str(), &a) != 1) return 0;
    return a.s_addr;
}

void arm_room(const Json& room) {
    std::vector<uint8_t> key;
    if (!net::hex_decode(room.get("key").as_string(), &key) || key.size() != 16) {
        std::fprintf(stderr, "MATCHING2 shared lobby: room %s has no usable key (P2P will not connect)\n",
                     room.get("room_id").as_string().c_str());
        return;
    }
    dn::set_room_secret(key.data(), np_identity().account_id);
    g_room_armed = true;
}

}  // namespace

bool active() { return net::lobby_dialect() == net::Dialect::Saulob; }

Json hello_body() {
    const NpIdentity& id = np_identity();
    net::saulob::HelloParams p;
    p.name = id.online_id;
    p.account = id.account_id;
    p.secret = id.secret;
    p.host = net::saulob::url_host(LobbyClient::instance().url());
    p.presence = true;
    p.relay = true;
    return net::saulob::hello_body(p);
}

void install_relay() {
    static bool done = false;
    if (done || !active()) return;
    done = true;
    LobbyClient::instance().set_binary_handler([](const uint8_t* p, size_t n) { dn::relay_receive(p, n); });
    dn::set_relay_sender([](const uint8_t* f, size_t n) { return LobbyClient::instance().send_binary(f, n); });
}

Out translate(const std::string& our_op, const Json& our_body) {
    net::saulob::Outbound o = net::saulob::to_theirs(our_op, our_body);
    Out r;
    r.local = o.local, r.local_err = o.local_err, r.op = o.op, r.body = std::move(o.body);
    if (r.local && r.local_err) std::fprintf(stderr, "MATCHING2 shared lobby: '%s' is not sent there\n", our_op.c_str());
    return r;
}

void on_reply(const std::string& our_op, bool first_hello, LobbyMessage& m) {
    const std::string code = m.body.get("code").as_string();
    if (m.err != LobbyClient::kErrLobbyDown) m.err = net::saulob::map_error(code, our_op);  // lost link keeps its code
    m.body = net::saulob::reply_to_ours(our_op, m.body);
    if (code == "limit") {
        int retry = int(m.body.get("retry_ms").as_int(0));
        if (++g_limits >= kLimitBurst || retry > 0) {
            int ms = retry > 0 ? std::min(std::max(retry, 100), 10000) : kLimitHoldMs;
            std::fprintf(stderr, "MATCHING2 shared lobby: %d 'limit' answer(s), holding requests %d ms\n", g_limits, ms);
            LobbyClient::instance().hold_traffic(ms);
            if (g_limits >= kLimitBurst) g_limits = 0;
        }
    }
    if (code.rfind("save_integrity", 0) == 0)
        std::fprintf(stderr, "MATCHING2 shared lobby: '%s' refused with %s - this server needs a save check that OpenCrown "
                     "cannot give yet (clean_online_required %s)\n", our_op.c_str(), code.c_str(),
                     g_clean_required ? "on" : "off");
    if (m.err) {
        if (our_op == "hello" && first_hello)  // a refused hello is final, no retry loop
            std::fprintf(stderr, "MATCHING2 shared lobby refused the sign-in (%s); staying offline\n", code.c_str());
        return;
    }
    if (our_op == "hello") {
        const Json& c = m.body.get("capabilities");
        bool relay = c.get("relay_supported").as_bool() && c.get("relay_max_payload").as_int() >= 1200;
        g_clean_required = c.get("clean_online_required").as_bool();
        dn::set_relay_capability(relay);
        std::fprintf(stderr, "MATCHING2 shared lobby: account %s, relay %s, clean_online_required %s\n",
                     m.body.get("account_id").as_string().c_str(), relay ? "yes" : "no", g_clean_required ? "yes" : "no");
    } else if (our_op == "create_room" || our_op == "join") {
        dn::clear_room_secret();  // a new room: no peer of the old one stays
        arm_room(m.body.get("room"));
    } else if (our_op == "resume") {
        arm_room(m.body.get("room"));  // same key; the peers stay
    }
}

bool on_event(LobbyMessage& m) {
    auto t = net::saulob::event_to_ours(m.ev, m.body);
    if (!t) return false;
    if (t->first == "relay_closed") {
        std::fprintf(stderr, "MATCHING2 shared lobby closed the relay for this room (%s)\n",
                     t->second.get("reason").as_string().c_str());
        dn::relay_closed();
        return false;
    }
    m.ev = t->first;
    m.body = std::move(t->second);
    return true;
}

void on_signal(const Json& sig, const std::string& our_public_ip) {
    if (!active()) return;
    const uint16_t id = uint16_t(sig.get("member_id").as_int());
    const uint64_t account = sig.get("account_id").as_u64();
    if (!account) return;
    std::vector<dn::Candidate> pub, lan;
    uint32_t ip = ip_from(sig.get("ip").as_string());
    uint16_t port = uint16_t(sig.get("port").as_int());
    if (ip && port) pub.push_back({ip, htons(port)});
    for (const Json& e : sig.get("lan").elems()) {
        uint32_t lip = ip_from(e.get("ip").as_string());
        uint16_t lport = uint16_t(e.get("port").as_int());
        if (lip && lport) lan.push_back({lip, htons(lport)});
    }
    // LAN first when the peer is behind our own public address, else public first.
    const bool same_nat = ip && ip == ip_from(our_public_ip);
    std::vector<dn::Candidate> c = same_nat ? lan : pub;
    for (const auto& x : same_nat ? pub : lan) c.push_back(x);
    dn::set_peer_identity(id, account, c);
    for (const auto& x : lan) net::rudp::punch(x.ip_be, x.port_be);  // the public one: matching2's own punch
    std::fprintf(stderr, "MATCHING2 shared lobby: member 0x%x is account %llu, %zu candidate(s)%s\n", id,
                 (unsigned long long)account, c.size(), ip ? "" : " (no IPv4: relay only)");
}

void on_signal_dead(uint16_t member_id) {
    if (active()) dn::clear_peer_identity(member_id);
}

void on_lost() {
    if (!active()) return;
    dn::set_relay_paused(true);
    g_limits = 0;
}

void on_reconnected() {
    if (active()) dn::set_relay_paused(false);
}

void sync_room(bool in_room) {
    if (in_room || !g_room_armed || !active()) return;
    dn::clear_room_secret();
    g_room_armed = false;
}

uint32_t relay_ip_be() { return htonl(dn::kRelayIpHost); }
uint16_t relay_port_be(uint16_t member_id) { return htons(member_id); }

}  // namespace dcp::hle::m2_saulob
