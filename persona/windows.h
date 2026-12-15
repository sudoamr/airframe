// The Windows persona (airside_win_text, Linux, private experiment;
// README.md here): the machine a Linux Airside built with the flag tells
// pages it is. Chrome 159 on Windows 11 24H2, x64, an NVIDIA GeForce RTX
// 2060 (Turing, task 79: the generation a real reference was measured on;
// the RTX 3060 before), a 1920x1080 screen at 100% with the taskbar at the
// bottom.
//
// Constants only (no deps), so Blink, ui and //airside can all read them.
// Values measured on real Windows machines are marked so; the rest come from
// Chromium's Windows code paths.

#ifndef AIRSIDE_PERSONA_WINDOWS_H_
#define AIRSIDE_PERSONA_WINDOWS_H_

namespace airside::persona {

// The User-Agent's platform (embedder_support's GetUnifiedPlatform on
// Windows) and navigator.platform (Blink's NavigatorBase on Windows).
inline constexpr char kUserAgentPlatform[] = "Windows NT 10.0; Win64; x64";
inline constexpr char kNavigatorPlatform[] = "Win32";

// User-Agent client hints, as Chrome on Windows 11 24H2 sends them
// (measured: Sec-CH-UA-Platform-Version "19.0.0" is 24H2's Universal API
// contract version).
inline constexpr char kPlatform[] = "Windows";
inline constexpr char kPlatformVersion[] = "19.0.0";
inline constexpr char kArchitecture[] = "x86";
inline constexpr char kBitness[] = "64";

// Windows 11's taskbar at 100%: the screen's work area loses it at the
// bottom (measured: availHeight 1032 on a 1080 screen).
inline constexpr int kTaskbarHeight = 48;

// The system font Windows 11 reports for menus, status bars and small
// captions (NONCLIENTMETRICS at 100%: Segoe UI 9 pt), which CSS's `font:
// menu`, `status-bar` and `small-caption` resolve to (measured).
inline constexpr char kSystemFontFamily[] = "Segoe UI";
inline constexpr int kSystemFontPixels = 12;

// The CPU and memory of a typical RTX 2060 desktop (task 79): a 6-core,
// 12-thread CPU (Core i5-12400F or Ryzen 5 5600X class) and 16 GB, the
// most common pairing in Steam's hardware survey. navigator.hardwareConcurrency
// and deviceMemory (and the Device-Memory hint); Chrome rates 12 threads
// as the high CPU tier (cpu_performance.cc's GetTierFromCores).
inline constexpr int kCores = 12;
inline constexpr int kMemoryGb = 16;

}  // namespace airside::persona

#endif  // AIRSIDE_PERSONA_WINDOWS_H_
