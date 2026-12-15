// Launcher Server choice: launcher.ini migration and the URL / dialect given to the game (tools/common/lobby_server.h).
#include <cstdio>
#include <string>

#include "../tools/common/lobby_server.h"

using namespace dcp::lobby_server;

static int g_fail = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); ++g_fail; } } while (0)

int main() {
    // Migration (no `server` key in launcher.ini).
    CHECK(migrate("").server == Server::Shared);
    CHECK(migrate("   ").server == Server::Shared);
    CHECK(migrate(kOpenCrownUrl).server == Server::Shared);
    CHECK(migrate(" wss://opencrown-lobby.networkhandler.workers.dev ").server == Server::Shared);  // no slash
    CHECK(migrate("ws://127.0.0.1:8787").server == Server::Custom);
    CHECK(migrate("ws://127.0.0.1:8787").dialect == "opencrown");
    CHECK(migrate("wss://opencrown-lobby.networkhandler.workers.dev/x").server == Server::Custom);

    Server s = Server::Custom;
    CHECK(parse_server("shared", s) && s == Server::Shared);
    CHECK(parse_server("opencrown", s) && s == Server::OpenCrown);
    CHECK(parse_server("custom", s) && s == Server::Custom);
    CHECK(!parse_server("", s) && !parse_server("Shared", s));
    for (Server v : {Server::Shared, Server::OpenCrown, Server::Custom}) CHECK(parse_server(server_name(v), s) && s == v);
    CHECK(parse_dialect("saulob") == "saulob");
    CHECK(parse_dialect("x") == "opencrown" && parse_dialect("") == "opencrown");

    // Effective URL + dialect.
    Effective e = effective(Server::Shared, "ws://ignored", "opencrown");
    CHECK(e.url == kSharedUrl && e.dialect == "saulob");
    e = effective(Server::OpenCrown, "ws://ignored", "saulob");
    CHECK(e.url == kOpenCrownUrl && e.dialect == "opencrown");
    e = effective(Server::Custom, " ws://127.0.0.1:8787 ", "saulob");
    CHECK(e.url == "ws://127.0.0.1:8787" && e.dialect == "saulob");
    e = effective(Server::Custom, "ws://h", "bogus");
    CHECK(e.dialect == "opencrown");

    if (!g_fail) std::printf("lobby_server: all passed\n");
    return g_fail != 0;
}
