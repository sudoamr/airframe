// airside client ls|inspect: who's connected to the server (docs/api.md,
// "Clients").

#include <unistd.h>

#include <algorithm>
#include <array>
#include <ctime>
#include <string>
#include <string_view>
#include <vector>

#include "airside/airside_version.h"  // generated (BUILD.gn)
#include "airside/cli/commands.h"
#include "airside/cli/json.h"
#include "airside/cli/rpc.h"
#include "airside/cli/system.h"

namespace airside::cli {

const char kClientHelp[] =
    "  airside client ls [--json]            who's connected (Airside, "
    "this CLI...)\n"
    "  airside client inspect <id> [--json]  one of them\n";

namespace {

int Usage() {
  Err(std::string("usage:\n") + kClientHelp);
  return kExitUsage;
}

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

// For a URL's query.
std::string Escape(std::string_view text) {
  static constexpr std::string_view kHex = "0123456789ABCDEF";
  std::string out;
  for (const char c : text) {
    const auto u = static_cast<unsigned char>(c);
    if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
        (c >= '0' && c <= '9') || c == '-' || c == '.' || c == '_' ||
        c == '~') {
      out += c;
    } else {
      out += '%';
      out += kHex[u >> 4];
      out += kHex[u & 15];
    }
  }
  return out;
}

std::string HostName() {
  std::array<char, 256> name = {};
  if (gethostname(name.data(), name.size() - 1) != 0) {
    return "";
  }
  return std::string(name.data());
}

// "show_tab,open_url", or "-".
std::string Can(const Json& client) {
  std::string out;
  if (const Json* can = client.Find("can")) {
    for (const Json& what : can->items()) {
      out += (out.empty() ? "" : ",") + what.text();
    }
  }
  return out.empty() ? "-" : out;
}

std::string Age(const Json& client) {
  const Json* connected = client.Find("connected");
  if (!connected) {
    return "?";
  }
  return FormatDuration(static_cast<long long>(std::time(nullptr)) -
                        static_cast<long long>(connected->number()));
}

std::string Text(const Json& client, std::string_view key) {
  const std::string text = client.FindString(key);
  return text.empty() ? "-" : text;
}

// The CLI holds /events while it asks, so it lists itself too, as `rex
// client ls` does.
int List(const std::vector<std::string>& args) {
  const bool json = std::ranges::find(args, "--json") != args.end();
  const std::string query = "kind=cli&name=airside&version=" +
                            Escape(AIRSIDE_VERSION) +
                            "&host=" + Escape(HostName());
  const Reply reply = Hello(SocketPath(), query, 30000);
  if (!reply.ok()) {
    return Fail(reply);
  }
  const Json* state = reply.value.Find("state");
  const Json* clients = state ? state->Find("clients") : nullptr;
  if (!clients || !clients->is_array()) {
    Err("airside: the server lists no clients (an older server?)\n");
    return 1;
  }
  if (json) {
    Out(clients->Write(/*pretty=*/true) + "\n");
    return 0;
  }
  const std::string self = reply.value.FindString("client");
  std::vector<std::vector<std::string>> rows = {
      {"ID", "KIND", "NAME", "VERSION", "HOST", "CAN", "AGE", "LABEL"}};
  for (const Json& client : clients->items()) {
    const std::string id = client.FindString("id");
    rows.push_back({id, Text(client, "kind"), Text(client, "name"),
                    Text(client, "version"), Text(client, "host"),
                    Can(client), Age(client),
                    id == self ? "(this command)" : Text(client, "label")});
  }
  std::vector<size_t> widths(rows[0].size(), 0);
  for (const auto& row : rows) {
    for (size_t i = 0; i < row.size(); ++i) {
      widths[i] = std::max(widths[i], row[i].size());
    }
  }
  std::string out;
  for (const auto& row : rows) {
    std::string line;
    for (size_t i = 0; i < row.size(); ++i) {
      line += row[i];
      if (i + 1 < row.size()) {
        line.append(widths[i] + 2 - row[i].size(), ' ');
      }
    }
    out += line + "\n";
  }
  Out(out);
  return 0;
}

int Inspect(const std::vector<std::string>& args) {
  if (args.empty() || args[0].starts_with("-")) {
    return Usage();
  }
  Json params = Json::Object();
  params.Set("id", Json::String(args[0]));
  const Reply reply = Call(SocketPath(), "client.inspect", params, 30000);
  if (!reply.ok()) {
    return Fail(reply);
  }
  const Json& client = reply.value;
  if (std::ranges::find(args, "--json") != args.end()) {
    Out(client.Write(/*pretty=*/true) + "\n");
    return 0;
  }
  Out("id:        " + client.FindString("id") + "\n" +
      "kind:      " + Text(client, "kind") + "\n" +
      "name:      " + Text(client, "name") + "\n" +
      "version:   " + Text(client, "version") + "\n" +
      "host:      " + Text(client, "host") + "\n" +
      "can:       " + Can(client) + "\n" +
      "label:     " + Text(client, "label") + "\n" +
      "connected: " + Age(client) + " ago\n");
  return 0;
}

}  // namespace

int ClientCommand(const std::vector<std::string>& args) {
  const std::string command = args.empty() ? "" : args[0];
  const std::vector<std::string> rest(args.begin() + (args.empty() ? 0 : 1),
                                      args.end());
  if (command == "ls" || command == "list") {
    return List(rest);
  }
  if (command == "inspect") {
    return Inspect(rest);
  }
  return Usage();
}

}  // namespace airside::cli
