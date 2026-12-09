#include "airside/server/lib_json.h"

#include <utility>

#include "base/json/json_reader.h"

namespace airside::server {

std::string TakeString(airframe_string_t string) {
  std::string out = string.ptr ? std::string(string.ptr) : std::string();
  airframe_string_free(string);
  return out;
}

std::optional<base::Value> TakeJson(airframe_string_t string) {
  return ReadJson(TakeString(string));
}

std::optional<base::Value> ReadJson(std::string_view json) {
  return base::JSONReader::Read(json, base::JSON_PARSE_RFC);
}

Error LibError(airframe_string_t json, const std::string& fallback) {
  return ErrorFromJson(TakeString(json), fallback);
}

Error ErrorFromJson(std::string_view json, const std::string& fallback) {
  std::optional<base::Value> error = ReadJson(json);
  const base::DictValue* dict = error ? error->GetIfDict() : nullptr;
  const std::string* code = dict ? dict->FindString("code") : nullptr;
  const std::string* message = dict ? dict->FindString("message") : nullptr;
  return {code ? *code : "failed", message ? *message : fallback};
}

std::string LibVersion() {
  std::optional<base::Value> version = TakeJson(airframe_version());
  const std::string* value =
      version && version->is_dict() ? version->GetDict().FindString("version")
                                    : nullptr;
  return value ? *value : std::string();
}

int LibBuild() {
  std::optional<base::Value> version = TakeJson(airframe_version());
  std::optional<int> build =
      version && version->is_dict() ? version->GetDict().FindInt("build")
                                    : std::nullopt;
  return build.value_or(0);
}

}  // namespace airside::server
