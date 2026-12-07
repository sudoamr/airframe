#ifndef TEWAZA_BROWSER_MEMORY_H_
#define TEWAZA_BROWSER_MEMORY_H_

#include "base/values.h"

namespace tewaza {

// Physical footprint by process type, in bytes (what Activity Monitor
// shows): {"browser", "renderer", "gpu", "other", "total"}. As doubles:
// base::Value has no int64, and doubles hold byte counts exactly up to 2^53.
base::DictValue MemoryFootprint();

}  // namespace tewaza

#endif  // TEWAZA_BROWSER_MEMORY_H_
