// The C API's parity queries (public/tewaza.h, "Parity data"): what a host
// needs to make installs (install.h) that look like real ones here.

#include <string_view>

#include "base/values.h"
#include "tewaza/browser/accept_languages.h"
#include "tewaza/browser/c_api.h"
#include "tewaza/browser/install.h"
#include "tewaza/public/tewaza.h"
#include "ui/gfx/geometry/rect.h"

namespace {

tewaza_rect_t ToCRect(const gfx::Rect& rect) {
  return {rect.x(), rect.y(), rect.width(), rect.height()};
}

}  // namespace

tewaza_string_t tewaza_machine_configurations(tewaza_app_t* app) {
  base::ListValue list;
  for (const tewaza::MachineConfiguration& configuration :
       tewaza::ChipConfigurations()) {
    list.Append(base::DictValue()
                    .Set("cores", configuration.cores)
                    .Set("memory_gb", configuration.memory_gb));
  }
  return tewaza::ToCString(base::Value(std::move(list)));
}

tewaza_rect_t tewaza_work_area(tewaza_app_t* app) {
  return ToCRect(tewaza::WorkArea());
}

tewaza_rect_t tewaza_chrome_default_window(tewaza_app_t* app) {
  return ToCRect(tewaza::ChromeDefaultWindowBounds());
}

tewaza_string_t tewaza_accept_languages(tewaza_app_t* app,
                                        const char* locale) {
  if (locale) {
    for (const auto& entry : tewaza::kChromeAcceptLanguages) {
      if (std::string_view(locale) == entry.locale) {
        return tewaza::ToCString(entry.accept_languages);
      }
    }
  }
  return tewaza::ToCString("");
}

tewaza_string_t tewaza_chrome_locale_for_country(tewaza_app_t* app,
                                                 const char* country) {
  return tewaza::ToCString(
      tewaza::ChromeLocaleForCountry(country ? country : ""));
}

tewaza_string_t tewaza_region_for(tewaza_app_t* app,
                                  const char* locale,
                                  const char* country) {
  if (!locale || !country) {
    return tewaza::ToCString("");
  }
  return tewaza::ToCString(tewaza::MacRegion(locale, country));
}
