// The Mac persona (airside_persona = "mac", Linux, private experiment, task
// 75; README.md here): the machine a Linux Airside built with it tells pages
// it is. Chrome 159 on macOS 27.2.1, a 16" MacBook Pro with an Apple M1 Pro
// (10 cores, 32 GB), its built-in Retina screen at the default scale
// (1728x1117 points at 2x), the menu bar at the top and the Dock hidden.
//
// Every value was measured with Chrome 159 on that Mac (persona
// notes/results/75/ref). The same names as windows.h; platform.h picks one.
// Constants only (no deps), so Blink, ui and //airside can all read them.

#ifndef AIRSIDE_PERSONA_MAC_H_
#define AIRSIDE_PERSONA_MAC_H_

namespace airside::persona {

// The User-Agent's platform (frozen on every Mac, Intel or Apple Silicon)
// and navigator.platform.
inline constexpr char kUserAgentPlatform[] = "Macintosh; Intel Mac OS X 10_15_7";
inline constexpr char kNavigatorPlatform[] = "MacIntel";

// User-Agent client hints: the real macOS version and the arm CPU.
inline constexpr char kPlatform[] = "macOS";
inline constexpr char kPlatformVersion[] = "27.2.1";
inline constexpr char kArchitecture[] = "arm";
inline constexpr char kBitness[] = "64";

// The screen in CSS px (the built-in display at "default for display"), its
// scale and colour depth (30: the 10-bit panel). The work area loses the
// menu bar at the top (33 px with the camera notch); the Dock is hidden.
inline constexpr int kScreenWidth = 1728;
inline constexpr int kScreenHeight = 1117;
inline constexpr float kScreenScale = 2.0f;
inline constexpr int kScreenColorDepth = 30;
inline constexpr int kMenuBarHeight = 33;
// The XDR panel's EDR headroom (NSScreen's maximum potential extended
// dynamic range value).
inline constexpr float kScreenHdrHeadroom = 16.0f;

// Chrome's window: not maximized; the page below 87 px of tabs and toolbar
// (the window has no borders on macOS).
inline constexpr int kWindowToolbarHeight = 87;

// navigator.hardwareConcurrency and deviceMemory.
inline constexpr int kCores = 10;
inline constexpr int kMemoryGb = 32;

// CSS system fonts: Chrome on macOS uses Blink's default provider, so
// `font: menu` and the rest are Arial at the default size; nothing to
// change from Linux there. system-ui is the system font, SF Pro: SFNS.ttf,
// whose family is "System Font".
inline constexpr char kSystemFontFamily[] = "System Font";

// Audio: persona_audio_manager.h.

}  // namespace airside::persona

#endif  // AIRSIDE_PERSONA_MAC_H_
