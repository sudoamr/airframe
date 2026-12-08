#include "airside/browser/c_api.h"

#include <string.h>

#include "base/compiler_specific.h"
#include "base/json/json_writer.h"

namespace airframe {

airframe_string_t ToCString(std::string_view text) {
  char* ptr = new char[text.size() + 1];
  // SAFETY: `ptr` has text.size() + 1 chars.
  UNSAFE_BUFFERS(memcpy(ptr, text.data(), text.size());
                 ptr[text.size()] = '\0';)
  return {ptr, text.size()};
}

airframe_string_t ToCString(const base::Value& value) {
  return ToCString(base::WriteJson(value).value_or("null"));
}

airframe_string_t ToCString(const base::DictValue& dict) {
  return ToCString(base::WriteJson(dict).value_or("{}"));
}

std::string ErrorJson(std::string_view code, std::string_view message) {
  return base::WriteJson(
             base::DictValue().Set("code", code).Set("message", message))
      .value_or("{}");
}

}  // namespace airframe
