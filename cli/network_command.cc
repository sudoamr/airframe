// airside network, console, reload: a tab's network log and console, its
// rules and breakpoints (docs/api.md, "Network"). Everything acts on the
// tab -t names (cli/flags.h, TakeTabs), and each command is one API method.

#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

#include <cmath>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "airside/cli/commands.h"
#include "airside/cli/flags.h"
#include "airside/cli/json.h"
#include "airside/cli/rpc.h"
#include "airside/cli/system.h"

namespace airside::cli {

const char kNetworkHelp[] =
    R"(  airside network [--follow] [--filter=api/] [--json]
                                  the tab's requests (--json: full records, one per line)
  airside network body <id> [--request]   its response body (or request body), raw
  airside console [--follow]       the tab's console: console.*, errors, failed loads
  airside network rule <url> [--request] EDITS   a rule until removed; prints its id (n_1)
  airside network rules            the tab's rules and breakpoints
  airside network rule rm <id>|--all   remove one (n_1 or b_1), or all of the tab's
  airside network break <url> [--response]   hold matching requests; prints its id (b_1)
  airside network wait [--json]    the next held request (waits for one)
  airside network continue <id> [EDITS]   let it go on, edited
  airside network fetch <url> [-X M] [-H 'k: v'] [--body @file|-] [--like <id>] [EDITS]
                                  a request through the profile's own network (its cookies,
                                  proxy, Chrome's TLS), invisible to the page; prints the body
  airside reload                   reload the page (waits until it has loaded)

