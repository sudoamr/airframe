#ifndef TEWAZA_LEGACY_LEGACY_SERVER_H_
#define TEWAZA_LEGACY_LEGACY_SERVER_H_

// TODO(split): the bridge until the server sits on public/tewaza.h alone.
// The server (//tewaza/server, server/service.h) is on tewaza.h, but still
// asks old code inside the lib for install generation, exit lookup and
// browser import (server/legacy_bridge.h), and for the lib's tab window.
// This target is the only code that sees both; it goes when those move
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
