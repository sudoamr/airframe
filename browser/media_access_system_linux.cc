#include "airside/browser/media_access_system.h"

#include <utility>

namespace airframe {

// Linux asks nothing of the app (as Chrome on Linux): the site's permission
// is the only one.
SystemMediaPermission CheckSystemMediaPermission(SystemMediaKind kind) {
  return SystemMediaPermission::kAllowed;
}

void RequestSystemMediaPermission(SystemMediaKind kind, base::OnceClosure done) {
  std::move(done).Run();
}

}  // namespace airframe