  <url>: a part of the URL (api/me), a glob (*/api/*), or /regex/.
  EDITS: --set path=value  --replace old new  --header 'k: v'  --status N
         --body @file|-|text  --block  --fail reason  --throttle slow-3g|fast-3g|fast-4g|offline
    --set and --replace edit the response (a JSON path / plain text), the request with
    --request; --header 'k:' removes one; --status with --body is a mock (nothing is
    sent); --fail takes Chrome's net errors (ERR_CONNECTION_REFUSED...).
  Each takes the tab: -t <id> (or --tab=<id>), anywhere in the line.
)";

namespace {

[[noreturn]] void Die(std::string_view message, int code = 1) {
  Err("airside: " + std::string(message) + "\n");
  exit(code);
}

Json Str(std::string value) {
  return Json::String(std::move(value));
}

// How long a call may take before the CLI gives up (and says so).
int RpcTimeoutMs() {
  const std::string text = Env("RPC_TIMEOUT");
  const double seconds = text.empty() ? 60 : atof(text.c_str());
  return static_cast<int>(seconds * 1000);
}

Json Rpc(std::string_view method, const Json& params, int timeout_ms = 0) {
  Reply reply = Call(SocketPath(), method, params,
                     timeout_ms != 0 ? timeout_ms : RpcTimeoutMs());
  switch (reply.status) {
    case Reply::Status::kOk:
      return std::move(reply.value);
    case Reply::Status::kError: {
      std::string tab = params.FindString("tab");
      if (tab.empty()) {
        tab = params.FindString("id");
      }
      Die(TabNotFound(reply.value.FindString("code"), reply.message, tab)
              .value_or(reply.message),
          kExitApiError);
    }
    case Reply::Status::kNoServer:
      Die("server not running (" + SocketPath() + ")", kExitNoServer);
    case Reply::Status::kFailed:
      Die(reply.message.starts_with("no answer")
              ? reply.message + "; RPC_TIMEOUT=<seconds> waits longer"
              : (reply.message.empty()
                     ? std::string("no answer from the server")
                     : reply.message));
  }
}

std::string Base64(std::string_view bytes) {
  static constexpr char kTable[] =
      "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  const std::string_view table(kTable, 64);
  std::string out;
  size_t i = 0;
  for (; i + 2 < bytes.size(); i += 3) {
    const unsigned v = (static_cast<unsigned char>(bytes[i]) << 16) |
                       (static_cast<unsigned char>(bytes[i + 1]) << 8) |
                       static_cast<unsigned char>(bytes[i + 2]);
    out += table[(v >> 18) & 63];
    out += table[(v >> 12) & 63];
    out += table[(v >> 6) & 63];
    out += table[v & 63];
  }
  if (i < bytes.size()) {
    unsigned v = static_cast<unsigned char>(bytes[i]) << 16;
    if (i + 1 < bytes.size()) {
      v |= static_cast<unsigned char>(bytes[i + 1]) << 8;
    }
    out += table[(v >> 18) & 63];
    out += table[(v >> 12) & 63];
    out += i + 1 < bytes.size() ? table[(v >> 6) & 63] : '=';
    out += '=';
  }
  return out;
}

std::string Base64Decode(std::string_view text) {
  std::string out;
  unsigned int bits = 0;
  int count = 0;
  for (const char c : text) {
    int value;
    if (c >= 'A' && c <= 'Z') {
      value = c - 'A';
    } else if (c >= 'a' && c <= 'z') {
      value = c - 'a' + 26;
    } else if (c >= '0' && c <= '9') {
      value = c - '0' + 52;
    } else if (c == '+' || c == '-') {
      value = 62;
    } else if (c == '/' || c == '_') {
      value = 63;
    } else {
      continue;
    }
    bits = (bits << 6) | static_cast<unsigned int>(value);
    count += 6;
    if (count >= 8) {
      count -= 8;
      out += static_cast<char>((bits >> count) & 0xFF);
    }
  }
  return out;
}

bool IsUtf8(std::string_view text) {
  size_t i = 0;
  while (i < text.size()) {
    const unsigned char c = static_cast<unsigned char>(text[i]);
    size_t more = 0;
    if (c >= 0xF0 && c <= 0xF4) {
      more = 3;
    } else if (c >= 0xE0) {
      more = c <= 0xEF ? 2 : 99;
    } else if (c >= 0xC2) {
      more = 1;
    } else if (c >= 0x80) {
      return false;
    }
    if (more == 99 || i + more >= text.size() + (more ? 0 : 1)) {
      return false;
    }
    for (size_t k = 1; k <= more; ++k) {
      if ((static_cast<unsigned char>(text[i + k]) & 0xC0) != 0x80) {
        return false;
      }
    }
    i += more + 1;
  }
  return true;
}

std::string ReadStdin() {
  std::string in;
  char buffer[65536];
#pragma clang unsafe_buffer_usage begin
  while (true) {
    const ssize_t n = read(0, buffer, sizeof(buffer));
    if (n <= 0) {
      break;
    }
    in.append(buffer, static_cast<size_t>(n));
  }
#pragma clang unsafe_buffer_usage end
  return in;
}

// --body's value: @file, - (stdin), or the text itself.
std::string BodyFrom(const std::string& value) {
  if (value == "-") {
    return ReadStdin();
  }
  if (value.size() > 1 && value[0] == '@') {
    std::optional<std::string> file = ReadFile(value.substr(1));
    if (!file) {
      Die("can't read " + value.substr(1));
    }
    return *file;
  }
  return value;
}

// "k: v" -> (k, v); "k:" -> (k, nullopt).
std::pair<std::string, std::optional<std::string>> Header(
    const std::string& text) {
  const size_t colon = text.find(':');
  if (colon == std::string::npos || colon == 0) {
    Die("a header is 'name: value' (or 'name:' to remove it): " + text);
  }
  std::string name = text.substr(0, colon);
  std::string value = text.substr(colon + 1);
  while (!value.empty() && value.front() == ' ') {
    value.erase(0, 1);
  }
  if (value.empty()) {
    return {name, std::nullopt};
  }
  return {name, value};
}

// The words and flags of a command: flags take their value as --x=v or as
// the next word(s).
struct Parsed {
  std::vector<std::string> words;
  std::map<std::string, std::vector<std::string>> flags;  // flag -> values
  std::vector<std::pair<std::string, std::string>> set;
  std::vector<std::pair<std::string, std::string>> replace;
  std::vector<std::pair<std::string, std::optional<std::string>>> headers;
  std::vector<std::string> request_headers;  // -H
  std::string tab;                           // -t

  bool Has(const std::string& flag) const { return flags.contains(flag); }
  std::string Value(const std::string& flag) const {
    auto it = flags.find(flag);
    return it == flags.end() || it->second.empty() ? std::string()
                                                   : it->second.back();
  }
};

// How many values a flag takes; -1 if it isn't one.
int Arity(std::string_view flag) {
  for (const auto& [name, arity] :
       {std::pair<std::string_view, int>{"--follow", 0},
        {"--json", 0}, {"--filter", 1}, {"--request", 0}, {"--all", 0},
        {"--response", 0}, {"--set", 1}, {"--replace", 2},
        {"--header", 1}, {"--status", 1}, {"--body", 1}, {"--block", 0},
        {"--fail", 1}, {"--throttle", 1}, {"-X", 1}, {"-H", 1},
        {"--like", 1}, {"--timeout", 1}}) {
    if (name == flag) {
      return arity;
    }
  }
  return -1;
}

Parsed Parse(const std::vector<std::string>& args) {
  Parsed parsed;
  bool words_only = false;
  for (size_t i = 0; i < args.size(); ++i) {
    std::string arg = args[i];
    if (words_only || arg.empty() || arg[0] != '-' || arg == "-") {
      parsed.words.push_back(arg);
      continue;
    }
    if (arg == "--") {
      words_only = true;
      continue;
    }
    std::vector<std::string> values;
    if (const size_t eq = arg.find('='); arg.starts_with("--") &&
                                         eq != std::string::npos) {
      values.push_back(arg.substr(eq + 1));
      arg = arg.substr(0, eq);
    }
    const int arity = Arity(arg);
    if (arity < 0) {
      Die("unknown flag " + arg + " (airside help)", kExitUsage);
    }
    while (static_cast<int>(values.size()) < arity) {
      if (++i >= args.size()) {
        Die(arg + " needs " + std::to_string(arity) + " value(s)",
            kExitUsage);
      }
      values.push_back(args[i]);
    }
    if (arg == "--set") {
      const size_t eq = values[0].find('=');
      if (eq == std::string::npos || eq == 0) {
        Die("--set path=value", kExitUsage);
      }
      parsed.set.emplace_back(values[0].substr(0, eq), values[0].substr(eq + 1));
    } else if (arg == "--replace") {
      parsed.replace.emplace_back(values[0], values[1]);
    } else if (arg == "--header") {
      parsed.headers.push_back(Header(values[0]));
    } else if (arg == "-H") {
      parsed.request_headers.push_back(values[0]);
    }
    auto& all = parsed.flags[arg];
    all.insert(all.end(), values.begin(), values.end());
  }
  return parsed;
}

// The edits (EDITS) as the API takes them; `body_is_edit`: --body is an
// edit (not fetch's request body).
void AddEdits(const Parsed& p, Json& params, bool body_is_edit) {
  if (p.Has("--request")) {
    params.Set("request", Json::Bool(true));
  }
  if (!p.set.empty()) {
    Json set = Json::Array();
    for (const auto& [path, value] : p.set) {
      Json item = Json::Object();
      item.Set("path", Str(path));
      item.Set("value", Str(value));
      set.Append(std::move(item));
    }
    params.Set("set", std::move(set));
  }
  if (!p.replace.empty()) {
    Json replace = Json::Array();
    for (const auto& [from, to] : p.replace) {
      Json item = Json::Object();
      item.Set("old", Str(from));
      item.Set("new", Str(to));
      replace.Append(std::move(item));
    }
    params.Set("replace", std::move(replace));
  }
  if (!p.headers.empty()) {
    Json headers = Json::Array();
    for (const auto& [name, value] : p.headers) {
      Json item = Json::Object();
      item.Set("name", Str(name));
      item.Set("value", value ? Str(*value) : Json());
      headers.Append(std::move(item));
    }
    params.Set("headers", std::move(headers));
  }
  if (p.Has("--status")) {
    std::optional<Json> status = Json::Parse(p.Value("--status"));
    if (!status || status->type() != Json::Type::kNumber) {
      Die("--status N", kExitUsage);
    }
    params.Set("status", *status);
  }
  if (body_is_edit && p.Has("--body")) {
    const std::string body = BodyFrom(p.Value("--body"));
    if (IsUtf8(body)) {
      params.Set("body", Str(body));
    } else {
      params.Set("body_base64", Str(Base64(body)));
    }
  }
  if (p.Has("--block")) {
    params.Set("block", Json::Bool(true));
  }
  if (p.Has("--fail")) {
    params.Set("fail", Str(p.Value("--fail")));
  }
  if (p.Has("--throttle")) {
    params.Set("throttle", Str(p.Value("--throttle")));
  }
}

// The tab -t named (TakeTabs made sure there's one).
const std::string& CurrentTab(const Parsed& p) {
  return p.tab;
}

Json TabParams(const std::string& tab) {
  Json params = Json::Object();
  params.Set("tab", Str(tab));
  return params;
}

const Json* Field(const Json& json, std::string_view key) {
  const Json* value = json.Find(key);
  return value && !value->is_null() ? value : nullptr;
}

std::string Size(double bytes) {
  char text[32];
#pragma clang unsafe_buffer_usage begin
  if (bytes < 1000) {
    snprintf(text, sizeof(text), "%.0f B", bytes);
  } else if (bytes < 1000 * 1000) {
    snprintf(text, sizeof(text), "%.1f kB", bytes / 1000);
  } else {
    snprintf(text, sizeof(text), "%.1f MB", bytes / 1000 / 1000);
  }
#pragma clang unsafe_buffer_usage end
  return text;
}

// One request as a line: id, status, method, type, url, size, time, and what
// happened to it.
std::string Line(const Json& r) {
  std::string state = r.FindString("state");
  std::string status = "...";
  if (const Json* s = Field(r, "status")) {
    status = s->text();
  } else if (state == "failed") {
    status = "ERR";
  } else if (state == "paused") {
    status = "||";
  }
  std::string line = r.FindString("id") + "  " + status + "  " +
                     r.FindString("method") + "  " + r.FindString("type") +
                     "  " + r.FindString("url");
  if (const Json* size = Field(r, "size")) {
    line += "  " + Size(size->number());
  }
  if (const Json* ms = Field(r, "ms")) {
    line += "  " + std::to_string(static_cast<long long>(std::lround(ms->number()))) +
            " ms";
  }
  std::vector<std::string> notes;
  if (state == "paused") {
    notes.push_back("held at " + r.FindString("paused"));
  }
  if (state == "failed") {
    const Json* canceled = Field(r, "canceled");
    notes.push_back(canceled && canceled->boolean() ? "canceled"
                                                    : r.FindString("error"));
  }
  for (const char* flag : {"cached", "service_worker", "mocked", "edited",
                           "blocked", "shared"}) {
    if (const Json* v = Field(r, flag); v && v->boolean()) {
      notes.push_back(std::string(flag) == "service_worker" ? "from service worker"
                                                            : flag);
    }
  }
  if (const std::string worker = r.FindString("worker"); !worker.empty()) {
    notes.push_back(worker == "worker" ? "worker" : worker + " worker");
  }
  if (const Json* redirects = Field(r, "redirects")) {
    notes.push_back(std::to_string(redirects->items().size()) + " redirect" +
                    (redirects->items().size() == 1 ? "" : "s"));
  }
  if (const Json* messages = Field(r, "messages")) {
    notes.push_back(std::to_string(messages->items().size()) + " messages");
  }
  if (const Json* rules = Field(r, "rules")) {
    std::string ids;
    for (const Json& id : rules->items()) {
      ids += (ids.empty() ? "" : ",") + id.text();
    }
    notes.push_back(ids);
  }
  if (!notes.empty()) {
    line += "  (";
    for (size_t i = 0; i < notes.size(); ++i) {
      line += (i ? ", " : "") + notes[i];
    }
    line += ")";
  }
  return line;
}

std::string ConsoleLine(const Json& m) {
  std::string line = m.FindString("level") + "  " + m.FindString("text");
  const std::string source = m.FindString("source");
  if (!source.empty()) {
    line += "  (" + source;
    if (const Json* l = Field(m, "line"); l && l->number() > 0) {
      line += ":" + l->text();
    }
    line += ")";
  }
  return line;
}

void PrintRecords(const Json& list, bool json) {
  for (const Json& r : list.items()) {
    Out((json ? r.Write() : Line(r)) + "\n");
  }
}

std::string PausedLine(const Json& paused) {
  const Json* request = paused.Find("request");
  std::string line = paused.FindString("id") + "  " +
                     paused.FindString("stage") + "  " +
                     (request ? request->FindString("method") + "  " +
                                    request->FindString("type") + "  " +
                                    request->FindString("url")
                              : std::string());
  if (const Json* response = paused.Find("response")) {
    if (const Json* status = Field(*response, "status")) {
      line += "  " + status->text();
    }
  }
  return line;
}

// A logged request's URL (asked once).
std::string SocketUrl(const std::string& tab,
                      const std::string& id,
                      std::map<std::string, std::string>& urls) {
  auto it = urls.find(id);
  if (it != urls.end()) {
    return it->second;
  }
  Json one = TabParams(tab);
  one.Set("id", Str(id));
  std::string url;
  for (const Json& r : Rpc("network.log", one).items()) {
    url = r.FindString("url");
  }
  urls[id] = url;
  return url;
}

// airside network [--follow] [--filter] [--json]
int Log(const Parsed& p) {
  const std::string tab = CurrentTab(p);
  const bool json = p.Has("--json");
  const std::string filter = p.Value("--filter");
  Json params = TabParams(tab);
  if (!filter.empty()) {
    params.Set("filter", Str(filter));
  }
  PrintRecords(Rpc("network.log", params), json);
  if (!p.Has("--follow")) {
    return 0;
  }
  // As they finish (or are held), with what the log knows of them then.
  std::map<std::string, std::string> urls;  // WebSockets', for --filter
  const Reply reply = Follow(
      SocketPath(), "kind=cli&name=airside&watch=network&tab=" + tab,
      [&](const Json& event) {
        const std::string type = event.FindString("type");
        if (event.FindString("tab") != tab) {
          return true;
        }
        if (type == "network.done" || type == "network.failed" ||
            type == "network.paused") {
          Json one = TabParams(tab);
          one.Set("id", Str(event.FindString("id")));
          for (const Json& r : Rpc("network.log", one).items()) {
            if (filter.empty() || r.FindString("url").find(filter) !=
                                      std::string::npos) {
              Out((json ? r.Write() : Line(r)) + "\n");
            }
          }
        } else if (type == "network.ws" && !json &&
                   (filter.empty() ||
                    SocketUrl(tab, event.FindString("id"), urls).find(filter) !=
                        std::string::npos)) {
          const std::string data = event.FindString("data");
          Out(event.FindString("id") + "  ws " +
              (event.FindString("dir") == "sent" ? "->" : "<-") + "  " +
              (data.empty() ? "[" + event.FindString("opcode") + "]" : data) +
              "\n");
        }
        return true;
      });
  if (!reply.ok()) {
    Die(reply.message);
  }
  return 0;
}

int Console(const Parsed& p) {
  const std::string tab = CurrentTab(p);
  const bool json = p.Has("--json");
  for (const Json& m : Rpc("console.log", TabParams(tab)).items()) {
    Out((json ? m.Write() : ConsoleLine(m)) + "\n");
  }
  if (!p.Has("--follow")) {
    return 0;
  }
  const Reply reply = Follow(
      SocketPath(), "kind=cli&name=airside&watch=console&tab=" + tab,
      [&](const Json& event) {
        if (event.FindString("type") == "console.message" &&
            event.FindString("tab") == tab) {
          Out((json ? event.Write() : ConsoleLine(event)) + "\n");
        }
        return true;
      });
  if (!reply.ok()) {
    Die(reply.message);
  }
  return 0;
}

int Body(const Parsed& p) {
  if (p.words.size() < 2) {
    Die("airside network body <id> [--request]", kExitUsage);
  }
  Json params = TabParams(CurrentTab(p));
  params.Set("id", Str(p.words[1]));
  if (p.Has("--request")) {
    params.Set("request", Json::Bool(true));
  }
  const Json body = Rpc("network.body", params);
  if (const Json* base64 = Field(body, "body_base64")) {
    Out(Base64Decode(base64->text()));
  } else {
    Out(body.FindString("body"));
  }
  if (const Json* truncated = Field(body, "truncated"); truncated && truncated->boolean()) {
    Err("airside: the body was cut at 10 MB\n");
  }
  return 0;
}

std::string EditsText(const Json& rule) {
  std::string text;
  for (const std::string& key : rule.keys()) {
    if (key == "id" || key == "url") {
      continue;
    }
    text += "  " + key + "=" + rule.Find(key)->Write();
  }
  return text;
}

int Rule(const Parsed& p) {
  const std::string tab = CurrentTab(p);
  if (p.words.size() >= 2 && p.words[1] == "rm") {
    // n_* are rules, b_* breakpoints; --all: every one of the tab's.
    if (p.Has("--all")) {
      Json params = TabParams(tab);
      params.Set("all", Json::Bool(true));
      Rpc("network.unrule", params);
      Rpc("network.unbreak", params);
      return 0;
    }
    if (p.words.size() < 3) {
      Die("airside network rule rm <id>|--all", kExitUsage);
    }
    Json params = TabParams(tab);
    params.Set("id", Str(p.words[2]));
    Rpc(p.words[2].starts_with("b_") ? "network.unbreak" : "network.unrule",
        params);
    return 0;
  }
  if (p.words.size() < 2) {
    Die("airside network rule <url> [--request] EDITS", kExitUsage);
  }
  Json params = TabParams(tab);
  params.Set("url", Str(p.words[1]));
  AddEdits(p, params, /*body_is_edit=*/true);
  Out(Rpc("network.rule", params).FindString("id") + "\n");
  return 0;
}

