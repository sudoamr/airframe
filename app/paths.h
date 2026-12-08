#ifndef AIRSIDE_APP_PATHS_H_
#define AIRSIDE_APP_PATHS_H_

#include "base/files/file_path.h"

namespace airframe {

// Tells //base where the framework, the outer app and the helper live, and the
// bundle id to use. Call once, first thing, in every process.
void OverrideBundlePaths();

// <Framework>/Resources/airframe.pak
base::FilePath GetResourcesPakPath();

// The lib's home (airframe_config_t.home): where the server keeps its socket,
// server.json, logs and profiles. The host's, else --airframe-home (child
// processes), else $AIRSIDE_HOME, else GetDefaultHomeDir().
base::FilePath GetHomeDir();

// ~/Library/Application Support/Airside (Mac), ~/.config/airside (Linux).
base::FilePath GetDefaultHomeDir();

// Where every process logs (airframe_config_t.log_file): the host's, else
// --airframe-log-file (child processes), else <home>/server.log.
base::FilePath GetLogFile();

}  // namespace airframe

#endif  // AIRSIDE_APP_PATHS_H_
