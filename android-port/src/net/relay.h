// Lobby relay for 'DC' datagrams: UdpCarrier's fallback path when direct UDP does not get through (both ends behind
// NATs that hole punching cannot open). The datagrams ride the lobby WebSocket as binary messages; the lobby forwards
// them between two seats of one room and stores nothing.
// Frame, both directions (little endian):
//   'D' 'C' 'R' | u8 version 1 | records: u16 member id | u16 length | one carrier datagram
//   to the lobby: member = the destination seat; from the lobby: member = the sending seat (set by the lobby).
// Used only when the lobby's hello reply carried "relay" (we asked with "relay": 1 in hello) and the peer's signal
// did too; an older lobby or peer never sees a frame. Outgoing datagrams are gathered for the lobby's "batch_ms"
// (each WebSocket message is billed by the host), and held to its byte budget.
#pragma once
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <mutex>
#include <vector>

namespace dcp::net::relay {

constexpr int kVersion = 1;
constexpr size_t kFrameHeader = 4, kRecordHeader = 4;
constexpr size_t kMaxDatagram = 1400;

struct ServerCaps {
    bool on = false;
    int batch_ms = 33;            // gather datagrams this long per WebSocket message
    int bytes_per_s = 131072;     // the lobby's budget per connection (frame bytes)
    int max_frame = 16384;        // largest binary message the lobby takes
};

struct Stats {
    uint64_t frames_out = 0, datagrams_out = 0, bytes_out = 0, dropped_out = 0;  // dropped: budget / lobby queue full
    uint64_t frames_in = 0, datagrams_in = 0, bytes_in = 0;
};

class Port {
public:
    // ---- lobby side ----
    using Sender = std::function<bool(const uint8_t* frame, size_t len)>;  // one binary WebSocket message; false = lost
    void set_sender(Sender fn);
    void set_server(const ServerCaps& c);          // hello reply; on = false when it has no "relay"
    void set_paused(bool paused);                  // lobby link lost .. hello / resume answered again
    void set_peer(uint16_t member, bool capable);  // signal: that member's build relays
    void clear_peer(uint16_t member);
    void clear_peers();
    void receive(const uint8_t* frame, size_t len);  // a binary message from the lobby
    // ---- carrier side ----
    bool usable(uint16_t member);
    const char* why_not(uint16_t member);  // for the log when !usable
    // Queues one datagram for `member`; it leaves with the next batch. False = dropped (not usable, over budget).
    bool send(uint16_t member, const uint8_t* d, size_t n);
    void tick(bool now = false);  // sends a due batch (now: whatever waits); carriers call it from their I/O loop
    using Deliver = std::function<void(uint16_t from_member, const uint8_t* d, size_t n)>;  // on the lobby thread
    int add_deliver(Deliver fn);
    void remove_deliver(int id);
    Stats stats();
    ServerCaps server();

private:
    void flush_locked(std::vector<uint8_t>* out);
    std::mutex mu_;
    Sender sender_;
    ServerCaps caps_;
    bool paused_ = false;
    std::map<uint16_t, bool> peers_;
    std::map<int, Deliver> deliver_;
    int next_deliver_ = 1;
    std::vector<uint8_t> pending_;  // frame being gathered (header + records)
    int64_t last_flush_ms_ = 0, bucket_ms_ = 0;
    double budget_ = 0;             // bytes we may still send (token bucket)
    Stats stats_;
};

Port& global();  // the game's port (matching2 feeds it, carriers use it by default)
bool forced();   // $DCP_FORCE_RELAY=1: carriers use only the relay (tests)

// Frame helpers (also for the mock lobby and tests). parse: false = malformed; each record -> fn(member, data, len).
void begin_frame(std::vector<uint8_t>* f);
void add_record(std::vector<uint8_t>* f, uint16_t member, const uint8_t* d, size_t n);
bool parse_frame(const uint8_t* f, size_t len, const std::function<void(uint16_t, const uint8_t*, size_t)>& fn);

}  // namespace dcp::net::relay
