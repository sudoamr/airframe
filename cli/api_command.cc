// airside api list|describe|call: any method of the server's API
// (docs/api.md), from its own list (server.methods).

#include <unistd.h>

#include <algorithm>
#include <charconv>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "airside/cli/commands.h"
#include "airside/cli/flags.h"
#include "airside/cli/json.h"
#include "airside/cli/rpc.h"
#include "airside/cli/system.h"

namespace airside::cli {

const char kApiHelp[] =
    "  airside api list [--json]             the server's methods\n"
    "  airside api describe <method> [--json]\n"
    "  airside api call <method> [<json> | <key>=<value>...] [-c] "
    "[--timeout=<s>]\n"
    "                                       call one; a value that is JSON "
    "(2, true,\n"
    "                                       {...}) is taken as JSON, anything "
    "else as a\n"
    "                                       string; a.b=1 sets {\"a\": "
    "{\"b\": 1}}; - reads\n"
    "                                       the params from stdin; -c: "
    "compact output\n";

namespace {

int Usage() {
  Err(std::string("usage:\n") + kApiHelp);
  return kExitUsage;
}

// Prints why a call failed; returns the exit code.
int Fail(const Reply& reply) {
  Err("airside: " + reply.message + "\n");
  switch (reply.status) {
    case Reply::Status::kError:
      return kExitApiError;
    case Reply::Status::kNoServer:
      return kExitNoServer;
    default:
      return 1;
  }
}

std::optional<Json> Methods(int* exit_code) {
  Reply reply = Call(SocketPath(), "server.methods", Json::Object(), 30000);
  if (!reply.ok() || !reply.value.is_array()) {
    *exit_code = Fail(reply);
    return std::nullopt;
  }
  return reply.value;
}

// "tab.new(profile, url)".
std::string Signature(const Json& method) {
  return method.FindString("name") + "(" + method.FindString("params") + ")";
}

int List(const std::vector<std::string>& args) {
  int code = 0;
  std::optional<Json> methods = Methods(&code);
  if (!methods) {
    return code;
  }
  if (std::ranges::find(args, "--json") != args.end()) {
    Out(methods->Write(/*pretty=*/true) + "\n");
    return 0;
  }
  size_t width = 0;
  for (const Json& method : methods->items()) {
    width = std::max(width, method.FindString("name").size());
  }
  std::string out;
  for (const Json& method : methods->items()) {
    const std::string name = method.FindString("name");
    out += name;
    out.append(width + 2 - name.size(), ' ');
    out += method.FindString("doc") + "\n";
  }
  Out(out);
  return 0;
}

int Describe(const std::vector<std::string>& args) {
  if (args.empty()) {
    return Usage();
  }
  int code = 0;
  std::optional<Json> methods = Methods(&code);
  if (!methods) {
    return code;
  }
  for (const Json& method : methods->items()) {
    if (method.FindString("name") != args[0]) {
      continue;
    }
    if (std::ranges::find(args, "--json") != args.end()) {
      Out(method.Write(/*pretty=*/true) + "\n");
    } else {
      const std::string params = method.FindString("params");
      Out(Signature(method) + "\n  " + method.FindString("doc") + "\n" +
          (params.empty() ? "  No params.\n" : "") +
          "  Details: docs/api.md.\n");
    }
    return 0;
  }
  Err("airside: no method " + args[0] + " (airside api list)\n");
  return kExitApiError;
}

// key=value: the value as JSON if it is JSON, else as a string. Dots in the
// key make nested objects.
bool SetParam(Json& params, std::string_view arg) {
  const size_t eq = arg.find('=');
  if (eq == std::string_view::npos || eq == 0) {
    return false;
  }
  const std::string_view text = arg.substr(eq + 1);
  std::optional<Json> value = Json::Parse(text);
  if (!value) {
    value = Json::String(std::string(text));
  }
  std::string_view key = arg.substr(0, eq);
  Json* object = &params;
  for (size_t dot = key.find('.'); dot != std::string_view::npos;
       dot = key.find('.')) {
    const std::string part(key.substr(0, dot));
    Json* child = object->Find(part);
    if (!child || !child->is_object()) {
      child = &object->Set(part, Json::Object());
    }
    object = child;
    key.remove_prefix(dot + 1);
  }
  object->Set(std::string(key), std::move(*value));
  return true;
}

int CallMethod(const std::vector<std::string>& given) {
  const std::vector<std::string> args = JoinFlagValues(given, {"--timeout"});
  if (args.empty()) {
    return Usage();
  }
  const std::string& method = args[0];
  Json params = Json::Object();
  bool compact = false;
  int timeout_ms = -1;
  for (size_t i = 1; i < args.size(); ++i) {
    const std::string& arg = args[i];
    if (arg == "-c" || arg == "--compact") {
      compact = true;
    } else if (arg.starts_with("--timeout=")) {
      int seconds = 0;
      const std::string value = arg.substr(10);
      std::from_chars(std::to_address(value.cbegin()),
                      std::to_address(value.cend()), seconds);
      timeout_ms = seconds * 1000;
    } else if (arg == "-" || arg.starts_with("{")) {
      std::string text = arg;
      if (arg == "-") {
        text = ReadFile("/dev/stdin").value_or("");
      }
      std::optional<Json> json = Json::Parse(text);
      if (!json || !json->is_object()) {
        Err("airside: the params aren't a JSON object\n");
        return kExitUsage;
      }
      for (size_t k = 0; k < json->keys().size(); ++k) {
        params.Set(json->keys()[k], json->items()[k]);
      }
    } else if (!SetParam(params, arg)) {
      Err("airside: expected <key>=<value> or a JSON object, not \"" + arg +
          "\"\n");
      return kExitUsage;
    }
  }
  const Reply reply = Call(SocketPath(), method, params, timeout_ms);
  if (!reply.ok()) {
    return Fail(reply);
  }
  Out(reply.value.Write(/*pretty=*/!compact) + "\n");
  return 0;
}

}  // namespace

int ApiCommand(const std::vector<std::string>& args) {
  const std::string command = args.empty() ? "" : args[0];
  const std::vector<std::string> rest(args.begin() + (args.empty() ? 0 : 1),
                                      args.end());
  if (command == "list") {
    return List(rest);
  } else if (command == "describe") {
    return Describe(rest);
  } else if (command == "call") {
    return CallMethod(rest);
  } else if (command.empty()) {
    Out(kApiHelp);
    return 0;
  }
  return Usage();
}

}  // namespace airside::cli
