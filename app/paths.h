#ifndef TEWAZA_APP_PATHS_H_
#define TEWAZA_APP_PATHS_H_

#include "base/files/file_path.h"

namespace tewaza {

// Tells //base where the framework, the outer app and the helper live, and the
// bundle id to use. Call once, first thing, in every process.
void OverrideBundlePaths();

// <Framework>/Resources/tewaza.pak
base::FilePath GetResourcesPakPath();

// The lib's home (airframe_config_t.home): where the server keeps its socket,
// server.json, logs and profiles. The host's, else --tewaza-home (child
// processes), else $TEWAZA_HOME, else GetDefaultHomeDir().
base::FilePath GetHomeDir();

// ~/Library/Application Support/Tewaza (Mac), ~/.config/tewaza (Linux).
base::FilePath GetDefaultHomeDir();

// Where every process logs (airframe_config_t.log_file): the host's, else
// --tewaza-log-file (child processes), else <home>/server.log.
base::FilePath GetLogFile();

}  // namespace tewaza

#endif  // TEWAZA_APP_PATHS_H_
