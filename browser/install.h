#ifndef TEWAZA_BROWSER_INSTALL_H_
#define TEWAZA_BROWSER_INSTALL_H_

#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "base/values.h"
#include "ui/gfx/geometry/rect.h"

namespace tewaza {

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
//
// Empty / 0 = this machine's own value.
struct Install {
  std::string timezone;
  std::string locale;
  std::string languages;
  int cores = 0;
  int memory_gb = 0;
  // The browser window: screenX/screenY, outerWidth/outerHeight. Empty =
  // where and how big Chrome opens a new window on this screen.
  gfx::Rect window;

  // From the API's {"timezone", "locale", "languages", "cores", "memory_gb",
  // "window"}; `error` says what's wrong when it returns nullopt. Values read
  // back from a profile's prefs aren't checked against this machine
  // (`check_machine` false): the screen or chip may have changed since.
  static std::optional<Install> FromDict(const base::DictValue& dict,
                                         std::string* error,
                                         bool check_machine = true);
  base::DictValue ToDict() const;

  // The languages pages see: `languages`, else Chrome's default for `locale`
  // (generated from IDS_ACCEPT_LANGUAGES), else en-US's.
  std::string AcceptLanguages() const;
  // Chrome's UI locale: `locale`, else en-US.
  std::string Locale() const;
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

// The CPU core / memory configurations this machine's chip was sold in
// (e.g. Apple M1 Pro: 8 or 10 cores, 16 or 32 GB); empty if unknown.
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
// A window size and place a person might have left their Chrome in.
gfx::Rect NewWindowBounds();

// A new install for a temporary profile: a random configuration of this
// machine's chip, and the time zone / locale given (empty: the machine's).
Install NewInstall(std::string timezone, std::string locale);

}  // namespace tewaza

#endif  // TEWAZA_BROWSER_INSTALL_H_
