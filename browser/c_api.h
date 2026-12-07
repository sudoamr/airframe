#ifndef TEWAZA_BROWSER_C_API_H_
#define TEWAZA_BROWSER_C_API_H_

#include <string>
#include <string_view>

#include "base/values.h"
#include "tewaza/public/tewaza.h"

namespace tewaza {

// What the C API (public/tewaza.h) hands out: copies the host frees with
// tewaza_string_free.
tewaza_string_t ToCString(std::string_view text);
tewaza_string_t ToCString(const base::Value& value);
tewaza_string_t ToCString(const base::DictValue& dict);

// {"code": ..., "message": ...}, the C API's error (public/tewaza.h).
std::string ErrorJson(std::string_view code, std::string_view message);

}  // namespace tewaza

#endif  // TEWAZA_BROWSER_C_API_H_
