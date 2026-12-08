#ifndef AIRSIDE_COMMON_SWITCHES_H_
#define AIRSIDE_COMMON_SWITCHES_H_

namespace airframe::switches {

// A profile's renderers run as its install's machine configuration
// (browser/install.h): the logical processors and physical memory (MB)
// base::SysInfo reports in that process.
inline constexpr char kMachineCores[] = "airframe-machine-cores";
inline constexpr char kMachineMemoryMb[] = "airframe-machine-memory-mb";
// A profile's renderers' macOS region (AppleLocale), e.g. "ja_JP".
inline constexpr char kMacRegion[] = "airframe-mac-region";

// The home and log file the host gave the browser (airframe_config_t),
// passed on to child processes, which get no config of their own.
inline constexpr char kHome[] = "airframe-home";
inline constexpr char kLogFile[] = "airframe-log-file";

// Renderers let the browser capture main frames' draw commands as .skp
// files (tab.capture_skp, renderer/skp_capture_agent.h). Debug only:
// passed when the browser runs with AIRSIDE_SKP_CAPTURE=1. (Live Skia
// streams don't need it.)
inline constexpr char kSkpCapture[] = "airframe-skp-capture";

}  // namespace airframe::switches

#endif  // AIRSIDE_COMMON_SWITCHES_H_
