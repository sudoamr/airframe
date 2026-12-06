#include "tewaza/browser/install.h"

#include <sys/sysctl.h>

#include <algorithm>
#include <memory>

#include "base/no_destructor.h"
#include "base/rand_util.h"
#include "base/strings/string_number_conversions.h"
#include "base/strings/strcat.h"
#include "base/strings/string_util.h"
#include "tewaza/browser/accept_languages.h"
#include "third_party/icu/source/common/unicode/locid.h"
#include "third_party/icu/source/i18n/unicode/timezone.h"
#include "ui/base/l10n/l10n_util.h"

namespace tewaza {

namespace {

// The configurations Apple sold each chip in (CPU cores, unified memory GB),
// from Apple's tech specs. navigator.hardwareConcurrency is the core count
// (all cores are physical on Apple silicon); deviceMemory rounds the memory.
struct Chip {
  const char* name;  // as machdep.cpu.brand_string says it
  std::vector<MachineConfiguration> configurations;
};

const std::vector<Chip>& Chips() {
  static const base::NoDestructor<std::vector<Chip>> chips({
      {"Apple M1", {{8, 8}, {8, 16}}},
      {"Apple M1 Pro", {{8, 16}, {10, 16}, {10, 32}}},
      {"Apple M1 Max", {{10, 32}, {10, 64}}},
      {"Apple M1 Ultra", {{20, 64}, {20, 128}}},
      {"Apple M2", {{8, 8}, {8, 16}, {8, 24}}},
      {"Apple M2 Pro", {{10, 16}, {12, 16}, {12, 32}}},
      {"Apple M2 Max", {{12, 32}, {12, 64}, {12, 96}}},
      {"Apple M2 Ultra", {{24, 64}, {24, 128}, {24, 192}}},
      {"Apple M3", {{8, 8}, {8, 16}, {8, 24}}},
      {"Apple M3 Pro", {{11, 18}, {12, 18}, {12, 36}}},
      {"Apple M3 Max", {{14, 36}, {16, 48}, {16, 64}, {16, 128}}},
      {"Apple M4", {{10, 16}, {10, 24}, {10, 32}}},
      {"Apple M4 Pro", {{12, 24}, {14, 24}, {14, 48}, {14, 64}}},
      {"Apple M4 Max", {{14, 36}, {16, 48}, {16, 64}, {16, 128}}},
  });
  return *chips;
}

std::string ChipName() {
  char name[256] = {};
  size_t size = sizeof(name) - 1;
  if (sysctlbyname("machdep.cpu.brand_string", name, &size, nullptr, 0) != 0) {
    return std::string();
  }
  return std::string(name);  // zero-filled, so terminated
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
  if (const std::string* languages = dict.FindString("languages")) {
    install.languages = *languages;
  }
  const int cores = dict.FindInt("cores").value_or(0);
  const int memory = dict.FindInt("memory_gb").value_or(0);
  if (cores || memory) {
    const std::vector<MachineConfiguration> sold = ChipConfigurations();
    const bool known = std::ranges::any_of(sold, [&](const auto& c) {
      return (!cores || c.cores == cores) && (!memory || c.memory_gb == memory);
    });
    if (!known) {
      std::string list;
      for (const auto& c : sold) {
        base::StrAppend(&list, {list.empty() ? "" : ", ",
                                base::NumberToString(c.cores), " cores/",
                                base::NumberToString(c.memory_gb), " GB"});
      }
      *error = "cores/memory_gb: a configuration this machine's chip was sold "
               "in: " + (list.empty() ? std::string("unknown chip") : list);
      return std::nullopt;
    }
    install.cores = cores;
    install.memory_gb = memory;
  }
  return install;
}

base::DictValue Install::ToDict() const {
  base::DictValue d;
  d.Set("timezone", timezone);
  d.Set("locale", locale);
  d.Set("languages", languages);
  d.Set("cores", cores);
  d.Set("memory_gb", memory_gb);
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
  const std::string chip = ChipName();
  for (const Chip& known : Chips()) {
    if (chip == known.name) {
      return known.configurations;
    }
  }
  return {};
}

Install NewInstall(std::string timezone, std::string locale) {
  Install install;
  install.timezone = std::move(timezone);
  install.locale = std::move(locale);
  const std::vector<MachineConfiguration> sold = ChipConfigurations();
  if (!sold.empty()) {
    const MachineConfiguration& pick =
        sold[base::RandGenerator(sold.size())];
    install.cores = pick.cores;
    install.memory_gb = pick.memory_gb;
  }
  return install;
}

}  // namespace tewaza
