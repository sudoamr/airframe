#include "airside/browser/system_permissions.h"

#include <utility>

#include "base/functional/callback.h"

namespace airframe {

// Linux asks nothing of the app (Chrome's system_permission_settings_default.cc).
bool CanPromptSystemPermission(ContentSettingsType type) {
  return false;
}

bool IsSystemPermissionDenied(ContentSettingsType type) {
  return false;
}

bool IsSystemPermissionAllowed(ContentSettingsType type) {
  return true;
}

void RefreshSystemMediaPermissions(base::OnceClosure done) {
  std::move(done).Run();
}

}  // namespace airframe
