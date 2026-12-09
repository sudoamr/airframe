#ifndef AIRSIDE_SERVER_LIB_JSON_H_
#define AIRSIDE_SERVER_LIB_JSON_H_

#include <optional>
#include <string>
#include <string_view>

#include "base/values.h"
#include "airside/public/airframe.h"
#include "airside/server/request_handler.h"

namespace airside::server {

// The server API's version (docs/api.md): server.version, server.json.
inline constexpr int kApiVersion = 0;

// Reading what the lib hands back (public/airframe.h).

// A string the lib returned, freed.
std::string TakeString(airframe_string_t string);
// JSON the lib returned (freed), or gave a callback; nullopt if it isn't.
std::optional<base::Value> TakeJson(airframe_string_t string);
std::optional<base::Value> ReadJson(std::string_view json);
// A lib error ({"code", "message"}) as the API's; `fallback` if it isn't
// one.
Error LibError(airframe_string_t json, const std::string& fallback);
Error ErrorFromJson(std::string_view json, const std::string& fallback);
// The lib's version (airframe_version), which is the product's, and its
// build number.
std::string LibVersion();
int LibBuild();

}  // namespace airside::server

#endif  // AIRSIDE_SERVER_LIB_JSON_H_