int Rules(const Parsed& p) {
  const std::string tab = CurrentTab(p);
  const bool json = p.Has("--json");
  for (const Json& rule : Rpc("network.rules", TabParams(tab)).items()) {
    Out(json ? rule.Write() + "\n"
             : rule.FindString("id") + "  " + rule.FindString("url") +
                   EditsText(rule) + "\n");
  }
  const Json breakpoints = Rpc("network.breakpoints", TabParams(tab));
  if (const Json* list = breakpoints.Find("breakpoints")) {
    for (const Json& b : list->items()) {
      Out(json ? b.Write() + "\n"
               : b.FindString("id") + "  " + b.FindString("url") + "  break at " +
                     b.FindString("stage") + "\n");
    }
  }
  if (const Json* held = breakpoints.Find("held"); held && !json) {
    for (const Json& h : held->items()) {
      Out("held  " + PausedLine(h) + "\n");
    }
  }
  return 0;
}

int Break(const Parsed& p) {
  if (p.words.size() < 2) {
    Die("airside network break <url> [--response]", kExitUsage);
  }
  Json params = TabParams(CurrentTab(p));
  params.Set("url", Str(p.words[1]));
  params.Set("stage", Str(p.Has("--response") ? "response" : "request"));
  Out(Rpc("network.break", params).FindString("id") + "\n");
  return 0;
}

