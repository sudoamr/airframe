// The C API's parity queries (public/airframe.h, "Parity data"): what a host
// needs to make installs (install.h) that look like real ones here.

#include <string_view>

#include "base/values.h"
#include "tewaza/browser/accept_languages.h"
#include "tewaza/browser/c_api.h"
#include "tewaza/browser/install.h"
#include "tewaza/public/airframe.h"
#include "ui/gfx/geometry/rect.h"

namespace {

airframe_rect_t ToCRect(const gfx::Rect& rect) {
  return {rect.x(), rect.y(), rect.width(), rect.height()};
}

}  // namespace

airframe_string_t airframe_machine_configurations(airframe_app_t* app) {
  base::ListValue list;
  for (const tewaza::MachineConfiguration& configuration :
       tewaza::ChipConfigurations()) {
    list.Append(base::DictValue()
                    .Set("cores", configuration.cores)
                    .Set("memory_gb", configuration.memory_gb));
  }
  return tewaza::ToCString(base::Value(std::move(list)));
}

airframe_rect_t airframe_work_area(airframe_app_t* app) {
  return ToCRect(tewaza::WorkArea());
}

airframe_rect_t airframe_chrome_default_window(airframe_app_t* app) {
  return ToCRect(tewaza::ChromeDefaultWindowBounds());
}

airframe_string_t airframe_accept_languages(airframe_app_t* app,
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

airframe_string_t airframe_chrome_locale_for_country(airframe_app_t* app,
                                                 const char* country) {
  return tewaza::ToCString(
      tewaza::ChromeLocaleForCountry(country ? country : ""));
}

airframe_string_t airframe_region_for(airframe_app_t* app,
                                  const char* locale,
                                  const char* country) {
  if (!locale || !country) {
    return tewaza::ToCString("");
  }
  return tewaza::ToCString(tewaza::MacRegion(locale, country));
}
