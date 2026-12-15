// Shared state between the Matching2 lobby side (saulob dialect) and the 'DN' carrier.
// Fixed interface: matching2.cpp / lobby_client.cpp call the "lobby side" functions,
// dn_carrier.cpp calls the "carrier side" ones. Implemented in dn_peers.cpp. Thread-safe.
#pragma once
#include <cstddef>
#include <cstdint>
#include <functional>
#include <vector>

namespace net::dn {

struct Candidate {
    uint32_t ip_be;    // IPv4, network order
    uint16_t port_be;  // network order
};

// Pseudo endpoint for "reach this member through the lobby relay": 127.82.76.89, port = member id.
constexpr uint32_t kRelayIpHost = 0x7F524C59;
bool is_relay_addr(uint32_t ip_be);

// ---- lobby side ----
// Room key (16 raw bytes) from the create/join/resume reply, plus our own account on that server.
void set_room_secret(const uint8_t key[16], uint64_t self_account);
void clear_room_secret();  // leave / room end: also clears every peer
// From a 'peer' event: candidates in try order (public first; LAN first when the peer shares our public ip).
// May be called again with new candidates.
void set_peer_identity(uint16_t member_id, uint64_t account, const std::vector<Candidate>& candidates);
void clear_peer_identity(uint16_t member_id);  // 'peer.gone'

// Relay plumbing. The lobby side installs the sender (wraps nothing: gets a complete 'DR' frame).
using RelaySender = std::function<bool(const uint8_t* frame, size_t len)>;
void set_relay_sender(RelaySender fn);
void set_relay_capability(bool supported);  // hello reply: relay_supported && relay_max_payload >= 1200
void set_relay_paused(bool paused);         // true from lobby Lost until the resume reply
void relay_closed();                        // 'relay.closed' event: no relay for the rest of this room
void relay_receive(const uint8_t* frame, size_t len);  // a binary WebSocket frame from the lobby

// ---- carrier side ----
struct RoomSecret {
    bool valid = false;
    uint8_t key[16] = {};
    uint64_t self_account = 0;
};
RoomSecret room_secret();
struct PeerInfo {
    uint16_t member_id = 0;
    uint64_t account = 0;
    std::vector<Candidate> candidates;
};
bool peer_by_account(uint64_t account, PeerInfo* out);
bool peer_by_member(uint16_t member_id, PeerInfo* out);
// Map an address the game gave sceRudpInitiate back to a peer (candidate match or relay pseudo address).
bool peer_by_addr(uint32_t ip_be, uint16_t port_be, PeerInfo* out);
bool relay_usable();  // capability && !paused && !closed && secret valid
// Send one 'DN' datagram to member through the relay (builds the 'DR' frame, applies the 300 frames/s and
// 96 KiB/s budget). False = not sent.
bool relay_send(uint16_t member_id, const uint8_t* dn, size_t len);
// The carrier registers where relayed 'DN' datagrams go (called on the lobby thread).
using RelayDeliver = std::function<void(uint16_t from_member, const uint8_t* dn, size_t len)>;
void set_relay_deliver(RelayDeliver fn);

}  // namespace net::dn
