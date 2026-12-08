#ifndef AIRSIDE_COMMON_VERSION_H_
#define AIRSIDE_COMMON_VERSION_H_

namespace airframe {

// Version of Airframe and of the server API (docs/api.md).
inline constexpr char kVersion[] = AIRFRAME_VERSION;
inline constexpr int kApiVersion = 0;

}  // namespace airframe

#endif  // AIRSIDE_COMMON_VERSION_H_
