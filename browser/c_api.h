#ifndef TEWAZA_BROWSER_C_API_H_
#define TEWAZA_BROWSER_C_API_H_

#include <string>
#include <string_view>

#include "base/values.h"
#include "tewaza/public/airframe.h"

namespace tewaza {

// What the C API (public/airframe.h) hands out: copies the host frees with
// airframe_string_free.
airframe_string_t ToCString(std::string_view text);
airframe_string_t ToCString(const base::Value& value);
airframe_string_t ToCString(const base::DictValue& dict);

// {"code": ..., "message": ...}, the C API's error (public/airframe.h).
std::string ErrorJson(std::string_view code, std::string_view message);

}  // namespace tewaza

#endif  // TEWAZA_BROWSER_C_API_H_
