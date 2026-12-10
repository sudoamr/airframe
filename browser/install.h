#ifndef AIRSIDE_BROWSER_INSTALL_H_
#define AIRSIDE_BROWSER_INSTALL_H_

#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "base/values.h"
#include "ui/gfx/geometry/rect.h"
#include "ui/gfx/geometry/size.h"

namespace airframe {

// What differs between real Chrome installs, as one profile's: the machine's
// time zone and language settings, and which configuration of this machine's
// chip it is. Pages see these consistently everywhere Chrome exposes them:
//
//   timezone   Intl, Date (the renderer's TimeZoneMonitor, per profile)
//   locale     Chrome's UI language: Intl's default locale (--lang)
//   languages  navigator.languages, Accept-Language (intl.accept_languages)
//   cores      navigator.hardwareConcurrency
//   memory_gb  navigator.deviceMemory, Sec-CH-Device-Memory, V8's heap limit
//              (base::SysInfo in the profile's renderers, Chromium patch 0005)
//   window     the tab windows' bounds (tab_window_mac.mm)
//   appearance prefers-color-scheme
//   region     the renderers' macOS region (NSLocale.currentLocale)
//
// What a page could read from this Mac that isn't a trait of the install
// is pinned to a stock Mac's value (stock_mac.mm); parity/install_inputs.py
// lists every such input Chromium has and checks each is accounted for.
//
// Empty / 0 = this machine's own value.
struct Install {
  std::string timezone;
  std::string locale;
  std::string languages;
  int cores = 0;
  int memory_gb = 0;
  // The Mac's appearance: "light" or "dark" (Chrome's default theme follows
  // it: prefers-color-scheme).
  std::string appearance;
  // The Mac's region format (AppleLocale), e.g. "ja_JP", "en_JP": what
  // Blink's date and time controls format with when it's the page's
  // language (LocaleMac). Empty = this Mac's.
  std::string region;
  // The browser window: screenX/screenY, outerWidth/outerHeight. Empty =
  // where and how big Chrome opens a new window on this screen.
  gfx::Rect window;

  // From the API's {"timezone", "locale", "languages", "cores", "memory_gb",
  // "window"}; `error` says what's wrong when it returns nullopt. Not
  // checked against this machine (the host makes installs that fit it:
  // public/airframe.h); a saved one's screen or chip may have changed since.
  static std::optional<Install> FromDict(const base::DictValue& dict,
                                         std::string* error);
  base::DictValue ToDict() const;
  // As ToDict, with every empty / 0 field filled in with what pages see then
  // (this machine's own value, Chrome's default).
  base::DictValue ToDictAsSeen() const;

  // The languages pages see: `languages`, else Chrome's default for `locale`
  // (generated from IDS_ACCEPT_LANGUAGES), else en-US's.
  std::string AcceptLanguages() const;
  // Chrome's UI locale: `locale`, else en-US.
  std::string Locale() const;
  // Chrome's default encoding for pages that don't declare one, for the
  // locale (IDS_DEFAULT_ENCODING).
  std::string DefaultEncoding() const;
  bool dark() const { return appearance == "dark"; }
  // navigator.deviceMemory for `memory_gb`, rounded as Blink does
  // (blink::ApproximatedDeviceMemory); nullopt for the machine's.
  std::optional<float> ApproximatedDeviceMemory() const;
};

// A Chrome UI locale (one Chrome ships strings for).
bool IsChromeLocale(std::string_view locale);

// The Chrome UI locale people in `country` (ISO 3166 alpha-2) most likely
// use: the country's likely language (ICU's likely subtags), with the
// country's variant where Chrome has one (pt-BR, en-GB, es-419, zh-TW).
std::string ChromeLocaleForCountry(std::string_view country);

// The CPU core / memory configurations this machine's model and chip were
// sold in (MacBookPro18,1 with Apple M1 Pro: 10 cores, 16 or 32 GB); empty
// if the model isn't known (then installs keep this machine's own).
struct MachineConfiguration {
  int cores;
  int memory_gb;
};
std::vector<MachineConfiguration> ChipConfigurations();

// The main screen's work area (menu bar and Dock excluded), and where Chrome
// opens a new window in it (Chrome's WindowSizer), in screen coordinates
// with the origin top-left, as pages see them (tab_window_mac.mm).
gfx::Rect WorkArea();
gfx::Rect ChromeDefaultWindowBounds();

// Chrome's window `window` resized so its page is `page` (DIP), with
// `top_inset` above the page, as a script resizing Chrome's window on a Mac
// makes it (AppleScript's `set bounds`; public/airframe.h,
// airframe_tab_set_page_size): any width, no taller than the work area,
// its top-left moved only as far as it takes to stay on the work area.
gfx::Rect WindowForPage(const gfx::Rect& window,
                        const gfx::Size& page,
                        int top_inset);

// The macOS region a person in `country` with Chrome in `locale` has:
// "ja" + "JP" -> "ja_JP", "en-US" + "JP" -> "en_JP".
std::string MacRegion(std::string_view locale, std::string_view country);

}  // namespace airframe

#endif  // AIRSIDE_BROWSER_INSTALL_H_
