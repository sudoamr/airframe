#ifndef TEWAZA_COMMON_VERSION_H_
#define TEWAZA_COMMON_VERSION_H_

namespace tewaza {

// Version of the tewaza engine and of the server API (docs/api.md).
inline constexpr char kVersion[] = TEWAZA_VERSION;
inline constexpr int kApiVersion = 0;

}  // namespace tewaza

#endif  // TEWAZA_COMMON_VERSION_H_
