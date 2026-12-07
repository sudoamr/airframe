#ifndef TEWAZA_LEGACY_LEGACY_SERVER_H_
#define TEWAZA_LEGACY_LEGACY_SERVER_H_

// TODO(split): the bridge until the server sits on public/tewaza.h alone.
// The socket API is the server's (//tewaza/server), and so are sessions and
// profiles (server/sessions.h), but today's Engine (browser/engine.h: tabs,
// tools, shows, stats) still answers the rest from inside the lib. This
// target is the only code that sees both; it goes when the Engine does
// (docs/architecture.md).

#include "tewaza/public/tewaza.h"

#ifdef __cplusplus
extern "C" {
#endif

// Fills in the server's runtime callbacks (ready, will_quit, event) for the
// host to pass to tewaza_main: the server starts at ready (docs/api.md on
// <home>/server.sock), saves at will_quit and follows the lib's events.
// Only touches `runtime`, so the host can call it before tewaza_main.
TEWAZA_API void tewaza_legacy_server_runtime(tewaza_runtime_t* runtime);

#ifdef __cplusplus
}  // extern "C"
#endif

#endif  // TEWAZA_LEGACY_LEGACY_SERVER_H_
