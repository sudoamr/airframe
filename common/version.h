#ifndef AIRSIDE_COMMON_VERSION_H_
#define AIRSIDE_COMMON_VERSION_H_

#include "airside/airside_version.h"  // generated (BUILD.gn)

namespace airframe {

// Version of Airframe, which is Airside's (AIRSIDE_VERSION), and of the
// server API (docs/api.md).
inline constexpr char kVersion[] = AIRSIDE_VERSION;
inline constexpr int kBuild = AIRSIDE_BUILD;
inline constexpr int kApiVersion = 0;

}  // namespace airframe

#endif  // AIRSIDE_COMMON_VERSION_H_
