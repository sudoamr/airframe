#ifndef AIRSIDE_CLI_RELAY_H_
#define AIRSIDE_CLI_RELAY_H_

// The relay (docs/sharing.md): `airside relay run|install|status|token`.
// It takes browsers' connections on ports 443 and 80 of a public machine and
// passes each one, still encrypted, to the Mac whose hostname it asked for,
// over the tunnel that Mac keeps open (relay/protocol.h).

#include <string>
#include <vector>

#include "airside/cli/json.h"

namespace airside::cli {

// Where the relay keeps relay.json (its tokens) and status.json:
// AIRSIDE_RELAY_HOME, else /var/lib/airside-relay for root, else
// ~/.config/airside-relay (Mac: ~/Library/Application Support/Airside
// Relay).
std::string RelayHome();

// relay.json: {"tokens": [{"id", "secret" (base64url), "hosts": [...],
// "name", "created"}]}. An empty Json object if it isn't there.
Json ReadRelayConfig();

struct RelayOptions {
  // Where to listen: "443" (every address), "1.2.3.4:443", "[::1]:443".
  std::vector<std::string> https = {"443"};
  std::vector<std::string> http = {"80"};
};

// Runs the relay until SIGTERM or SIGINT; the exit code.
int RunRelay(const RelayOptions& options);

}  // namespace airside::cli

#endif  // AIRSIDE_CLI_RELAY_H_
