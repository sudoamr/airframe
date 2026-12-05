#ifndef TEWAZA_APP_PATHS_MAC_H_
#define TEWAZA_APP_PATHS_MAC_H_

#include "base/files/file_path.h"

namespace tewaza {

// Tells //base where the framework, the outer app and the helper live, and the
// bundle id to use. Call once, first thing, in every process.
void OverrideBundlePaths();

// <Framework>/Resources/tewaza.pak
base::FilePath GetResourcesPakPath();

// Where the server keeps its socket, server.json, logs and profiles:
// $TEWAZA_HOME, or ~/Library/Application Support/Tewaza.
base::FilePath GetHomeDir();

}  // namespace tewaza

#endif  // TEWAZA_APP_PATHS_MAC_H_
