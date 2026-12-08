// airside ls, open, click, type, eval, show ...: driving pages like a person,
// on the server's API (docs/api.md). Each person (AIRSIDE_PERSON) has a
// current tab, kept in <home>/cli-tab-<person>; the commands act on it.

#include <signal.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <initializer_list>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "airside/cli/commands.h"
#include "airside/cli/json.h"
#include "airside/cli/rpc.h"
#include "airside/cli/system.h"

namespace airside::cli {

const char kPageHelp[] =
    R"(  airside ls [--json]              the profiles and their tabs (* the current tab)
  airside open <url> [--profile=<name|id>] [--fresh]
                                  new tab; it becomes the current tab, in the agents' profile
                                  (Airside > Settings > Agents; Default unless changed), with its
                                  cookies and logins. --profile: in that profile instead (by id or
                                  name; a name not there yet makes a saved profile)
                                  --fresh: in a new temporary profile (no cookies), erased when
                                  its last tab closes; reuse it with --profile=<its id>
                                  --proxy=socks5://user:pass@host:port (or http://...): with --fresh,
                                  the profile's traffic (and WebRTC, with SOCKS5) leaves through it
  airside proxy [--profile=<name|id>] [<url> | --off | --check] [--json]
                                  a profile's proxy and where it exits (IP, country, time zone,
                                  whether the exit's OS matches); <url> sets it, --off removes it
                                  (direct), --check looks the exit up again. At any time, with
                                  tabs open: nothing goes on over the old route, and requests
                                  fail (never go direct) while the proxy can't be reached.
                                  Default: the current tab's profile, else the agents' profile
  airside view [<url> [open's options]]   the current tab (or <url>, opened as `open`
                                  does) in this terminal: the page drawn with kitty graphics,
                                  your mouse and keyboard on it; Ctrl+Q leaves (the tab stays)
                                  --ssh=<user@host>: a tab on that server, drawn here (frames
                                  come as JPEG over an SSH-forwarded socket)
  airside socket                   the server's socket path
  airside tab [<id>]               show / set the current tab
  airside close [--profile]        close the current tab; --profile: all its profile's tabs
                                  (a temporary profile is erased with its last tab)
  airside click <target> [--count=2] [--hold=1200] [--right] [--when=<css>]
                                  --when: wait on the target until <css> matches, then react
  airside hover <target>
  airside type <text>              into whatever has focus
  airside press <keys>             Enter, Tab, Shift+Tab, Meta+a (Control+a on Linux) ...
  airside scroll <dy> [--dx=N] [--at=<target>]    two-finger trackpad swipes
  airside pinch <scale> [--at=<target>]       trackpad pinch: 2 zooms in, 0.5 out
  airside drag <from> <to> [--hold=400]       --hold: long-press before moving
  airside draw <x,y> <x,y> ...     freehand stroke with the button held
  airside draw --loop=<x,y,r>      a loop around a point
  airside dialog                   what the page is asking a person (alert, confirm,
                                  prompt, "Leave site?"); nothing if it isn't
  airside dialog accept [<text>]   press OK / Leave / Upload / Continue (prompt() gets <text>;
                                  a passkey chooser gets the account name)
  airside dialog accept <file>...  pick files (or one folder) in a file chooser
  airside dialog accept <user> <password>   sign in (HTTP authentication)
  airside dialog accept [--remember]   open the app ("Open Zoom?"); --remember: Always allow
  airside dialog dismiss           press Cancel
  airside menu                     the open menu (a <select>'s, the context menu): its items,
                                  numbered; nothing if none is open
  airside menu <label> | #<n>      pick an item (by its label, or its number)
  airside menu dismiss             close it (Esc)
  airside select <target> <label>  click a <select> and pick <label> from its menu
  airside downloads [--json]       this profile's downloads (id, state, name, path)
  airside downloads wait [<id>] [--timeout=60]   until it (or the newest) is complete;
                                  prints where it is (exit 1 if it failed)
  airside downloads get <id> [<file>]   copy its file here (default: its name)
  airside downloads cancel <id>    stop it
  airside downloads send <id>      give it to the user (Airside saves it on their Mac)
  airside clipboard                what this profile copied last (its own clipboard,
                                  never the user's)
  airside clipboard set <text>     put <text> there (then Meta+v, or Control+v on Linux, pastes it)
  airside permission [allow [--once] | block | dismiss]
                                  the site's permission prompt ("wants to: Know your location")
  airside popups [open <id>]       pop-ups Chrome's blocker held back; open one
  airside pause | resume           hand the page to the person at its window, and back
                                  (input commands wait while they have it)
  airside own [--tab=<id>] [--request] [--client=<id|label>]
                                  for people, not agents: Airside (or that client) takes the
                                  tab: the person has the page there, and it fits their pane
                                  --request: only if no one has it, else when they let go
  airside disown [--tab=<id>] [--client=<id|label>]   give it up (its size stays)
  airside show <message> [--no-wait]   show the tab to the user (a card on screen);
                                  waits until they press Done (exit 0) or dismiss it (exit 1)
                                  --link [--ttl=15m]: also a one-time link to the tab that opens
                                  it on any device (their phone): prints the URL (send it to
                                  the user in the chat), then waits the same way
  airside share [<tab>] [--ttl=15m] [--uses=1] [--json]   a one-time link to the tab (default
                                  the current one) for the user, through their relay; prints it
  airside share ls [--json]        links that haven't ended
  airside share revoke <id>        end one now
  airside find <css>               where an element is (open shadow roots too)
  airside eval <js>                JavaScript in an isolated world (invisible to the page)
  airside shot <file.png>          screenshot of the viewport
  airside window | background      show the tab in a window / send it back

<target>: "x,y" (CSS px in the viewport) or "css=<selector>". Flags may go
anywhere; after a bare --, everything is a word (airside type -- --text).
AIRSIDE_PERSON (default "default"): who the hands belong to. Same name, same
person (hand size, speed, typing...), so input stays consistent. Airside
shows it as the agent's name (and colour) on the tabs it drives.
)";

namespace {

using Args = std::vector<std::string>;

[[noreturn]] void Die(std::string_view message, int code = 1) {
  Err("airside: " + std::string(message) + "\n");
  exit(code);
}

std::string Person() {
  const std::string person = Env("AIRSIDE_PERSON");
  return person.empty() ? "default" : person;
}

std::string TabFile() {
  return HomeDir() + "/cli-tab-" + Person();
}

// The words after the first `skip`.
Args Rest(const Args& args, size_t skip) {
  return Args(args.begin() + static_cast<long>(std::min(skip, args.size())),
              args.end());
}

// args[i], which the command needs.
const std::string& Need(const Args& args,
                        size_t i,
                        std::string_view command,
                        std::string_view what) {
  if (i >= args.size()) {
    Die(std::string(command) + " needs " + std::string(what) +
        " (airside help)");
  }
  return args[i];
}

// --name=value among `args`: its value, "1" for a bare --name, else `def`.
std::string Opt(const Args& args, std::string_view name, std::string def) {
  const std::string flag = "--" + std::string(name);
  for (const std::string& arg : args) {
    if (arg.starts_with(flag + "=")) {
      return arg.substr(flag.size() + 1);
    }
    if (arg == flag) {
      return "1";
    }
  }
  return def;
}

bool Flag(const Args& args, std::string_view name) {
  return Opt(args, name, "0") == "1";
}

// A value given as JSON (a number, mostly).
Json JsonArg(std::string_view text, std::string_view what) {
  std::optional<Json> json = Json::Parse(text);
  if (!json) {
    Die("invalid JSON for " + std::string(what) + ": " + std::string(text),
        kExitApiError);
  }
  return std::move(*json);
}

Json Str(std::string value) {
  return Json::String(std::move(value));
}

Json Object(std::initializer_list<std::pair<const char*, Json>> fields) {
  Json object = Json::Object();
  for (const auto& [key, value] : fields) {
    object.Set(key, value);
  }
  return object;
}

// What `jq -r` prints for `value`: a string as it is, anything else as JSON.
std::string Raw(const Json* value) {
  if (!value) {
    return "null";
  }
  return value->is_string() ? value->text() : value->Write();
}

// An id (a string, or a number's text); "" if absent.
std::string Id(const Json& object, std::string_view key = "id") {
  const Json* value = object.Find(key);
  return value && (value->is_string() || value->type() == Json::Type::kNumber)
             ? value->text()
             : std::string();
}

int RpcTimeoutMs() {
  const std::string text = Env("RPC_TIMEOUT");
  double seconds = 600;
  if (!text.empty()) {
    std::from_chars(std::to_address(text.cbegin()),
                    std::to_address(text.cend()), seconds);
  }
  return static_cast<int>(seconds * 1000);
}

// The call's result; on an error, says why and exits.
Json Rpc(std::string_view method, const Json& params, int timeout_ms = 0) {
  Reply reply = Call(SocketPath(), method, params,
                     timeout_ms > 0 ? timeout_ms : RpcTimeoutMs());
  switch (reply.status) {
    case Reply::Status::kOk:
      return std::move(reply.value);
    case Reply::Status::kError:
      Die(reply.message, kExitApiError);
    case Reply::Status::kNoServer:
      Die("server not running (" + SocketPath() + ")", kExitNoServer);
    case Reply::Status::kFailed:
      Die("no answer from the server");
  }
}

std::string CurrentTab() {
  std::optional<std::string> tab = ReadFile(TabFile());
  if (!tab) {
    Die("no current tab: airside open <url> first");
  }
  while (!tab->empty() && tab->back() == '\n') {
    tab->pop_back();
  }
  return *tab;
}

void SetCurrentTab(const std::string& tab) {
  if (!WriteFile(TabFile(), tab + "\n")) {
    Die("can't write " + TabFile());
  }
}

// The tab's entry in tab.list, or nullopt if it's gone.
std::optional<Json> TabInfo(const std::string& tab) {
  Json tabs = Rpc("tab.list", Json::Object());
  for (const Json& item : tabs.items()) {
    if (Id(item) == tab) {
      return item;
    }
  }
  return std::nullopt;
}

// Prints `value` as jq -c with `// empty` does: nothing if it's null or false.
void PrintUnlessEmpty(const Json* value) {
  if (value && !value->is_null() &&
      !(value->type() == Json::Type::kBool && !value->boolean())) {
    Out(value->Write() + "\n");
  }
}

std::string TwoDigits(int n) {
  return std::string(1, static_cast<char>('0' + n / 10)) +
         static_cast<char>('0' + n % 10);
}

// HHMMSS, local time.
std::string ClockTime() {
  const time_t now = time(nullptr);
  tm local = {};
  localtime_r(&now, &local);
  return TwoDigits(local.tm_hour) + TwoDigits(local.tm_min) +
         TwoDigits(local.tm_sec);
}

Json NumberJson(double value) {
  std::array<char, 64> buffer;
  const auto result =
      std::to_chars(std::to_address(buffer.begin()),
                    std::to_address(buffer.end()), value);
  return Json::Number(std::string(buffer.data(), result.ptr));
}

// "x,y" (or "x,y,r"): its numbers.
std::vector<Json> Numbers(std::string_view text) {
  std::vector<Json> numbers;
  while (true) {
    const size_t comma = text.find(',');
    const std::string_view part = text.substr(0, comma);
    std::optional<Json> number = Json::Parse(part);
    if (!number || number->type() != Json::Type::kNumber) {
      Die("not a number: \"" + std::string(part) + "\"", kExitApiError);
    }
    numbers.push_back(std::move(*number));
    if (comma == std::string_view::npos) {
      return numbers;
    }
    text.remove_prefix(comma + 1);
  }
}

// `path` with its folder resolved (symlinks too), as `cd <dir> && pwd -P`
// does; "" if the folder isn't there.
std::string AbsolutePath(std::string path) {
  while (path.size() > 1 && path.back() == '/') {
    path.pop_back();
  }
  const std::string dir = Realpath(Dirname(path));
  if (dir.empty()) {
    return std::string();
  }
  return (dir == "/" ? "" : dir) + "/" + Basename(path);
}

// Standard or URL-safe; padding and line breaks are skipped.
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
      continue;  // padding, line breaks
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

// ---- The commands ---------------------------------------------------------

// The id of the profile with id or name `name`, or "".
std::string FindProfileId(const std::string& name) {
  const Json profiles = Rpc("profile.list", Json::Object());
  for (const Json& item : profiles.items()) {
    if (Id(item) == name) {
      return name;
    }
  }
  for (const Json& item : profiles.items()) {
    if (item.FindString("name") == name) {
      return Id(item);
    }
  }
  return std::string();
}

// A new tab, which becomes the current one; its id.
std::string OpenTab(const Args& args) {
  const std::string& url = Need(args, 0, "open", "<url>");
  const Args rest = Rest(args, 1);
  if (!Opt(rest, "session", "").empty()) {
    Die("there are no sessions any more: --profile=<name> (or --fresh)");
  }
  const std::string name = Opt(rest, "profile", "");
  const std::string proxy = Opt(rest, "proxy", "");
  const bool fresh = Flag(rest, "fresh");
  Json profile;
  if (fresh) {
    // A new temporary profile, made with the tab.
    profile = Object(
        {{"temporary", Json::Bool(true)},
         {"name", Str((name.empty() ? "cli" : name) + "-" + ClockTime())}});
    if (!proxy.empty()) {
      profile.Set("proxy", Str(proxy));
    }
  } else if (!proxy.empty()) {
    Die("--proxy goes with --fresh (a saved profile's: airside proxy <url>)");
  } else if (!name.empty()) {
    std::string id = FindProfileId(name);
    if (id.empty()) {
      id = Id(Rpc("profile.create", Object({{"name", Str(name)}})));
    }
    profile = Str(id);
  }
  // No profile: the server opens it in the agents' profile.
  Json params = Object({{"url", Str(url)}, {"person", Str(Person())}});
  if (!profile.is_null()) {
    params.Set("profile", profile);
  }
  // Its hands are the agent's, named for people (its input names it too).
  const Json made = Rpc("tab.new", params);
  const std::string tab = Id(made);
  const std::string profile_id = Id(made, "profile");
  SetCurrentTab(tab);
  if (fresh) {
    // One temporary profile per job, not one per tab.
    Err("airside: opened in " + profile_id +
        ", a new temporary profile; open the job's other tabs there with "
        "--profile=" + profile_id + "\n");
  }
  // Wait for the page to load.
  for (int i = 0; i < 100; ++i) {
    const Json tabs =
        Rpc("tab.list", Object({{"profile", Str(profile_id)}}));
    bool loaded = false;
    for (const Json& item : tabs.items()) {
      if (Id(item) == tab) {
        const Json* loading = item.Find("loading");
        loaded = loading && loading->type() == Json::Type::kBool &&
                 !loading->boolean();
      }
    }
    if (loaded) {
      break;
    }
    SleepMs(200);
  }
  return tab;
}

// Prints a profile's proxy and exit, with what doesn't match its install.
void PrintProxy(const Json& profile) {
  const std::string proxy = profile.FindString("proxy");
  const std::string warning = profile.FindString("warning");
  Out(Id(profile) + "  " + profile.FindString("name") + "  " +
      (proxy.empty() ? std::string("direct (no proxy)") : "proxy " + proxy) +
      "\n");
  if (!warning.empty()) {
    Out("problem: " + warning + "\n");
  }
  const Json* exit = profile.Find("exit");
  if (proxy.empty() || !warning.empty()) {
    return;
  }
  if (!exit || !exit->is_object()) {
    Out("exit: not known yet (airside proxy --check)\n");
    return;
  }
  const std::string zone = exit->FindString("timezone");
  const std::string os = exit->FindString("os");
  Out("exit " + exit->FindString("ip") + "  " + exit->FindString("country") +
      "  " + zone + "  OS " + (os.empty() ? std::string("unknown") : os) +
      "\n");
  auto is_false = [&](std::string_view key) {
    const Json* value = exit->Find(key);
    return value && value->type() == Json::Type::kBool && !value->boolean();
  };
  const Json* install = profile.Find("install");
  if (is_false("timezone_matches")) {
    const std::string own = install ? install->FindString("timezone") : "";
    Out("warning: the exit is in " + zone + ", but this profile's clock is " +
        (own.empty() ? std::string("this machine's") : own) +
        " (it keeps its own time zone and languages); sites can see the "
        "difference\n");
  }
  if (is_false("country_matches")) {
    Out("warning: the exit is in " + exit->FindString("country") +
        ", but this profile's region is " +
        (install ? install->FindString("region") : std::string()) + "\n");
  }
  if (is_false("os_matches")) {
    Out("warning: the exit's device runs " +
        (os.empty() ? std::string("another OS") : os) +
        ": sites can tell its connections don't come from this machine's "
        "OS\n");
  }
}

// airside proxy: a profile's proxy (and exit), set, removed or checked.
int Proxy(const Args& args) {
  const std::string name = Opt(args, "profile", "");
  std::string id;
  if (!name.empty()) {
    id = FindProfileId(name);
    if (id.empty()) {
      Die("no profile " + name + " (airside ls)");
    }
  } else if (std::optional<std::string> file = ReadFile(TabFile())) {
    std::string tab = *file;
    while (!tab.empty() && tab.back() == '\n') {
      tab.pop_back();
    }
    if (std::optional<Json> info = TabInfo(tab)) {
      id = Id(*info, "profile");
    }
  }
  if (id.empty()) {
    // The agents' profile; a browser profile is copied first.
    const Json settings = Rpc("server.settings", Json::Object());
    const Json* agents = settings.Find("agents_profile");
    if (agents && agents->is_string()) {
      id = agents->text();
    } else if (agents && agents->is_object()) {
      id = Id(Rpc("profile.create", Object({{"from", *agents}}), 600000));
    } else {
      Die("no profile: --profile=<name|id>");
    }
  }
  constexpr int kTimeoutMs = 120000;
  Json profile;
  const std::string url = args.empty() || args[0].starts_with("--")
                              ? std::string()
                              : args[0];
  if (!url.empty() || Flag(args, "off")) {
    profile = Rpc("profile.set_proxy",
                  Object({{"id", Str(id)},
                          {"proxy", url.empty() ? Json() : Str(url)},
                          {"wait", Json::Bool(true)}}),
                  kTimeoutMs);
  } else {
    if (Flag(args, "check")) {
      Rpc("profile.check_proxy", Object({{"id", Str(id)}}), kTimeoutMs);
    }
    for (const Json& item : Rpc("profile.list", Json::Object()).items()) {
      if (Id(item) == id) {
        profile = item;
      }
    }
  }
  if (Flag(args, "json")) {
    Out(profile.Write(/*pretty=*/true) + "\n");
    return 0;
  }
  PrintProxy(profile);
  // Set, but it doesn't work (yet): say so in the exit code too.
  return profile.FindString("warning").empty() ? 0 : 1;
}

// airside ls: the profiles, each with its tabs, as a person sees them.
int List(const Args& args) {
  const Json profiles = Rpc("profile.list", Json::Object());
  const Json tabs = Rpc("tab.list", Json::Object());
  const std::optional<std::string> current_file = ReadFile(TabFile());
  std::string current = current_file.value_or("");
  while (!current.empty() && current.back() == '\n') {
    current.pop_back();
  }
  auto find_tab = [&](const std::string& id) -> const Json* {
    for (const Json& tab : tabs.items()) {
      if (Id(tab) == id) {
        return &tab;
      }
    }
    return nullptr;
  };
  if (Flag(args, "json")) {
    Json list = Json::Array();
    for (Json profile : profiles.items()) {
      Json its = Json::Array();
      if (const Json* ids = profile.Find("tab_ids")) {
        for (const Json& id : ids->items()) {
          if (const Json* tab = find_tab(id.text())) {
            its.Append(*tab);
          }
        }
      }
      profile.Set("tabs", std::move(its));
      list.Append(std::move(profile));
    }
    Out(list.Write(/*pretty=*/true) + "\n");
    return 0;
  }
  for (const Json& profile : profiles.items()) {
    std::string line = Id(profile) + "  " + profile.FindString("name");
    const Json* temporary = profile.Find("temporary");
    if (temporary && temporary->boolean()) {
      line += "  (temporary)";
    }
    if (const std::string proxy = profile.FindString("proxy"); !proxy.empty()) {
      line += "  proxy " + proxy;
      if (const Json* exit = profile.Find("exit"); exit && exit->is_object()) {
        line += " (exit " + exit->FindString("country") + ")";
      }
    }
    Out(line + "\n");
    if (const Json* ids = profile.Find("tab_ids")) {
      for (const Json& id : ids->items()) {
        const Json* tab = find_tab(id.text());
        if (!tab) {
          continue;
        }
        const std::string title = tab->FindString("title");
        Out(std::string(id.text() == current ? "* " : "  ") + id.text() +
            "  " + (title.empty() ? std::string("(untitled)") : title) +
            "  " + tab->FindString("url") + "\n");
      }
    }
  }
  return 0;
}

int Close(const Args& args) {
  const std::string tab = CurrentTab();
  if (Flag(args, "session")) {
    Die("there are no sessions any more: close --profile");
  }
  if (Flag(args, "profile")) {
    std::optional<Json> info = TabInfo(tab);
    const std::string profile = info ? Id(*info, "profile") : "";
    if (profile.empty()) {
      Die("tab " + tab + " is gone");
    }
    Rpc("profile.close", Object({{"id", Str(profile)}}));
  } else {
    Rpc("tab.close", Object({{"id", Str(tab)}}));
  }
  RemoveFile(TabFile());
  return 0;
}

int Click(const Args& args) {
  const std::string& target = Need(args, 0, "click", "<target>");
  const Args rest = Rest(args, 1);
  Rpc("input.click",
      Object({{"tab", Str(CurrentTab())},
              {"target", Str(target)},
              {"count", JsonArg(Opt(rest, "count", "1"), "--count")},
              {"hold_ms", JsonArg(Opt(rest, "hold", "0"), "--hold")},
              {"button", Str(Flag(rest, "right") ? "right" : "left")},
              {"when", Str(Opt(rest, "when", ""))},
              {"person", Str(Person())}}));
  return 0;
}

int Scroll(const Args& args) {
  const std::string& dy = Need(args, 0, "scroll", "<dy>");
  const Args rest = Rest(args, 1);
  Rpc("input.scroll",
      Object({{"tab", Str(CurrentTab())},
              {"dy", JsonArg(dy, "<dy>")},
              {"dx", JsonArg(Opt(rest, "dx", "0"), "--dx")},
              {"at", Str(Opt(rest, "at", ""))},
              {"person", Str(Person())}}));
  return 0;
}

int Drag(const Args& args) {
  const std::string& from = Need(args, 0, "drag", "<from>");
  const std::string& to = Need(args, 1, "drag", "<to>");
  const Args rest = Rest(args, 2);
  Rpc("input.drag",
      Object({{"tab", Str(CurrentTab())},
              {"from", Str(from)},
              {"to", Str(to)},
              {"hold_ms", JsonArg(Opt(rest, "hold", "0"), "--hold")},
              {"person", Str(Person())}}));
  return 0;
}

int Pinch(const Args& args) {
  const std::string& scale = Need(args, 0, "pinch", "<scale>");
  const Args rest = Rest(args, 1);
  Rpc("input.pinch", Object({{"tab", Str(CurrentTab())},
                             {"scale", JsonArg(scale, "<scale>")},
                             {"at", Str(Opt(rest, "at", ""))},
                             {"person", Str(Person())}}));
  return 0;
}

int Draw(const Args& args) {
  Json points = Json::Array();
  const std::string loop = Opt(args, "loop", "");
  if (!loop.empty()) {
    // A loop drawn by hand: starts on the right, a bit more than one turn.
    const std::vector<Json> numbers = Numbers(loop);
    if (numbers.size() < 3) {
      Die("--loop=<x,y,r>", kExitApiError);
    }
    const double x = numbers[0].number();
    const double y = numbers[1].number();
    const double r = numbers[2].number();
    for (int i = 0; i < 15; ++i) {
      const double a = i / 12.0 * 2 * 3.14159 + 0.3;
      Json point = Json::Array();
      point.Append(NumberJson(x + r * std::cos(a) * 1.15));
      point.Append(NumberJson(y + r * std::sin(a)));
      points.Append(std::move(point));
    }
  } else {
    for (const std::string& arg : args) {
      if (arg.empty()) {
        continue;
      }
      Json point = Json::Array();
      for (Json& number : Numbers(arg)) {
        point.Append(std::move(number));
      }
      points.Append(std::move(point));
    }
  }
  Rpc("input.draw", Object({{"tab", Str(CurrentTab())},
                            {"points", points},
                            {"person", Str(Person())}}));
  return 0;
}

int Permission(const Args& args) {
  const std::string tab = CurrentTab();
  const std::string what = args.empty() ? "" : args[0];
  if (what.empty()) {
    if (std::optional<Json> info = TabInfo(tab)) {
      PrintUnlessEmpty(info->Find("permission_prompt"));
    }
    return 0;
  }
  std::string decision;
  if (what == "allow") {
    decision = Flag(args, "once") ? "allow_once" : "allow";
  } else if (what == "block" || what == "dismiss") {
    decision = what;
  } else {
    Die("airside permission [allow [--once] | block | dismiss]");
  }
  Rpc("tab.permission",
      Object({{"tab", Str(tab)}, {"decision", Str(decision)}}));
  return 0;
}

int Popups(const Args& args) {
  const std::string tab = CurrentTab();
  const std::string what = args.empty() ? "" : args[0];
  if (what.empty()) {
    if (std::optional<Json> info = TabInfo(tab)) {
      if (const Json* popups = info->Find("blocked_popups")) {
        for (const Json& popup : popups->items()) {
          Out(popup.Write() + "\n");
        }
      }
    }
    return 0;
  }
  if (what != "open") {
    Die("airside popups [open <id>]");
  }
  const std::string& id = Need(args, 1, "popups open", "<id>");
  Rpc("tab.open_popup",
      Object({{"tab", Str(tab)}, {"id", JsonArg(id, "<id>")}}));
  return 0;
}

int Dialog(const Args& args) {
  const std::string tab = CurrentTab();
  const std::string what = args.empty() ? "" : args[0];
  if (what.empty()) {
    if (std::optional<Json> info = TabInfo(tab)) {
      PrintUnlessEmpty(info->Find("dialog"));
    }
    return 0;
  }
  if (what == "dismiss") {
    Rpc("tab.dialog", Object({{"tab", Str(tab)}, {"accept", Json::Bool(false)}}));
    return 0;
  }
  if (what != "accept") {
    Die("airside dialog [accept [<text>] | dismiss]");
  }
  const Args rest = Rest(args, 1);
  std::string kind;
  if (std::optional<Json> info = TabInfo(tab)) {
    if (const Json* dialog = info->Find("dialog"); dialog && dialog->is_object()) {
      kind = dialog->FindString("kind");
    }
  }
  Json params = Object({{"tab", Str(tab)}, {"accept", Json::Bool(true)}});
  if (kind == "file") {
    // Paths of the files (or the folder) to pick.
    Json files = Json::Array();
    for (const std::string& file : rest) {
      const std::string path = AbsolutePath(file);
      if (path.empty()) {
        Die(Dirname(file) + ": no such folder");
      }
      files.Append(Str(path));
    }
    params.Set("files", std::move(files));
  } else if (kind == "protocol") {
    params.Set("remember", Json::Bool(Flag(rest, "remember")));
  } else if (kind == "auth") {
    if (rest.size() != 2) {
      Die("airside dialog accept <username> <password>");
    }
    params.Set("username", Str(rest[0]));
    params.Set("password", Str(rest[1]));
  } else if (!rest.empty()) {
    params.Set("text", Str(rest[0]));
  }
  Rpc("tab.dialog", params);
  return 0;
}

// The tab's open menu (Tab.menu), or null.
std::optional<Json> OpenMenu(const std::string& tab) {
  std::optional<Json> info = TabInfo(tab);
  const Json* menu = info ? info->Find("menu") : nullptr;
  if (!menu || !menu->is_object()) {
    return std::nullopt;
  }
  return *menu;
}

// Picks `what` ("#3", a label, or "dismiss") from the tab's open menu.
void PickFromMenu(const std::string& tab, const std::string& what) {
  Json params = Object({{"tab", Str(tab)}});
  if (what == "dismiss") {
    params.Set("dismiss", Json::Bool(true));
  } else if (what.size() > 1 && what[0] == '#') {
    params.Set("index", JsonArg(what.substr(1), "#<n>"));
  } else {
    params.Set("label", Str(what));
  }
  Rpc("tab.menu", params);
}

int Menu(const Args& args) {
  const std::string tab = CurrentTab();
  if (!args.empty()) {
    PickFromMenu(tab, args[0]);
    return 0;
  }
  std::optional<Json> menu = OpenMenu(tab);
  if (!menu) {
    return 0;
  }
  // "#  label", the chosen one ticked, what can't be picked in brackets.
  int n = 0;
  for (const Json& item : menu->Find("items")->items()) {
    const std::string type = item.FindString("type");
    const std::string number = "#" + std::to_string(n++);
    if (type == "separator") {
      Out(number + "  ----\n");
      continue;
    }
    const Json* enabled = item.Find("enabled");
    const Json* checked = item.Find("checked");
    const bool can = enabled && enabled->boolean() && type != "group";
    std::string label = item.FindString("label");
    while (!label.empty() && label.front() == ' ') {
      label.erase(0, 1);
    }
    Out(number + (checked && checked->boolean() ? " ✓ " : "   ") +
        (can ? label : "[" + label + "]") + "\n");
  }
  return 0;
}

int Select(const Args& args) {
  const std::string& target = Need(args, 0, "select", "<target>");
  const std::string& label = Need(args, 1, "select", "<label>");
  const std::string tab = CurrentTab();
  Rpc("input.click", Object({{"tab", Str(tab)},
                             {"target", Str(target)},
                             {"person", Str(Person())}}));
  // The menu opens as the click lands.
  for (int i = 0; i < 30; ++i) {
    if (OpenMenu(tab)) {
      PickFromMenu(tab, label);
      return 0;
    }
    SleepMs(100);
  }
  Die("no menu opened (is " + target + " a <select>?)");
}

// The current tab's profile.
std::string Profile() {
  const std::string tab = CurrentTab();
  std::optional<Json> info = TabInfo(tab);
  const std::string profile = info ? Id(*info, "profile") : "";
  if (profile.empty()) {
    Die("tab " + tab + " is gone");
  }
  return profile;
}

int Downloads(const Args& args) {
  const std::string what = args.empty() || args[0].starts_with("--")
                               ? std::string()
                               : args[0];
  if (what.empty()) {
    const Json list =
        Rpc("download.list", Object({{"profile", Str(Profile())}}));
    if (Flag(args, "json")) {
      Out(list.Write() + "\n");
      return 0;
    }
    for (const Json& d : list.items()) {
      const std::string path = d.FindString("path");
      Out(Id(d) + "  " + d.FindString("state") + "  " +
          d.FindString("filename") + (path.empty() ? "" : "  " + path) +
          "\n");
    }
    return 0;
  }
  if (what == "cancel" || what == "send") {
    const std::string& id = Need(args, 1, "downloads " + what, "<id>");
    Rpc("download." + what, Object({{"id", Str(id)}}));
    return 0;
  }
  if (what == "get") {
    const std::string& id = Need(args, 1, "downloads get", "<id>");
    std::string body;
    Reply reply = Fetch(SocketPath(), "/download/" + id, RpcTimeoutMs(), &body);
    if (!reply.ok()) {
      Die(reply.status == Reply::Status::kError
              ? "download " + id + " isn't complete (or there's none)"
              : reply.message,
          kExitApiError);
    }
    std::string file = args.size() > 2 ? args[2] : "";
    if (file.empty()) {
      const Json list = Rpc("download.list", Json::Object());
      for (const Json& d : list.items()) {
        if (Id(d) == id) {
          file = Basename(d.FindString("path"));
        }
      }
    }
    if (file.empty() || !OverwriteFile(file, body)) {
      Die("can't write " + (file.empty() ? std::string("the file") : file));
    }
    Out(file + "\n");
    return 0;
  }
  if (what != "wait") {
    Die("airside downloads [wait [<id>] | get <id> [<file>] | cancel <id> | "
        "send <id>]");
  }
  // The given download, or the profile's newest (one that starts while we
  // wait, if there's none).
  const Args rest = Rest(args, 1);
  std::string id = !rest.empty() && !rest[0].starts_with("--") ? rest[0] : "";
  const std::string profile = Profile();
  const int timeout_ms =
      static_cast<int>(JsonArg(Opt(rest, "timeout", "60"), "--timeout")
                           .number() *
                       1000);
  for (int waited = 0; waited <= timeout_ms; waited += 200) {
    const Json list =
        Rpc("download.list", Object({{"profile", Str(profile)}}));
    const Json* found = nullptr;
    for (const Json& d : list.items()) {
      if (id.empty() ? true : Id(d) == id) {
        found = &d;  // the newest, if no id
      }
    }
    if (found) {
      const std::string state = found->FindString("state");
      if (state == "complete") {
        Out(found->FindString("path") + "\n");
        return 0;
      }
      if (state == "cancelled" || state == "interrupted") {
        Err("airside: download " + Id(*found) + " " + state +
            (found->FindString("error").empty()
                 ? ""
                 : " (" + found->FindString("error") + ")") +
            "\n");
        return 1;
      }
    }
    SleepMs(200);
  }
  Die("no download completed in time", 1);
}

int Clipboard(const Args& args) {
  const std::string tab = CurrentTab();
  if (!args.empty()) {
    if (args[0] != "set") {
      Die("airside clipboard [set <text>]");
    }
    const std::string& text = Need(args, 1, "clipboard set", "<text>");
    Rpc("clipboard.write", Object({{"tab", Str(tab)}, {"text", Str(text)}}));
    return 0;
  }
  const Json copied = Rpc("clipboard.read", Object({{"tab", Str(tab)}}));
  const std::string text = copied.FindString("text");
  Out(text + (text.empty() || text.back() == '\n' ? "" : "\n"));
  return 0;
}

int Control(bool pause) {
  const Json result =
      Rpc("tab.control",
          Object({{"tab", Str(CurrentTab())}, {"paused", Json::Bool(pause)}}));
  Out(Raw(result.Find("control")) + "\n");
  return 0;
}

// airside own | disown: a client (Airside, by default) takes the tab or
// gives it up; prints who owns it now.
int Own(bool own, const Args& args) {
  const std::string tab = Opt(args, "tab", "");
  const std::string client = Opt(args, "client", "");
  Json params = Object({{"tab", Str(tab.empty() || tab == "1" ? CurrentTab()
                                                               : tab)}});
  if (!client.empty() && client != "1") {
    params.Set("client", Str(client));
  }
  if (own && Flag(args, "request")) {
    params.Set("mode", Str("request"));
  }
  const Json result = Rpc(own ? "tab.own" : "tab.disown", params);
  const Json* owner = result.Find("owner");
  const Json* label = owner ? owner->Find("label") : nullptr;
  Out((label ? Raw(label) + " (" + Raw(owner->Find("client")) + ")"
             : std::string("no one")) +
      "\n");
  return 0;
}

// Whether a connected client can do `what` (docs/api.md, "Clients").
bool AnyClientCan(std::string_view what) {
  const Json clients = Rpc("client.list", Json::Object());
  for (const Json& client : clients.items()) {
    if (const Json* can = client.Find("can")) {
      for (const Json& item : can->items()) {
        if (item.text() == what) {
          return true;
        }
      }
    }
  }
  return false;
}

// "15m", "90s", "2h", "900" → seconds; dies if it isn't one.
int Duration(const std::string& text) {
  int value = 0;
  const auto [end, error] = std::from_chars(
      std::to_address(text.cbegin()), std::to_address(text.cend()), value);
  const std::string unit(end, std::to_address(text.cend()));
  const int scale = unit.empty() || unit == "s"     ? 1
                    : unit == "m" || unit == "min" ? 60
                    : unit == "h"                  ? 3600
                                                   : 0;
  if (error != std::errc() || value <= 0 || scale == 0) {
    Die("bad duration " + text + " (15m, 90s, 1h)", kExitUsage);
  }
  return value * scale;
}

// The link options of show --link and share: {ttl, uses}.
Json LinkOptions(const Args& args) {
  Json link = Json::Object();
  if (const std::string ttl = Opt(args, "ttl", ""); !ttl.empty()) {
    link.Set("ttl", Json::Number(Duration(ttl)));
  }
  if (const std::string uses = Opt(args, "uses", ""); !uses.empty()) {
    link.Set("uses", JsonArg(uses, "--uses"));
  }
  return link;
}

// "expires in 15m 0s" for a link.
std::string Expires(const Json& share) {
  const Json* expires = share.Find("expires");
  if (!expires) {
    return std::string();
  }
  const long long left = static_cast<long long>(expires->number()) -
                         static_cast<long long>(time(nullptr));
  return left > 0 ? "expires in " + FormatDuration(left) : "expired";
}

// airside show <message> --link: the show, and a link to it.
int ShowLink(const std::string& message, const Args& args, bool wait) {
  Json params = Object({{"tab", Str(CurrentTab())},
                        {"message", Str(message)},
                        {"wait", Json::Bool(false)}});
  params.Set("link", LinkOptions(args));
  const Json show = Rpc("tab.show", params);
  const Json* link = show.Find("link");
  if (!link) {
    Die("the server made no link");
  }
  Out(link->FindString("url") + "\n");
  Err("airside: a one-time link (" + Expires(*link) +
      "): it opens this tab on the user's phone or any computer. Send it "
      "to them" +
      (wait ? "; waiting for Done…" : "") + "\n");
  if (const Json* warning = link->Find("warning")) {
    Err("airside: " + warning->text() + "\n");
  }
  if (!wait) {
    return 0;
  }
  const Json result = Rpc("show.wait", Object({{"id", Str(Id(show))}}),
                          /*timeout_ms=*/86400 * 1000);
  const std::string outcome = Raw(result.Find("outcome"));
  Out(outcome + "\n");
  return outcome == "done" ? 0 : 1;
}

// airside share [<tab>] | ls | revoke <id>
int Share(const Args& args) {
  const bool json = Flag(args, "json");
  const std::string first =
      args.empty() || args[0].starts_with("--") ? std::string() : args[0];
  if (first == "ls") {
    const Json shares = Rpc("share.list", Json::Object());
    if (json) {
      Out(shares.Write(true) + "\n");
      return 0;
    }
    if (shares.items().empty()) {
      Out("No links.\n");
    }
    for (const Json& share : shares.items()) {
      Out(Id(share) + "  " + Raw(share.Find("tab_id")) + "  " +
          Raw(share.Find("state")) + "  " + Expires(share) + "  " +
          share.FindString("url") + "\n");
    }
    return 0;
  }
  if (first == "revoke") {
    Rpc("share.revoke",
        Object({{"id", Str(Need(args, 1, "share revoke", "<id>"))}}));
    return 0;
  }
  Json params = LinkOptions(args);
  params.Set("tab", Str(first.empty() ? CurrentTab() : first));
  const Json share = Rpc("share.create", params);
  if (json) {
    Out(share.Write(true) + "\n");
    return 0;
  }
  Out(share.FindString("url") + "\n");
  Err("airside: a one-time link to " + Raw(share.Find("tab_id")) + " (" +
      Expires(share) + ", id " + Id(share) +
      "): the first browser to open it is the only one that can\n");
  if (const Json* warning = share.Find("warning")) {
    Err("airside: " + warning->text() + "\n");
  }
  return 0;
}

int Show(const Args& args) {
  const std::string& message = Need(args, 0, "show", "<message>");
  const bool wait = !Flag(Rest(args, 1), "no-wait");
  if (Flag(Rest(args, 1), "link")) {
    return ShowLink(message, Rest(args, 1), wait);
  }
  if (wait && !AnyClientCan("show_tab")) {
    Err("airside: no client can show tabs now (is Airside running?); "
        "the card waits for one\n");
  }
  const Json result = Rpc("tab.show",
                          Object({{"tab", Str(CurrentTab())},
                                  {"message", Str(message)},
                                  {"wait", Json::Bool(wait)}}),
                          /*timeout_ms=*/86400 * 1000);
  if (!wait) {
    Out(Raw(result.Find("id")) + "\n");
    return 0;
  }
  const std::string outcome = Raw(result.Find("outcome"));
  Out(outcome + "\n");
  return outcome == "done" ? 0 : 1;
}

int Find(const Args& args) {
  const std::string script =
      "(() => { const sel = " + Quote(Need(args, 0, "find", "<css>")) +
      "; const find = r => { const e = r.querySelector(sel); if (e) return e; "
      "for (const n of r.querySelectorAll(\"*\")) if (n.shadowRoot) { const f "
      "= find(n.shadowRoot); if (f) return f; } return null; }; const e = "
      "find(document); if (!e) return null; const b = "
      "e.getBoundingClientRect(); return {x: Math.round(b.left + b.width / "
      "2), y: Math.round(b.top + b.height / 2), w: Math.round(b.width), h: "
      "Math.round(b.height), inView: b.bottom > 0 && b.top < innerHeight}; "
      "})()";
  Out(Rpc("tab.eval", Object({{"tab", Str(CurrentTab())},
                              {"js", Str(script)},
                              {"person", Str(Person())}}))
          .Write() +
      "\n");
  return 0;
}

int Eval(const Args& args) {
  const std::string& js = Need(args, 0, "eval", "<js>");
  Out(Rpc("tab.eval", Object({{"tab", Str(CurrentTab())},
                              {"js", Str(js)},
                              {"person", Str(Person())}}))
          .Write() +
      "\n");
  return 0;
}

int Shot(const Args& args) {
  const std::string& file = Need(args, 0, "shot", "<file.png>");
  const Json result =
      Rpc("tab.screenshot", Object({{"tab", Str(CurrentTab())}}));
  if (!OverwriteFile(file, Base64Decode(result.FindString("png")))) {
    Die("can't write " + file);
  }
  Out(file + "\n");
  return 0;
}

// Input with one word and the person: hover, type, press.
int Input(std::string_view method,
          std::string_view command,
          const char* key,
          std::string_view what,
          const Args& args) {
  const std::string& value = Need(args, 0, command, what);
  Rpc(method, Object({{"tab", Str(CurrentTab())},
                      {key, Str(value)},
                      {"person", Str(Person())}}));
  return 0;
}

// ---- airside view ----------------------------------------------------------

std::string FindViewer() {
  if (std::string viewer = Env("AIRSIDE_VIEW"); !viewer.empty()) {
    return viewer;
  }
  // Beside this binary: Airside Server.app/Contents/MacOS on a Mac, the build dir on
  // Linux. Then beside Airside Server.app (an older out/Release).
  const std::string exe_dir = Dirname(ExePath());
  for (const std::string& viewer :
       {exe_dir + "/airside-view",
        Dirname(Dirname(Dirname(exe_dir))) + "/airside-view"}) {
    if (IsExecutable(viewer)) {
      return viewer;
    }
  }
  if (std::string viewer = FindInPath("airside-view"); !viewer.empty()) {
    return viewer;
  }
  Die("airside-view not found (set AIRSIDE_VIEW)");
}

// `text` as one word for a remote shell.
std::string ShellQuote(std::string_view text) {
  std::string out = "'";
  for (const char c : text) {
    if (c == '\'') {
      out += "'\\''";
    } else {
      out += c;
    }
  }
  return out + "'";
}

// The ssh forwarder and its local socket, for the signal handler.
pid_t g_forwarder = 0;
std::array<char, 1024> g_forwarded_socket = {};

void StopForwarder() {
  if (g_forwarder > 0) {
    kill(g_forwarder, SIGTERM);
  }
  unlink(g_forwarded_socket.data());
}

void OnSignal(int signal) {
  StopForwarder();
  _exit(128 + signal);
}

// Runs `command` on `host`; its output without trailing line breaks, or
// nullopt if it failed.
std::optional<std::string> Ssh(const std::string& ssh,
                               const std::string& host,
                               const std::string& command) {
  std::string out;
  if (RunCapture({ssh, host, command}, &out, /*quiet=*/false) != 0) {
    return std::nullopt;
  }
  while (!out.empty() && (out.back() == '\n' || out.back() == '\r')) {
    out.pop_back();
  }
  return out;
}

// airside view ... --ssh=<host>: the server is remote; nothing here needs a
// local one. The viewer runs here (the terminal gets its pixels locally) and
// reaches the remote server's socket through ssh -L.
int ViewRemote(const std::string& host, const Args& args) {
  const std::string ssh = FindInPath("ssh");
  if (ssh.empty()) {
    Die("ssh not found");
  }
  std::string remote_args;
  for (const std::string& arg : args) {
    if (!arg.starts_with("--ssh=")) {
      remote_args += " " + ShellQuote(arg);
    }
  }
  std::optional<std::string> tab;
  if (!remote_args.empty()) {
    // Opened as its own person, so an agent's current tab there stays its
    // own.
    if (!Ssh(ssh, host, "AIRSIDE_PERSON=view airside open" + remote_args)) {
      Die("couldn't open it on " + host);
    }
    tab = Ssh(ssh, host, "AIRSIDE_PERSON=view airside tab");
    if (!tab) {
      exit(1);
    }
  } else {
    tab = Ssh(ssh, host, "airside tab");
    if (!tab) {
      Die("no current tab on " + host);
    }
  }
  const std::optional<std::string> remote_socket =
      Ssh(ssh, host, "airside socket");
  if (!remote_socket) {
    Die("no airside on " + host);
  }
  std::string temp = Env("TMPDIR");
  while (!temp.empty() && temp.back() == '/') {
    temp.pop_back();
  }
  const std::string socket = (temp.empty() ? "/tmp" : temp) +
                             "/airside-view-" + std::to_string(getpid()) +
                             ".sock";
  if (socket.size() >= g_forwarded_socket.size()) {
    Die("the socket path is too long: " + socket);
  }
  std::ranges::copy(socket, g_forwarded_socket.begin());

  // In the background, deaf to Ctrl+C as a shell's `&` is; it's stopped
  // when we're done (or interrupted).
  signal(SIGINT, SIG_IGN);
  signal(SIGQUIT, SIG_IGN);
  g_forwarder = StartProcess(
      {ssh, "-N", "-o", "ExitOnForwardFailure=yes", "-o",
       "StreamLocalBindUnlink=yes", "-L", socket + ":" + *remote_socket, host});
  signal(SIGQUIT, SIG_DFL);
  signal(SIGINT, OnSignal);
  signal(SIGTERM, OnSignal);
  signal(SIGHUP, OnSignal);
  for (int i = 0; i < 100 && !IsSocket(socket); ++i) {
    SleepMs(100);
  }
  if (!IsSocket(socket)) {
    StopForwarder();
    Die("couldn't forward " + host + "'s socket");
  }
  const int code =
      Run({FindViewer(), "--socket", socket, "--jpeg=80", "--window=4", *tab});
  StopForwarder();
  return code < 0 ? 1 : code;
}

int View(const Args& args) {
  if (!args.empty()) {
    OpenTab(args);
  }
  const std::string viewer = FindViewer();
  Exec({viewer, "--socket", SocketPath(), CurrentTab()});
  Die("can't run " + viewer);
}

}  // namespace

int PageCommand(const std::string& command,
                const std::vector<std::string>& given) {
  // Flags may come anywhere (`open --profile=x <url>`): the commands read
  // their words first, so the flags go after them, in order. After a bare
  // "--", everything is a word (`type -- --text`).
  Args args;
  Args flags;
  bool words_only = false;
  for (const std::string& arg : given) {
    if (words_only || !arg.starts_with("--")) {
      args.push_back(arg);
    } else if (arg == "--") {
      words_only = true;
    } else {
      flags.push_back(arg);
    }
  }
  args.insert(args.end(), flags.begin(), flags.end());
  if (command == "view") {
    const std::string host = Opt(args, "ssh", "");
    if (!host.empty() && host != "1") {
      return ViewRemote(host, args);
    }
  }
  if (!IsSocket(SocketPath())) {
    Err("airside: server not running (" + SocketPath() + ")\n");
    return kExitNoServer;
  }
  if (command == "ls") {
    return List(args);
  } else if (command == "open") {
    Out(OpenTab(args) + "\n");
    return 0;
  } else if (command == "proxy") {
    return Proxy(args);
  } else if (command == "view") {
    return View(args);
  } else if (command == "socket") {
    Out(SocketPath() + "\n");
    return 0;
  } else if (command == "tab") {
    if (!args.empty()) {
      SetCurrentTab(args[0]);
    }
    Out(CurrentTab() + "\n");
    return 0;
  } else if (command == "close") {
    return Close(args);
  } else if (command == "click") {
    return Click(args);
  } else if (command == "hover") {
    return Input("input.hover", command, "target", "<target>", args);
  } else if (command == "type") {
    return Input("input.type", command, "text", "<text>", args);
  } else if (command == "press") {
    return Input("input.press", command, "keys", "<keys>", args);
  } else if (command == "scroll") {
    return Scroll(args);
  } else if (command == "drag") {
    return Drag(args);
  } else if (command == "pinch") {
    return Pinch(args);
  } else if (command == "draw") {
    return Draw(args);
  } else if (command == "menu") {
    return Menu(args);
  } else if (command == "select") {
    return Select(args);
  } else if (command == "downloads") {
    return Downloads(args);
  } else if (command == "clipboard") {
    return Clipboard(args);
  } else if (command == "permission") {
    return Permission(args);
  } else if (command == "popups") {
    return Popups(args);
  } else if (command == "dialog") {
    return Dialog(args);
  } else if (command == "pause" || command == "resume") {
    return Control(command == "pause");
  } else if (command == "own" || command == "disown") {
    return Own(command == "own", args);
  } else if (command == "show") {
    return Show(args);
  } else if (command == "share") {
    return Share(args);
  } else if (command == "find") {
    return Find(args);
  } else if (command == "eval") {
    return Eval(args);
  } else if (command == "shot") {
    return Shot(args);
  } else if (command == "window") {
    Rpc("tab.open_window", Object({{"id", Str(CurrentTab())}}));
    return 0;
  } else if (command == "background") {
    Rpc("tab.close_window", Object({{"id", Str(CurrentTab())}}));
    return 0;
  }
  Die("unknown command " + command + " (airside help)");
}

}  // namespace airside::cli
