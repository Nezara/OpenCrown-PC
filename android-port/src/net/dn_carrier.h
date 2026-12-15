// DnCarrier: the 'DN' P2P transport of the DCP PC port's online service,
// behind the same Carrier interface as UdpCarrier. Used when DCP_LOBBY_DIALECT=saulob (hle/net.cpp sceNetInit).
// One UDP socket; one link per peer account (a link is found through net/dn_peers.h: the lobby side fills in the room
// key and the peers' accounts and candidates); HMAC'd HELLO / HELLO_ACK; reliable DATA with cumulative ACK + SACK;
// the lobby relay ('DR' frames) when the direct path does not answer. send_side is not supported.
// Dev switches: DCP_DN_FORCE_RELAY=1 (never use direct candidates), DCP_NET_TRACE (handshake / path trace lines).
#pragma once
#include <functional>
#include <memory>

#include "net/carrier.h"

namespace net::dn {
class Table;
}

namespace dcp::net {

struct DnCarrierOptions {
    uint16_t port = 0;  // host order; 0 = any. A busy port falls back to a system-chosen one
    // test only: return true to lose this outgoing datagram (relay = it would go through the lobby relay)
    std::function<bool(const uint8_t* d, size_t len, bool relay)> drop;
    unsigned connect_timeout_ms = 15000;  // HELLO without an answer
    unsigned idle_timeout_ms = 10000;     // nothing accepted from a connected peer
    unsigned pending_timeout_ms = 20000;  // connect() to an address no peer has (yet)
    int force_relay = -1;                 // -1: $DCP_DN_FORCE_RELAY; 0 / 1
    ::net::dn::Table* table = nullptr;    // test only: own peer table instead of the global one (dn_table.h)
};

// Returns nullptr if no socket can be created/bound.
std::unique_ptr<Carrier> make_dn_carrier(const DnCarrierOptions& opt, CarrierSink* sink);

}  // namespace dcp::net
