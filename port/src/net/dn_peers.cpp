// Room secret, peer identities and the relay port shared by the saulob-dialect lobby side and the 'DN' carrier
// (dn_peers.h).
// Locking: one mutex per Table; the relay sender and the deliver callback are always called with it released.
#include "net/dn_table.h"

#include <algorithm>
#include <cstring>

#include "net/stun.h"

namespace net::dn {
namespace {

uint32_t be32_bytes(uint8_t a, uint8_t b, uint8_t c, uint8_t d) {
    const uint8_t x[4] = {a, b, c, d};
    uint32_t v;
    std::memcpy(&v, x, 4);
    return v;
}
void put_be16(uint8_t* p, uint16_t v) { p[0] = uint8_t(v >> 8), p[1] = uint8_t(v); }
void put_be32(uint8_t* p, uint32_t v) {
    p[0] = uint8_t(v >> 24), p[1] = uint8_t(v >> 16), p[2] = uint8_t(v >> 8), p[3] = uint8_t(v);
}
uint16_t get_be16(const uint8_t* p) { return uint16_t(p[0] << 8 | p[1]); }

}  // namespace

uint32_t relay_ip_be() {
    return be32_bytes(uint8_t(kRelayIpHost >> 24), uint8_t(kRelayIpHost >> 16), uint8_t(kRelayIpHost >> 8),
                      uint8_t(kRelayIpHost));
}
uint16_t relay_port_be(uint16_t member_id) {
    uint8_t b[2];
    put_be16(b, member_id);
    uint16_t v;
    std::memcpy(&v, b, 2);
    return v;
}
uint16_t relay_member(uint16_t port_be) {
    uint8_t b[2];
    std::memcpy(b, &port_be, 2);
    return get_be16(b);
}
bool is_relay_addr(uint32_t ip_be) { return ip_be == relay_ip_be(); }

// ---- Table ----

void Table::set_room_secret(const uint8_t key[16], uint64_t self_account) {
    std::lock_guard<std::mutex> lk(mu_);
    secret_.valid = true;
    std::memcpy(secret_.key, key, 16);
    secret_.self_account = self_account;
    closed_ = false;  // relay.closed lasts for one room (per lobby socket); a new key or a resumed socket starts clean
}
void Table::clear_room_secret() {
    std::lock_guard<std::mutex> lk(mu_);
    secret_ = RoomSecret{};
    peers_.clear();
    closed_ = false;
}
void Table::set_peer_identity(uint16_t member_id, uint64_t account, const std::vector<Candidate>& candidates) {
    std::lock_guard<std::mutex> lk(mu_);
    // An account sits in one seat at a time: a stale row for it under another member id goes.
    for (auto it = peers_.begin(); it != peers_.end();)
        it = it->second.account == account && it->first != member_id ? peers_.erase(it) : std::next(it);
    PeerInfo& p = peers_[member_id];
    p.member_id = member_id;
    p.account = account;
    p.candidates.clear();
    for (const Candidate& c : candidates)
        if (c.ip_be && c.port_be) p.candidates.push_back(c);
}
void Table::clear_peer_identity(uint16_t member_id) {
    std::lock_guard<std::mutex> lk(mu_);
    peers_.erase(member_id);
}
void Table::set_relay_sender(RelaySender fn) {
    std::lock_guard<std::mutex> lk(mu_);
    sender_ = std::move(fn);
}
void Table::set_relay_capability(bool supported) {
    std::lock_guard<std::mutex> lk(mu_);
    capable_ = supported;
}
void Table::set_relay_paused(bool paused) {
    std::lock_guard<std::mutex> lk(mu_);
    paused_ = paused;
}
void Table::relay_closed() {
    std::lock_guard<std::mutex> lk(mu_);
    closed_ = true;
}
void Table::set_relay_deliver(RelayDeliver fn) {
    std::lock_guard<std::mutex> lk(mu_);
    deliver_ = std::move(fn);
}

// Server -> client frame: 'DR' 1 1 | token | sender member | seq | length | one 'DN' datagram.
void Table::relay_receive(const uint8_t* f, size_t len) {
    if (len < kRelayHeader + 1 || f[0] != 'D' || f[1] != 'R' || f[2] != 1 || f[3] != 1) return;
    size_t n = get_be16(f + 14);
    if (n < 1 || n > kRelayMaxPayload || len != kRelayHeader + n) return;
    const uint8_t* dn = f + kRelayHeader;
    if (dcp::net::stun::looks_like_stun(dn, n)) return;
    uint16_t member = get_be16(f + 8);
    RelayDeliver fn;
    {
        std::lock_guard<std::mutex> lk(mu_);
        if (!secret_.valid || std::memcmp(f + 4, secret_.key, 4) != 0) return;
        if (!peers_.count(member)) return;
        fn = deliver_;
    }
    if (fn) fn(member, dn, n);
}

RoomSecret Table::room_secret() {
    std::lock_guard<std::mutex> lk(mu_);
    return secret_;
}
bool Table::peer_by_account(uint64_t account, PeerInfo* out) {
    std::lock_guard<std::mutex> lk(mu_);
    for (auto& [id, p] : peers_)
        if (p.account == account) {
            if (out) *out = p;
            return true;
        }
    return false;
}
bool Table::peer_by_member(uint16_t member_id, PeerInfo* out) {
    std::lock_guard<std::mutex> lk(mu_);
    auto it = peers_.find(member_id);
    if (it == peers_.end()) return false;
    if (out) *out = it->second;
    return true;
}
// Relay pseudo address -> that member. Otherwise the peer whose candidate list holds the address; an address that two
// peers share (same public ip:port) names nobody: matching2 gives the game the pseudo address in that case.
bool Table::peer_by_addr(uint32_t ip_be, uint16_t port_be, PeerInfo* out) {
    if (is_relay_addr(ip_be)) return peer_by_member(relay_member(port_be), out);
    std::lock_guard<std::mutex> lk(mu_);
    const PeerInfo* hit = nullptr;
    for (auto& [id, p] : peers_)
        for (const Candidate& c : p.candidates)
            if (c.ip_be == ip_be && c.port_be == port_be) {
                if (hit && hit != &p) return false;
                hit = &p;
            }
    if (!hit) return false;
    if (out) *out = *hit;
    return true;
}
bool Table::usable_locked() const { return capable_ && !paused_ && !closed_ && secret_.valid; }
bool Table::relay_usable() {
    std::lock_guard<std::mutex> lk(mu_);
    return usable_locked();
}
void Table::refill_locked() {
    auto now = std::chrono::steady_clock::now();
    double s = std::chrono::duration<double>(now - refilled_).count();
    refilled_ = now;
    frames_ = std::min(kRelayFramesBurst, frames_ + s * kRelayFramesPerSec);
    bytes_ = std::min(kRelayBytesBurst, bytes_ + s * kRelayBytesPerSec);
}

// Client -> server frame: member = destination. Budget counts whole frames (header + payload). DATA (type 3) must
// leave the reserve untouched so ACK / PING / HELLO / CLOSE still get through when DATA has used the rest.
bool Table::relay_send(uint16_t member_id, const uint8_t* dn, size_t len) {
    if (!dn || len < 1 || len > kRelayMaxPayload) return false;
    std::vector<uint8_t> frame(kRelayHeader + len);
    RelaySender fn;
    {
        std::lock_guard<std::mutex> lk(mu_);
        if (!usable_locked() || !sender_ || !peers_.count(member_id)) return false;
        refill_locked();
        bool data = len >= 4 && dn[0] == 'D' && dn[1] == 'N' && dn[3] == 3;
        double need_f = 1 + (data ? kRelayReserveFrames : 0), need_b = double(frame.size()) + (data ? kRelayReserveBytes : 0);
        if (frames_ < need_f || bytes_ < need_b) return false;
        frames_ -= 1;
        bytes_ -= double(frame.size());
        uint8_t* f = frame.data();
        f[0] = 'D', f[1] = 'R', f[2] = 1, f[3] = 1;
        std::memcpy(f + 4, secret_.key, 4);  // token: the first 4 key bytes, i.e. the key's first 8 hex chars, big endian
        put_be16(f + 8, member_id);
        put_be32(f + 10, ++frame_seq_);
        put_be16(f + 14, uint16_t(len));
        std::memcpy(f + kRelayHeader, dn, len);
        fn = sender_;
    }
    return fn(frame.data(), frame.size());
}

Table& global_table() {
    static Table t;
    return t;
}

// ---- dn_peers.h free functions: the global table ----
void set_room_secret(const uint8_t key[16], uint64_t self_account) { global_table().set_room_secret(key, self_account); }
void clear_room_secret() { global_table().clear_room_secret(); }
void set_peer_identity(uint16_t member_id, uint64_t account, const std::vector<Candidate>& candidates) {
    global_table().set_peer_identity(member_id, account, candidates);
}
void clear_peer_identity(uint16_t member_id) { global_table().clear_peer_identity(member_id); }
void set_relay_sender(RelaySender fn) { global_table().set_relay_sender(std::move(fn)); }
void set_relay_capability(bool supported) { global_table().set_relay_capability(supported); }
void set_relay_paused(bool paused) { global_table().set_relay_paused(paused); }
void relay_closed() { global_table().relay_closed(); }
void relay_receive(const uint8_t* frame, size_t len) { global_table().relay_receive(frame, len); }
RoomSecret room_secret() { return global_table().room_secret(); }
bool peer_by_account(uint64_t account, PeerInfo* out) { return global_table().peer_by_account(account, out); }
bool peer_by_member(uint16_t member_id, PeerInfo* out) { return global_table().peer_by_member(member_id, out); }
bool peer_by_addr(uint32_t ip_be, uint16_t port_be, PeerInfo* out) {
    return global_table().peer_by_addr(ip_be, port_be, out);
}
bool relay_usable() { return global_table().relay_usable(); }
bool relay_send(uint16_t member_id, const uint8_t* dn, size_t len) {
    return global_table().relay_send(member_id, dn, len);
}
void set_relay_deliver(RelayDeliver fn) { global_table().set_relay_deliver(std::move(fn)); }

}  // namespace net::dn
