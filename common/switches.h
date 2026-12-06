#ifndef TEWAZA_COMMON_SWITCHES_H_
#define TEWAZA_COMMON_SWITCHES_H_

namespace tewaza::switches {

// A profile's renderers run as its install's machine configuration
// (browser/install.h): the logical processors and physical memory (MB)
// base::SysInfo reports in that process.
inline constexpr char kMachineCores[] = "tewaza-machine-cores";
inline constexpr char kMachineMemoryMb[] = "tewaza-machine-memory-mb";

}  // namespace tewaza::switches

#endif  // TEWAZA_COMMON_SWITCHES_H_
