#ifndef AIRSIDE_BROWSER_MEMORY_H_
#define AIRSIDE_BROWSER_MEMORY_H_

#include "base/values.h"

namespace airframe {

// Physical footprint by process type, in bytes (what Activity Monitor
// shows): {"browser", "renderer", "gpu", "other", "total"}. As doubles:
// base::Value has no int64, and doubles hold byte counts exactly up to 2^53.
base::DictValue MemoryFootprint();

}  // namespace airframe

#endif  // AIRSIDE_BROWSER_MEMORY_H_
