#include "airside/browser/install.h"

#include "build/build_config.h"

#if BUILDFLAG(IS_MAC)
#include <CoreFoundation/CoreFoundation.h>
#include <sys/sysctl.h>

#include "base/apple/scoped_cftyperef.h"
#include "base/strings/sys_string_conversions.h"
#endif

#include <algorithm>
#include <memory>

#include "base/no_destructor.h"
#include "base/strings/string_number_conversions.h"
#include "base/strings/strcat.h"
#include "base/strings/string_util.h"
#include "base/system/sys_info.h"
#include "airside/browser/accept_languages.h"
#include "third_party/icu/source/common/unicode/locid.h"
#include "third_party/icu/source/i18n/unicode/timezone.h"
#include "ui/base/l10n/l10n_util.h"

namespace airframe {

namespace {

// The configurations Apple sold each Mac model in, per chip (CPU cores,
// unified memory GB), from Apple's tech specs. Keyed by hw.model, since a
// chip's configurations differ by model (the 16-inch MacBook Pro's M1 Pro
// only came with 10 cores, the 14-inch's also with 8). A model not listed
// here gets only this machine's own configuration: no guessing.
// navigator.hardwareConcurrency is the core count (all physical on Apple
// silicon); deviceMemory rounds the memory.
struct ModelChip {
  const char* model;  // hw.model
  const char* chip;   // machdep.cpu.brand_string
  std::vector<MachineConfiguration> configurations;
};

const std::vector<ModelChip>& Models() {
  static const base::NoDestructor<std::vector<ModelChip>> models({
      // MacBook Air (M1, 2020), MacBook Pro 13-inch (M1, 2020),
      // Mac mini (M1, 2020), iMac 24-inch (M1, 2021).
      {"MacBookAir10,1", "Apple M1", {{8, 8}, {8, 16}}},
      {"MacBookPro17,1", "Apple M1", {{8, 8}, {8, 16}}},
      {"Macmini9,1", "Apple M1", {{8, 8}, {8, 16}}},
      {"iMac21,1", "Apple M1", {{8, 8}, {8, 16}}},
      {"iMac21,2", "Apple M1", {{8, 8}, {8, 16}}},
      // MacBook Pro 14-inch (2021).
      {"MacBookPro18,3", "Apple M1 Pro", {{8, 16}, {8, 32}, {10, 16}, {10, 32}}},
      {"MacBookPro18,4", "Apple M1 Max", {{10, 32}, {10, 64}}},
      // MacBook Pro 16-inch (2021).
      {"MacBookPro18,1", "Apple M1 Pro", {{10, 16}, {10, 32}}},
      {"MacBookPro18,2", "Apple M1 Max", {{10, 32}, {10, 64}}},
      // Mac Studio (2022).
      {"Mac13,1", "Apple M1 Max", {{10, 32}, {10, 64}}},
      {"Mac13,2", "Apple M1 Ultra", {{20, 64}, {20, 128}}},
      // MacBook Air 13-inch (M2, 2022), MacBook Pro 13-inch (M2, 2022),
      // Mac mini (M2, 2023), MacBook Air 15-inch (M2, 2023).
      {"Mac14,2", "Apple M2", {{8, 8}, {8, 16}, {8, 24}}},
      {"Mac14,7", "Apple M2", {{8, 8}, {8, 16}, {8, 24}}},
      {"Mac14,3", "Apple M2", {{8, 8}, {8, 16}, {8, 24}}},
      {"Mac14,15", "Apple M2", {{8, 8}, {8, 16}, {8, 24}}},
  });
  return *models;
}

std::string SysctlString(const char* name) {
#if !BUILDFLAG(IS_MAC)
  return std::string();  // no Mac model table elsewhere
#else
  char value[256] = {};
  size_t size = sizeof(value) - 1;
  if (sysctlbyname(name, value, &size, nullptr, 0) != 0) {
    return std::string();
  }
  return std::string(value);  // zero-filled, so terminated
#endif
}


// This machine's region format, as renderers see it with no install's
// (NSLocale.currentLocale: AppleLocale).
std::string MachineRegion() {
#if BUILDFLAG(IS_MAC)
  base::apple::ScopedCFTypeRef<CFLocaleRef> locale(CFLocaleCopyCurrent());
  return base::SysCFStringRefToUTF8(CFLocaleGetIdentifier(locale.get()));
#else
  return std::string();  // no OS region format reaches pages here
#endif
}

std::string MachineTimeZone() {
  std::unique_ptr<icu::TimeZone> zone(icu::TimeZone::detectHostTimeZone());
  icu::UnicodeString id;
  std::string utf8;
  zone->getID(id).toUTF8String(utf8);
  return utf8;
}

bool IsTimeZone(const std::string& id) {
  std::unique_ptr<icu::TimeZone> zone(
      icu::TimeZone::createTimeZone(icu::UnicodeString::fromUTF8(id)));
  return zone && *zone != icu::TimeZone::getUnknown();
}

}  // namespace

// static
std::optional<Install> Install::FromDict(const base::DictValue& dict,
                                         std::string* error) {
  Install install;
  if (const std::string* tz = dict.FindString("timezone")) {
    if (!tz->empty() && !IsTimeZone(*tz)) {
      *error = "timezone: an IANA time zone, e.g. Europe/Berlin";
      return std::nullopt;
    }
    install.timezone = *tz;
  }
  if (const std::string* locale = dict.FindString("locale")) {
    if (!locale->empty() && !IsChromeLocale(*locale)) {
      *error = "locale: one of Chrome's UI locales, e.g. en-US, ja, de, pt-BR";
      return std::nullopt;
    }
    install.locale = *locale;
  }
  if (const std::string* appearance = dict.FindString("appearance")) {
    if (!appearance->empty() && *appearance != "light" && *appearance != "dark") {
      *error = "appearance: light or dark";
      return std::nullopt;
    }
    install.appearance = *appearance;
  }
  if (const std::string* region = dict.FindString("region")) {
    install.region = *region;
  }
  if (const std::string* languages = dict.FindString("languages")) {
    install.languages = *languages;
  }
  if (const base::DictValue* window = dict.FindDict("window")) {
    install.window = gfx::Rect(window->FindInt("x").value_or(0),
                               window->FindInt("y").value_or(0),
                               window->FindInt("width").value_or(0),
                               window->FindInt("height").value_or(0));
  }
  install.cores = dict.FindInt("cores").value_or(0);
  install.memory_gb = dict.FindInt("memory_gb").value_or(0);
  return install;
}

base::DictValue Install::ToDict() const {
  base::DictValue d;
  d.Set("timezone", timezone);
  d.Set("locale", locale);
  d.Set("languages", languages);
  d.Set("appearance", appearance.empty() ? "light" : appearance);
  d.Set("region", region);
  d.Set("cores", cores);
  d.Set("memory_gb", memory_gb);
  if (!window.IsEmpty()) {
    base::DictValue w;
    w.Set("x", window.x());
    w.Set("y", window.y());
    w.Set("width", window.width());
    w.Set("height", window.height());
    d.Set("window", std::move(w));
  } else {
    d.Set("window", base::Value());
  }
  return d;
}

base::DictValue Install::ToDictAsSeen() const {
  base::DictValue d = ToDict();
  d.Set("timezone", timezone.empty() ? MachineTimeZone() : timezone);
  d.Set("locale", Locale());
  d.Set("languages", AcceptLanguages());
  d.Set("region", region.empty() ? MachineRegion() : region);
  d.Set("cores", cores ? cores : base::SysInfo::NumberOfProcessors());
  d.Set("memory_gb",
        memory_gb ? memory_gb
                  : static_cast<int>(
                        base::SysInfo::AmountOfTotalPhysicalMemory().InGiB()));
  const gfx::Rect seen = window.IsEmpty() ? ChromeDefaultWindowBounds() : window;
  d.Set("window", base::DictValue()
                      .Set("x", seen.x())
                      .Set("y", seen.y())
                      .Set("width", seen.width())
                      .Set("height", seen.height()));
  return d;
}

std::string Install::Locale() const {
  return locale.empty() ? "en-US" : locale;
}

std::string Install::AcceptLanguages() const {
  if (!languages.empty()) {
    return languages;
  }
  const std::string ui = Locale();
  for (const auto& entry : kChromeAcceptLanguages) {
    if (ui == entry.locale) {
      return entry.accept_languages;
    }
  }
  return "en-US,en";
}

std::string Install::DefaultEncoding() const {
  const std::string ui = Locale();
  for (const auto& entry : kChromeAcceptLanguages) {
    if (ui == entry.locale) {
      return entry.default_encoding;
    }
  }
  return "windows-1252";
}

std::optional<float> Install::ApproximatedDeviceMemory() const {
  if (!memory_gb) {
    return std::nullopt;
  }
  // As blink::ApproximatedDeviceMemory: the nearer power of two (ties go
  // down), within [2, 32] GB on desktop.
  const int64_t mb = int64_t{memory_gb} * 1024;
  int64_t lower = 1;
  while (lower * 2 <= mb) {
    lower *= 2;
  }
  const int64_t upper = lower * 2;
  const float gb =
      static_cast<float>(mb - lower <= upper - mb ? lower : upper) / 1024.0f;
  return std::clamp(gb, 2.0f, 32.0f);
}

bool IsChromeLocale(std::string_view locale) {
  return std::ranges::any_of(kChromeAcceptLanguages, [&](const auto& entry) {
    return locale == entry.locale;
  });
}

std::string ChromeLocaleForCountry(std::string_view country) {
  UErrorCode status = U_ZERO_ERROR;
  icu::Locale likely("und", std::string(country).c_str());
  likely.addLikelySubtags(status);
  if (U_FAILURE(status) || !likely.getLanguage()[0]) {
    return "en-US";
  }
  // What Chrome would pick for a Mac set to that language and region.
  const std::string tag =
      base::StrCat({likely.getLanguage(), "-", base::ToUpperASCII(country)});
  std::optional<std::string> resolved = l10n_util::CheckAndResolveLocale(
      tag, l10n_util::CheckLocaleMode::kUseKnownLocalesList);
  if (resolved && IsChromeLocale(*resolved)) {
    return *resolved;
  }
  resolved = l10n_util::CheckAndResolveLocale(
      likely.getLanguage(), l10n_util::CheckLocaleMode::kUseKnownLocalesList);
  return resolved && IsChromeLocale(*resolved) ? *resolved : "en-US";
}

std::vector<MachineConfiguration> ChipConfigurations() {
  const std::string model = SysctlString("hw.model");
  const std::string chip = SysctlString("machdep.cpu.brand_string");
  for (const ModelChip& known : Models()) {
    if (model == known.model && chip == known.chip) {
      return known.configurations;
    }
  }
  return {};
}

gfx::Rect WindowForPage(const gfx::Rect& window,
                        const gfx::Size& page,
                        int top_inset) {
  const gfx::Rect work = WorkArea();
  gfx::Rect frame(window.origin(),
                  gfx::Size(std::max(1, page.width()),
                            std::max(1, page.height()) + top_inset));
  // macOS keeps a window no taller than the work area; wider is allowed
  // (Chrome 159's window, resized by AppleScript).
  if (!work.IsEmpty()) {
    frame.set_height(std::min(frame.height(), work.height()));
    frame.set_x(std::max(work.x(), std::min(frame.x(), work.right() -
                                                           frame.width())));
    frame.set_y(std::max(work.y(), std::min(frame.y(), work.bottom() -
                                                           frame.height())));
  }
  return frame;
}

std::string MacRegion(std::string_view locale, std::string_view country) {
  const std::string language(locale.substr(0, locale.find('-')));
  return base::StrCat({language, "_", base::ToUpperASCII(country)});
}

}  // namespace airframe
