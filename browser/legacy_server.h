#ifndef TEWAZA_BROWSER_LEGACY_SERVER_H_
#define TEWAZA_BROWSER_LEGACY_SERVER_H_

// TODO(split): a bridge until the server leaves the lib. Today's server
// (engine.cc, server.cc: sessions, profiles.json, the socket API) still
// lives in the lib; it moves to its own binary on public/tewaza.h
// (docs/architecture.md). Until then the host starts it from runtime.ready
// with this, and the app owns it.

#include <memory>

#include "tewaza/public/tewaza.h"

#ifdef __cplusplus
extern "C" {
#endif

// Starts today's server (docs/api.md on <home>/server.sock). Once.
TEWAZA_API void tewaza_legacy_server_start(tewaza_app_t* app);

#ifdef __cplusplus
}  // extern "C"
#endif

namespace tewaza {

class Engine;
class Server;

struct LegacyServer {
  LegacyServer();
  ~LegacyServer();
  // Declared in this order so the server goes before the engine.
  std::unique_ptr<Engine> engine;
  std::unique_ptr<Server> server;
};

}  // namespace tewaza

#endif  // TEWAZA_BROWSER_LEGACY_SERVER_H_
