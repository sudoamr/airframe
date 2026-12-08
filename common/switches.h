#ifndef TEWAZA_COMMON_SWITCHES_H_
#define TEWAZA_COMMON_SWITCHES_H_

namespace tewaza::switches {

// A profile's renderers run as its install's machine configuration
// (browser/install.h): the logical processors and physical memory (MB)
// base::SysInfo reports in that process.
inline constexpr char kMachineCores[] = "tewaza-machine-cores";
inline constexpr char kMachineMemoryMb[] = "tewaza-machine-memory-mb";
// A profile's renderers' macOS region (AppleLocale), e.g. "ja_JP".
inline constexpr char kMacRegion[] = "tewaza-mac-region";

// The home and log file the host gave the browser (airframe_config_t),
// passed on to child processes, which get no config of their own.
inline constexpr char kHome[] = "tewaza-home";
inline constexpr char kLogFile[] = "tewaza-log-file";

// Renderers let the browser capture main frames' draw commands as .skp
// files (tab.capture_skp, renderer/skp_capture_agent.h). Debug only:
// passed when the browser runs with TEWAZA_SKP_CAPTURE=1. (Live Skia
// streams don't need it.)
inline constexpr char kSkpCapture[] = "tewaza-skp-capture";

}  // namespace tewaza::switches

#endif  // TEWAZA_COMMON_SWITCHES_H_
