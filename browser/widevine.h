#ifndef AIRSIDE_BROWSER_WIDEVINE_H_
#define AIRSIDE_BROWSER_WIDEVINE_H_

namespace airframe {

// Registers the Widevine CDM (common/widevine_cdm.h), as Chrome's component
// installer does on macOS. Browser process, during startup (blocking reads).
// On Linux the content client registers it instead (content_client.cc).
void RegisterWidevine();

}  // namespace airframe

#endif  // AIRSIDE_BROWSER_WIDEVINE_H_
