#ifndef TEWAZA_BROWSER_EXTERNAL_PROTOCOL_PLATFORM_H_
#define TEWAZA_BROWSER_EXTERNAL_PROTOCOL_PLATFORM_H_

#include <string>

class GURL;

namespace tewaza {

// The OS's side of opening a link in another app (shell_integration and
// platform_util in Chrome).

// The app the OS would open `url`'s scheme with; empty if none.
std::u16string ApplicationNameForScheme(const GURL& url);
// Whether that app is this one (Chrome: IS_DEFAULT).
bool WeAreDefaultHandler(const GURL& url);
// Hands `url` to that app.
void OpenExternally(const GURL& url);

}  // namespace tewaza

#endif  // TEWAZA_BROWSER_EXTERNAL_PROTOCOL_PLATFORM_H_