int Wait(const Parsed& p) {
  Json params = TabParams(CurrentTab(p));
  if (p.Has("--timeout")) {
    params.Set("timeout_ms",
               Json::Number(static_cast<long long>(
                   atof(p.Value("--timeout").c_str()) * 1000)));
  }
  const Json paused = Rpc("network.wait", params, /*timeout_ms=*/-1);
  Out((p.Has("--json") ? paused.Write() : PausedLine(paused)) + "\n");
  return 0;
}

int Continue(const Parsed& p) {
  if (p.words.size() < 2) {
    Die("airside network continue <id> [EDITS]", kExitUsage);
  }
  Json params = TabParams(CurrentTab(p));
  params.Set("id", Str(p.words[1]));
  AddEdits(p, params, /*body_is_edit=*/true);
  Rpc("network.continue", params);
  return 0;
}

int Fetch(const Parsed& p) {
  if (p.words.size() < 2) {
    Die("airside network fetch <url> [-X M] [-H 'k: v'] [--body @file|-] "
        "[--like <id>] [EDITS]",
        kExitUsage);
  }
  Json params = TabParams(CurrentTab(p));
  params.Set("url", Str(p.words[1]));
  if (p.Has("-X")) {
    params.Set("method", Str(p.Value("-X")));
  }
  if (!p.request_headers.empty()) {
    Json headers = Json::Object();
    for (const std::string& h : p.request_headers) {
      auto [name, value] = Header(h);
      headers.Set(name, Str(value.value_or("")));
    }
    params.Set("request_headers", std::move(headers));
  }
  if (p.Has("--body")) {
    const std::string body = BodyFrom(p.Value("--body"));
    if (IsUtf8(body)) {
      params.Set("request_body", Str(body));
    } else {
      params.Set("request_body_base64", Str(Base64(body)));
    }
  }
  if (p.Has("--like")) {
    params.Set("like", Str(p.Value("--like")));
  }
  AddEdits(p, params, /*body_is_edit=*/false);
  // Its own timeout is a minute.
  const Json result = Rpc("network.fetch", params, RpcTimeoutMs() + 60000);
  if (p.Has("--json")) {
    Out(result.Write() + "\n");
    return 0;
  }
  if (const Json* base64 = Field(result, "body_base64")) {
    Out(Base64Decode(base64->text()));
  } else {
    Out(result.FindString("body"));
  }
  return 0;
}

}  // namespace

