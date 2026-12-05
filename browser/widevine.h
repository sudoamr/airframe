#ifndef TEWAZA_BROWSER_WIDEVINE_H_
#define TEWAZA_BROWSER_WIDEVINE_H_

namespace tewaza {

// Registers the Widevine CDM, as Chrome's component installer does on macOS.
// Uses the newest valid CDM folder found in: $TEWAZA_HOME/WidevineCdm, then
// other Chromium browsers' user data on this Mac. (TODO: download it from
// Google's component updater like Chrome, so it never depends on another app.)
// Browser process, during startup (does blocking file reads).
void RegisterWidevine();

}  // namespace tewaza

#endif  // TEWAZA_BROWSER_WIDEVINE_H_
