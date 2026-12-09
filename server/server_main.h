#ifndef AIRSIDE_SERVER_SERVER_MAIN_H_
#define AIRSIDE_SERVER_SERVER_MAIN_H_

#include "airside/public/airframe.h"

#ifdef __cplusplus
extern "C" {
#endif

// Runs the airside server (docs/api.md, on <home>/server.sock) on the lib,
// in the browser process: the lib's airframe_main with the server's config
// (its home, the Safe Storage password it keeps) and runtime. Returns the
// exit code. The host's executable calls it; helper processes call
// airframe_main themselves. Exported from the image the lib is in, because
// the server is compiled into it (BUILD.gn).
AIRFRAME_API int airside_server_main(int argc, const char** argv);

#ifdef __cplusplus
}  // extern "C"

namespace airside::server {

// server.restart: once the lib has quit (tabs saved), the server starts
// again: on a Mac `airside server start --after=<pid>` brings it back
// through LaunchServices once this process is gone; on Linux this process
// execs itself.
void RequestRestart();

}  // namespace airside::server
#endif

#endif  // AIRSIDE_SERVER_SERVER_MAIN_H_
