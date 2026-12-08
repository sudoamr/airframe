// The C API's parity queries (public/airframe.h, "Parity data"): what a host
// needs to make installs (install.h) that look like real ones here.

#include <string_view>

#include "base/values.h"
#include "airside/browser/accept_languages.h"
#include "airside/browser/c_api.h"
#include "airside/browser/install.h"
#include "airside/public/airframe.h"
#include "ui/gfx/geometry/rect.h"

namespace {

airframe_rect_t ToCRect(const gfx::Rect& rect) {
  return {rect.x(), rect.y(), rect.width(), rect.height()};
}

}  // namespace

airframe_string_t airframe_machine_configurations(airframe_app_t* app) {
  base::ListValue list;
  for (const airframe::MachineConfiguration& configuration :
       airframe::ChipConfigurations()) {
    list.Append(base::DictValue()
                    .Set("cores", configuration.cores)
                    .Set("memory_gb", configuration.memory_gb));
  }
  return airframe::ToCString(base::Value(std::move(list)));
}

airframe_rect_t airframe_work_area(airframe_app_t* app) {
  return ToCRect(airframe::WorkArea());
}

airframe_rect_t airframe_chrome_default_window(airframe_app_t* app) {
  return ToCRect(airframe::ChromeDefaultWindowBounds());
}

airframe_string_t airframe_accept_languages(airframe_app_t* app,
                                        const char* locale) {
  if (locale) {
    for (const auto& entry : airframe::kChromeAcceptLanguages) {
      if (std::string_view(locale) == entry.locale) {
        return airframe::ToCString(entry.accept_languages);
      }
    }
  }
  return airframe::ToCString("");
}

airframe_string_t airframe_chrome_locale_for_country(airframe_app_t* app,
                                                 const char* country) {
  return airframe::ToCString(
      airframe::ChromeLocaleForCountry(country ? country : ""));
}

airframe_string_t airframe_region_for(airframe_app_t* app,
                                  const char* locale,
                                  const char* country) {
  if (!locale || !country) {
    return airframe::ToCString("");
  }
  return airframe::ToCString(airframe::MacRegion(locale, country));
}
