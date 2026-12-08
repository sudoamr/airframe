#include "airside/browser/clipboard.h"

namespace airframe {

// Chrome's clipboard on a Linux server without a display is its own
// in-memory one already (ClipboardNonBacked): nothing to set up.
void InstallClipboard() {}
void ShutdownClipboard() {}

}  // namespace airframe
