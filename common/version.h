#ifndef TEWAZA_COMMON_VERSION_H_
#define TEWAZA_COMMON_VERSION_H_

namespace tewaza {

// Version of the tewaza engine and of the server API (docs/api.md).
inline constexpr char kVersion[] = TEWAZA_VERSION;
inline constexpr int kApiVersion = 0;

// The Google Chrome stable release whose behaviour we match; pages see it as
// the browser's full version (client hints). Same milestone as the engine.
inline constexpr char kChromeStableVersion[] = "158.0.8127.108";

}  // namespace tewaza

#endif  // TEWAZA_COMMON_VERSION_H_
