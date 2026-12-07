#ifndef TEWAZA_LEGACY_LEGACY_SERVER_H_
#define TEWAZA_LEGACY_LEGACY_SERVER_H_

// TODO(split): the bridge until the server sits on public/tewaza.h alone.
// The socket API is the server's (//tewaza/server), but today's Engine
// (browser/engine.h: sessions, profiles.json, the methods) still answers
// it from inside the lib. This target is the only code that sees both;
// it goes when the Engine does (docs/architecture.md). The host starts it
// from runtime.ready with this, and the app owns it.

#include "tewaza/public/tewaza.h"

#ifdef __cplusplus
extern "C" {
#endif

// Starts today's server (docs/api.md on <home>/server.sock). Once.
TEWAZA_API void tewaza_legacy_server_start(tewaza_app_t* app);

#ifdef __cplusplus
}  // extern "C"
#endif

#endif  // TEWAZA_LEGACY_LEGACY_SERVER_H_
