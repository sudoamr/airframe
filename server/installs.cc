#include "airside/server/installs.h"

#include <algorithm>
#include <memory>
#include <vector>

#include "base/rand_util.h"
#include "base/strings/strcat.h"
#include "base/strings/string_number_conversions.h"
#include "base/strings/stringprintf.h"
#include "airside/server/lib_json.h"
#include "third_party/icu/source/i18n/unicode/timezone.h"

namespace airside::server {

namespace {

struct Configuration {
  int cores;
  int memory_gb;
};

// The configurations this machine's model and chip were sold in; empty if
// the lib doesn't know the model (then installs keep this machine's own).
std::vector<Configuration> SoldConfigurations(airframe_app_t* app) {
  std::vector<Configuration> sold;
  std::optional<base::Value> list =
      TakeJson(airframe_machine_configurations(app));
  if (!list || !list->is_list()) {
    return sold;
  }
  for (const base::Value& item : list->GetList()) {
    const base::DictValue* d = item.GetIfDict();
    const std::optional<int> cores = d ? d->FindInt("cores") : std::nullopt;
    const std::optional<int> memory =
        d ? d->FindInt("memory_gb") : std::nullopt;
    if (cores && memory) {
      sold.push_back({*cores, *memory});
    }
  }
  return sold;
}

bool Contains(const airframe_rect_t& outer, const airframe_rect_t& inner) {
  return inner.x >= outer.x && inner.y >= outer.y &&
         inner.x + inner.width <= outer.x + outer.width &&
         inner.y + inner.height <= outer.y + outer.height;
}

std::string RectString(const airframe_rect_t& rect) {
  return base::StringPrintf("%d,%d %dx%d", rect.x, rect.y, rect.width,
                            rect.height);
}

bool IsTimeZone(const std::string& id) {
  std::unique_ptr<icu::TimeZone> zone(
      icu::TimeZone::createTimeZone(icu::UnicodeString::fromUTF8(id)));
  return zone && *zone != icu::TimeZone::getUnknown();
}

bool IsChromeLocale(airframe_app_t* app, const std::string& locale) {
  // The lib knows Chrome's languages only for the locales Chrome has.
  return !TakeString(airframe_accept_languages(app, locale.c_str())).empty();
}

// A window size and place a person might have left their Chrome in.
// Estimates, not measured rates: about a third keep the size Chrome opened
// with, a third zoom it to the work area (the green button), the rest drag
// it to a size of their own.
airframe_rect_t NewWindowBounds(airframe_app_t* app) {
  const airframe_rect_t work = airframe_work_area(app);
  const int pick = base::RandIntInclusive(0, 99);
  if (pick < 33) {
    return airframe_chrome_default_window(app);
  }
  if (pick < 66) {
    return work;
  }
  const int width =
      base::RandIntInclusive(std::min(1000, work.width), work.width);
  const int height =
      base::RandIntInclusive(std::min(700, work.height), work.height);
  return {work.x + base::RandIntInclusive(0, work.width - width),
          work.y + base::RandIntInclusive(0, work.height - height), width,
          height};
}

base::Value WindowJson(const airframe_rect_t& window) {
  if (window.width <= 0 || window.height <= 0) {
    return base::Value();
  }
  return base::Value(base::DictValue()
                         .Set("x", window.x)
                         .Set("y", window.y)
                         .Set("width", window.width)
                         .Set("height", window.height));
}

// Checks `given` (an API install) against this machine: the fields it
// names, as the install would take them, or nullopt with `error`.
std::optional<base::DictValue> CheckGiven(airframe_app_t* app,
                                          const base::DictValue& given,
                                          std::string* error) {
  base::DictValue checked;
  for (const char* key : {"timezone", "locale", "languages", "region",
                          "appearance"}) {
    if (!given.Find(key)) {
      continue;
    }
    const std::string* value = given.FindString(key);
    checked.Set(key, value ? *value : std::string());
  }
  const std::string* timezone = checked.FindString("timezone");
  if (timezone && !timezone->empty() && !IsTimeZone(*timezone)) {
    *error = "timezone: an IANA time zone, e.g. Europe/Berlin";
    return std::nullopt;
  }
  const std::string* locale = checked.FindString("locale");
  if (locale && !locale->empty() && !IsChromeLocale(app, *locale)) {
    *error = "locale: one of Chrome's UI locales, e.g. en-US, ja, de, pt-BR";
    return std::nullopt;
  }
  const std::string* appearance = checked.FindString("appearance");
  if (appearance && !appearance->empty() && *appearance != "light" &&
      *appearance != "dark") {
    *error = "appearance: light or dark";
    return std::nullopt;
  }
  if (given.Find("window")) {
    airframe_rect_t window = {};
    if (const base::DictValue* w = given.FindDict("window")) {
      window = {w->FindInt("x").value_or(0), w->FindInt("y").value_or(0),
                w->FindInt("width").value_or(0),
                w->FindInt("height").value_or(0)};
      const airframe_rect_t work = airframe_work_area(app);
      if (window.width < 500 || window.height < 300 ||
          !Contains(work, window)) {
        *error =
            "window: {x, y, width, height} inside the screen's work area " +
            RectString(work) + ", at least 500x300";
        return std::nullopt;
      }
    }
    checked.Set("window", WindowJson(window));
  }
  const int cores = given.FindInt("cores").value_or(0);
  const int memory = given.FindInt("memory_gb").value_or(0);
  if (cores || memory) {
    const std::vector<Configuration> sold = SoldConfigurations(app);
    const bool known = std::ranges::any_of(sold, [&](const Configuration& c) {
      return (!cores || c.cores == cores) && (!memory || c.memory_gb == memory);
    });
    if (!known) {
      std::string list;
      for (const Configuration& c : sold) {
        base::StrAppend(&list, {list.empty() ? "" : ", ",
                                base::NumberToString(c.cores), " cores/",
                                base::NumberToString(c.memory_gb), " GB"});
      }
      *error =
          "cores/memory_gb: a configuration this machine's chip was sold "
          "in: " +
          (list.empty() ? std::string("unknown chip") : list);
      return std::nullopt;
    }
  }
  if (given.Find("cores")) {
    checked.Set("cores", cores);
  }
  if (given.Find("memory_gb")) {
    checked.Set("memory_gb", memory);
  }
  return checked;
}

}  // namespace

std::optional<base::DictValue> NewInstall(airframe_app_t* app,
                                          const base::DictValue* given,
                                          std::string* error) {
  base::DictValue install;
  install.Set("timezone", "");
  install.Set("locale", "");
  install.Set("languages", "");
  // Dark mode on a Mac: an estimate (no measured share), about 2 in 5.
  install.Set("appearance",
              base::RandIntInclusive(1, 5) <= 2 ? "dark" : "light");
  install.Set("region", "");
  int cores = 0;
  int memory_gb = 0;
  const std::vector<Configuration> sold = SoldConfigurations(app);
  if (!sold.empty()) {
    const Configuration& pick = sold[base::RandGenerator(sold.size())];
    cores = pick.cores;
    memory_gb = pick.memory_gb;
  }
  install.Set("cores", cores);
  install.Set("memory_gb", memory_gb);
  install.Set("window", WindowJson(NewWindowBounds(app)));
  if (given) {
    std::optional<base::DictValue> checked = CheckGiven(app, *given, error);
    if (!checked) {
      return std::nullopt;
    }
    install.Merge(std::move(*checked));
  }
  return install;
}

}  // namespace airside::server
