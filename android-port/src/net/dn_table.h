// The state behind net/dn_peers.h as an object. The free functions in dn_peers.h work on global_table(); a test can
// give a DnCarrier its own Table (DnCarrierOptions::table) so two carriers with different own accounts can run in one
// process. Nothing in the game uses a second Table.
#pragma once
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <map>
#include <mutex>
#include <vector>

#include "net/dn_peers.h"

namespace net::dn {

// Relay budget: what our client allows itself, under the server's 400/s, 128 KiB/s.
constexpr double kRelayFramesPerSec = 300, kRelayFramesBurst = 600;
constexpr double kRelayBytesPerSec = 96 * 1024, kRelayBytesBurst = 192 * 1024;
constexpr double kRelayReserveFrames = 60, kRelayReserveBytes = 8 * 1024;  // kept for non-DATA datagrams
constexpr size_t kRelayHeader = 16, kRelayMaxPayload = 1200;

class Table {
public:
    void set_room_secret(const uint8_t key[16], uint64_t self_account);
    void clear_room_secret();
    void set_peer_identity(uint16_t member_id, uint64_t account, const std::vector<Candidate>& candidates);
    void clear_peer_identity(uint16_t member_id);
    void set_relay_sender(RelaySender fn);
    void set_relay_capability(bool supported);
    void set_relay_paused(bool paused);
    void relay_closed();
    void relay_receive(const uint8_t* frame, size_t len);

    RoomSecret room_secret();
    bool peer_by_account(uint64_t account, PeerInfo* out);
    bool peer_by_member(uint16_t member_id, PeerInfo* out);
    bool peer_by_addr(uint32_t ip_be, uint16_t port_be, PeerInfo* out);
    bool relay_usable();
    bool relay_send(uint16_t member_id, const uint8_t* dn, size_t len);
    void set_relay_deliver(RelayDeliver fn);

private:
    bool usable_locked() const;
    void refill_locked();
    std::mutex mu_;
    RoomSecret secret_;
    std::map<uint16_t, PeerInfo> peers_;
    RelaySender sender_;
    RelayDeliver deliver_;
    bool capable_ = false, paused_ = false, closed_ = false;
    uint32_t frame_seq_ = 0;
    double frames_ = kRelayFramesBurst, bytes_ = kRelayBytesBurst;
    std::chrono::steady_clock::time_point refilled_ = std::chrono::steady_clock::now();
};

Table& global_table();

// Pseudo relay address of a member in the form the game sees it (network order).
uint32_t relay_ip_be();
uint16_t relay_port_be(uint16_t member_id);
uint16_t relay_member(uint16_t port_be);

}  // namespace net::dn
