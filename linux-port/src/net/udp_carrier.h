// UdpCarrier: reliable ordered messages over one UDP socket (own thin framing, no third-party lib).
// Wire format (all little endian), every datagram:
//   u16 magic 0x4344 'DC' | u8 version 1 | u8 type | u16 src Rudp port | u16 dst Rudp port | u32 sender session
//   SYN 1 / SYNACK 2: no payload (simultaneous open: each side sends SYN until it hears SYN or SYNACK)
//   DATA 3: u32 seq | u8 flags (bit0 = last fragment of a message) | payload (<= kFragment bytes)
//   ACK 4: u32 next expected seq | u32 bitmap (bit i = seq next+1+i received)
//   FIN 5, PING 6 (keepalive): no payload
//   SIDE 7: payload = one side datagram (Carrier::send_side), unreliable; older builds drop it
//   PROBE 8 / PROBEACK 9: u32 nonce (echoed). Direct path check of a link whose lobby and peer have the relay
//     (net/relay.h); never sent to an older build
// Paths: every datagram of a link goes over UDP ("direct") or, as the same bytes, through the lobby relay. A connect
// that hears nothing for relay_after_ms sends its SYNs through the relay too and the first answer picks the path; a
// connected direct link that goes quiet for failover_ms moves to the relay; a relayed link goes back to direct after
// kBackProbes answered probes in a row. $DCP_FORCE_RELAY=1: relay only (tests).
// Connections are keyed by (peer ip, peer UDP port, Rudp port; both ends use the same Rudp port). A session nonce per
// connect() detects a restarted peer (SYN with a new session while connected = reset).
#pragma once
#include <functional>
#include <memory>

#include "net/carrier.h"
#include "net/relay.h"

namespace dcp::net {

struct UdpCarrierOptions {
    uint16_t port = 0;                 // host order; 0 = any free port
    uintptr_t adopt_socket = ~uintptr_t(0);  // an already bound UDP socket fd to use instead (e.g. chosen by an ICE layer)
    int drop_every_n = 0;              // test only: drop every n-th outgoing datagram (deterministic loss)
    std::function<bool(size_t len)> drop;  // test only: return true to lose this outgoing datagram (I/O lock held)
    uint16_t claim_port = 0;           // test only: advertised port (host order) for SYN / SYNACK, not get_own_endpoint
    int stun_refresh_ms = -1;          // STUN keepalive period once the public endpoint is known; -1 = default, 0 = off
    relay::Port* relay = nullptr;      // the lobby relay to use; nullptr = relay::global()
    int force_relay = -1;              // -1 = $DCP_FORCE_RELAY; 1 = never use the direct path (tests)
    std::function<bool(size_t len, bool relay)> drop_path;  // test only: lose this outgoing datagram on that path
    std::function<void(double srtt)> on_rtt;  // test only: called after every RTT sample (I/O lock held)
    unsigned relay_after_ms = 2500;    // connect: SYNs through the relay too after this long without an answer
    unsigned failover_ms = 2500;       // connected: direct path quiet this long = move to the relay
    unsigned mute_ms = 4000;           // connected: only probes get through for this long = the same
    unsigned probe_ms = 1000;          // direct probe period
    unsigned back_hold_ms = 5000;      // shortest stay on the relay
    unsigned steady_ms = 180000;       // direct for this long: earlier moves to the relay no longer count
    unsigned connect_timeout_ms = 15000;
    unsigned idle_timeout_ms = 10000;  // no datagram from a connected peer for this long = Timeout
};

// Returns nullptr if the socket cannot be created/bound.
std::unique_ptr<Carrier> make_udp_carrier(const UdpCarrierOptions& opt, CarrierSink* sink);

}  // namespace dcp::net
