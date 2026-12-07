#ifndef TEWAZA_BROWSER_WIDEVINE_H_
#define TEWAZA_BROWSER_WIDEVINE_H_

namespace tewaza {

// Registers the Widevine CDM (common/widevine_cdm.h), as Chrome's component
// installer does on macOS. Browser process, during startup (blocking reads).
// On Linux the content client registers it instead (content_client.cc).
void RegisterWidevine();

}  // namespace tewaza

#endif  // TEWAZA_BROWSER_WIDEVINE_H_
