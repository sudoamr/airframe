#include "airside/browser/external_protocol_platform.h"

#include "url/gurl.h"

namespace airframe {

// A server: no desktop apps to hand links to (shell_integration_linux.cc asks
// xdg-settings, which finds none here). Chrome then shows no prompt.
std::u16string ApplicationNameForScheme(const GURL& url) {
  return {};
}

bool WeAreDefaultHandler(const GURL& url) {
  return false;
}

void OpenExternally(const GURL& url) {}

}  // namespace airframe
