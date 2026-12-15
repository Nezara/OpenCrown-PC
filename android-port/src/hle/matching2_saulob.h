// Matching2 on the shared DCP PC lobby ($DCP_LOBBY_DIALECT=saulob); same hooks as
// port/src/hle/matching2_saulob.h, for the Vita 1.09 shim. matching2.cpp keeps speaking our lobby protocol; these hooks
// translate at its two choke points (issue() and the lobby drain) and keep the 'DN' peer table (net/dn_peers.h) in step
// with the room. Every function is a no-op unless active(). Called with matching2's lock (g_mu) held, never from guest
// code.
#pragma once
#include <cstdint>
#include <string>

#include "net/json.h"
#include "net/lobby_client.h"

namespace hle::m2_saulob {

bool active();

// Our hello for the shared server, from np_identity() and the lobby URL's host.
dcp::net::Json hello_body();
// Once, before the first hello: relay frames in (binary frames -> dn::relay_receive) and out (dn relay sender).
void install_relay();

// issue(): our request -> theirs. local = answered here with local_err (set_user_info ok; bug_report refused).
struct Out {
    bool local = false;
    int32_t local_err = 0;
    std::string op;
    dcp::net::Json body;
};
Out translate(const std::string& our_op, const dcp::net::Json& our_body);

// Pump, before the existing handlers. Reply: body and err become ours (err recomputed with the op's context), plus the
// side effects (capabilities, room key, limit back-off, save-check line). first_hello: the session's first hello.
void on_reply(const std::string& our_op, bool first_hello, dcp::net::LobbyMessage& m);
// Event: false = drop it (also relay.closed, handled here).
bool on_event(dcp::net::LobbyMessage& m);
// A translated `signal` for a member of our room: peer identity + candidates to the 'DN' table, PUNCH to each LAN
// candidate (the public one is punched by matching2). our_public_ip: what the lobby sees / we reported.
void on_signal(const dcp::net::Json& sig, const std::string& our_public_ip);
void on_signal_dead(uint16_t member_id);
void on_lost();         // lobby link dropped: relay paused
void on_reconnected();  // hello + resume answered (or no seat to resume): relay resumes
// End of every pump: forget the room key once we are out of the room (leave, kick, seat lost, link down).
void sync_room(bool in_room);

// The pseudo relay endpoint for a member (127.82.76.89:member id), network order.
uint32_t relay_ip_be();
uint16_t relay_port_be(uint16_t member_id);

}  // namespace hle::m2_saulob
