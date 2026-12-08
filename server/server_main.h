#ifndef TEWAZA_SERVER_SERVER_MAIN_H_
#define TEWAZA_SERVER_SERVER_MAIN_H_

#include "tewaza/public/airframe.h"

#ifdef __cplusplus
extern "C" {
#endif

// Runs the tewaza server (docs/api.md, on <home>/server.sock) on the lib,
// in the browser process: the lib's airframe_main with the server's config
// (its home, the Safe Storage password it keeps) and runtime. Returns the
// exit code. The host's executable calls it; helper processes call
// airframe_main themselves. Exported from the image the lib is in, because
// the server is compiled into it (BUILD.gn).
AIRFRAME_API int tewaza_server_main(int argc, const char** argv);

#ifdef __cplusplus
}  // extern "C"
#endif

#endif  // TEWAZA_SERVER_SERVER_MAIN_H_
