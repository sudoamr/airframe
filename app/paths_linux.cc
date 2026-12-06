#include "tewaza/app/paths.h"

#include <memory>
#include <optional>
#include <string>

#include "base/base_paths.h"
#include "base/environment.h"
#include "base/files/file_path.h"
#include "base/nix/xdg_util.h"
#include "base/path_service.h"
#include "ui/base/ui_base_paths.h"

namespace tewaza {

// Our locale packs: <exe dir>/tewaza_locales (BUILD.gn).
void OverrideBundlePaths() {
  base::FilePath dir;
  base::PathService::Get(base::DIR_ASSETS, &dir);
  base::PathService::Override(ui::DIR_LOCALES, dir.Append("tewaza_locales"));
}

base::FilePath GetResourcesPakPath() {
  base::FilePath dir;
  base::PathService::Get(base::DIR_ASSETS, &dir);
  return dir.Append("tewaza.pak");
}

// $TEWAZA_HOME, else ~/.config/tewaza (Chrome's own is ~/.config/google-chrome).
base::FilePath GetHomeDir() {
  std::unique_ptr<base::Environment> env = base::Environment::Create();
  if (std::optional<std::string> home = env->GetVar("TEWAZA_HOME");
      home && !home->empty()) {
    return base::FilePath(*home);
  }
  return base::nix::GetXDGDirectory(env.get(), base::nix::kXdgConfigHomeEnvVar,
                                    base::nix::kDotConfigDir)
      .Append("tewaza");
}

}  // namespace tewaza