bool IsNetworkCommand(const std::string& command) {
  return command == "network" || command == "console" || command == "reload";
}

int NetworkCommand(const std::string& command,
                   const std::vector<std::string>& args) {
  const TabArgs taken = TakeTabs(command, args);
  if (!taken.error.empty()) {
    Die(taken.error, kExitApiError);
  }
  Parsed p = Parse(taken.rest);
  p.tab = taken.tabs.empty() ? std::string() : taken.tabs[0];
  // No server: on a Mac, Airside starts (it runs it), and the command goes
  // on.
  if (!IsSocket(SocketPath()) && !StartOnDemand()) {
    Err("airside: server not running (" + SocketPath() + ")\n");
    return kExitNoServer;
  }
  if (command == "console") {
    return Console(p);
  }
  if (command == "reload") {
    Json params = Json::Object();
    params.Set("id", Str(CurrentTab(p)));
    // It answers once the page has loaded, at most a minute later.
    const Json tab = Rpc("tab.reload", params, RpcTimeoutMs() + 60000);
    Out(tab.FindString("title") + "  " + tab.FindString("url") + "\n");
    return 0;
  }
  const std::string what = p.words.empty() ? std::string() : p.words[0];
  if (what.empty()) {
    return Log(p);
  }
  if (what == "body") {
    return Body(p);
  }
  if (what == "rule") {
    return Rule(p);
  }
  if (what == "rules") {
    return Rules(p);
  }
  if (what == "break") {
    return Break(p);
  }
  if (what == "wait") {
    return Wait(p);
  }
  if (what == "continue") {
    return Continue(p);
  }
  if (what == "fetch") {
    return Fetch(p);
  }
  Die("unknown: airside network " + what + " (airside help)", kExitUsage);
}

}  // namespace airside::cli
