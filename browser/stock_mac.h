#ifndef AIRSIDE_BROWSER_STOCK_MAC_H_
#define AIRSIDE_BROWSER_STOCK_MAC_H_

#include <string>

namespace airframe {

// Settings of this Mac that Chromium reads and pages can see, pinned to a
// stock Mac's: what isn't a trait of an install (install.h) mustn't come
// from the person using this Mac. parity/install-inputs.txt lists every such
// input and how it's handled.

// The browser process's own macOS defaults (NSArgumentDomain, which wins
// over the person's global ones): the accent and highlight colors (CSS
// AccentColor, Highlight, form controls), scroll bars as on a MacBook used
// with its trackpad (overlay), the caret's blink. Call before NSApp exists.
void PinStockMacDefaults();

// The browser's appearance: Aqua, whatever this Mac's is. Each install
// chooses light or dark for its pages through its web preferences
// (browser_client.cc). Call once NSApp exists.
void PinStockAppearance();

// A renderer's macOS region and languages (AppleLocale, AppleLanguages):
// the install's, so NSLocale.currentLocale there is the install's Mac's
// (Blink's date and time controls, LocaleMac). Call before anything reads
// NSLocale.
void SetRendererMacRegion(const std::string& region);

// macOS shows an iPhone's Continuity Camera to Google Chrome only while the
// iPhone is wired or ready as a webcam (AVFoundation's WombatDeviceFilter,
// whose built-in list names com.google.Chrome); other apps always see it.
// Puts this app on that list (continuityCapture.filteredApps), so
// enumerateDevices() and devicechange list the cameras Chrome lists. Call
// before anything lists cameras: the browser (device monitor) and the video
// capture service.
void FilterContinuityCamerasAsForChrome();

}  // namespace airframe

#endif  // AIRSIDE_BROWSER_STOCK_MAC_H_
