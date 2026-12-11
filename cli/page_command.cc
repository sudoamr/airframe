// airside ls, open, click, type, eval, show ...: driving pages like a person,
// on the server's API (docs/api.md). There's no current tab: each command
// that acts on a tab names it with -t <id> (cli/flags.h, TakeTabs), so
// agents working at once never cross.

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
#include "airside/cli/flags.h"
#include "airside/cli/json.h"
#include "airside/cli/rpc.h"
#include "airside/cli/system.h"

namespace airside::cli {

const char kPageHelp[] =
    R"(  Every command that acts on a tab names it: -t <id> (or --tab=<id>), anywhere in
  the line. There's no current tab: keep the id open printed, and pass it each time.
  No tab: ls, open, board, socket, share ls|revoke, proxy, downloads get|cancel|send.
  A tab or --profile=<name|id> (its profile's): proxy, downloads, clipboard.
  One or more: close. One: everything else.

  airside ls [--json]              the profiles and their tabs (yours: tabs you opened, as
                                  AIRSIDE_PERSON, or that your pages opened; the user has it:
                                  they took it, and your input there waits)
  airside open <url> [--board=<title|id>] [--from=<t_id|page>] [--profile=<name|id>] [--fresh] [--viewport=<w>x<h>] [--wait=dom|load|none] [--json]
                                  a new tab; prints its id on the first line (t_12), then
                                  "opened a new tab: <title> <url>" and its board
                                  (--json: {tab, title, url, board}).
                                  --board (-b; default $AIRSIDE_BOARD): the board it goes on, the
                                  run of work the user sees it in: a title (your task, in a few
                                  words: the latest open board with it, else a new one) or an
                                  id (b_3). None: a new board, titled from the page. Tabs your
                                  pages open go on their board by themselves
                                  --from: the page this one comes from, drawn as an arrow on the
                                  board: a tab (t_6: the page it's on now) or a page (b_3.2, as
                                  printed). The new tab goes on that page's board. Without it, a
                                  tab no page opened starts its own branch on the board
                                  In the agents' profile (Airside > Settings > Agents; Default
                                  unless changed), with its cookies and logins. --profile: in
                                  that profile instead (by id or name; a name not there yet
                                  makes a saved profile)
                                  --fresh: in a new temporary profile (no cookies), erased when
                                  its last tab closes; reuse it with --profile=<its id>
                                  --proxy=socks5://user:pass@host:port (or http://...): with --fresh,
                                  the profile's traffic (and WebRTC, with SOCKS5) leaves through it
                                  -t <id>: load it in that tab instead, if it's blank (about:blank)
                                  --viewport=390x844: the page that size from the start (as
                                  airside viewport)
                                  Returns once the page can be read and used (--wait=dom,
                                  DOMContentLoaded; load: everything; none: at once), at most 30 s
  airside board [ls] [--json]      the boards, latest first: id, title, open tabs, pages
  airside board show -b <id|title> [--json]   its pages as a tree: how each was reached
  airside board title <title> -b <id>   name it (for the user: what the run is doing)
  airside board close -b <id>      close its tabs (it stays in the user's list)
  airside board forget -b <id>     close its tabs and delete it with its pages
  airside go <url> -t <id> [--from=<t_id|page>] [--wait=dom|load|none]
                                  load <url> in the tab, as typed in the address bar; waits as
                                  open does; prints "navigated: <title> <url>" and its page (b_3.4).
                                  On the board it comes from the tab's page before it, or from
                                  --from's page (as open's, on the same board).
  airside go <page>                back to a page of a board (b_3.2, as printed), in its own tab,
                                  through its history as back, so what you do next branches from
                                  it (its tab closed: it opens again in a new one). airside board
                                  show lists the pages
  airside back | forward -t <id> [--wait=dom|load|none]   as the toolbar's buttons
  airside read -t <id> [--all] [--limit=N] [--json]
                                  the page for an agent: title, URL, its text in reading order
                                  with links, buttons and fields numbered in place
                                  ([12 link: Osaka], [7 email: Email = ""]); act on them with
                                  @12 as the target. Cut at 12000 characters (--all: none)
  airside proxy [-t <id> | --profile=<name|id>] [<url> | --off | --check] [--json]
                                  a profile's proxy and where it exits (IP, country, time zone,
                                  whether the exit's OS matches); <url> sets it, --off removes it
                                  (direct), --check looks the exit up again. At any time, with
                                  tabs open: nothing goes on over the old route, and requests
                                  fail (never go direct) while the proxy can't be reached.
                                  Default: the agents' profile
  airside view -t <id> | <url> [open's options]   the tab (or <url>, opened as `open` does)
                                  in this terminal: the page drawn with kitty graphics, your
                                  mouse and keyboard on it; Ctrl+Q leaves (the tab stays)
                                  --ssh=<user@host>: a tab on that server, drawn here (frames
                                  come as JPEG over an SSH-forwarded socket)
  airside socket                   the server's socket path
  airside close -t <id> [-t <id>...] [--profile]   close the tabs; --profile: all their
                                  profiles' tabs (a temporary profile is erased with its last tab)
  airside click <target> -t <id> [--count=2] [--hold=1200] [--right] [--when=<css>]
                                  --when: wait on the target until <css> matches, then react
                                  An element out of view is scrolled to first. If it navigates,
                                  waits for the new page as open does (--wait); prints what
                                  happened: "navigated: <title> <url>", a dialog, or a new tab
                                  with its id ("opened a new tab: t_13 …"; -t t_13 to use it)
  airside hover <target> -t <id>
  airside type [<target>] <text> -t <id> [--paste | --keys]
                                  into whatever has focus (or the field <target>, clicked
                                  first), at a fast typist's speed; text over 100 characters
                                  goes in as a paste (through the profile's own clipboard);
                                  --paste / --keys: always paste / always type
  airside press <keys> -t <id>     Enter, Tab, Shift+Tab, Meta+a (Control+a on Linux) ...
                                  (waits for a page it navigates to, as click)
  airside scroll <dy> -t <id> [--dx=N] [--at=<target>]   two-finger trackpad swipes;
                                  prints where the page is now
  airside pinch <scale> -t <id> [--at=<target>]   trackpad pinch: 2 zooms in, 0.5 out
  airside drag <from> <to> -t <id> [--hold=400]   --hold: long-press before moving
  airside draw <x,y> <x,y> ... -t <id>   freehand stroke with the button held
  airside draw --loop=<x,y,r> -t <id>    a loop around a point
  airside dialog -t <id>           what the page is asking a person (alert, confirm,
                                  prompt, "Leave site?"); nothing if it isn't
  airside dialog accept [<text>]   press OK / Leave / Upload / Continue (prompt() gets <text>;
                                  a passkey chooser gets the account name)
  airside dialog accept <file>...  pick files (or one folder) in a file chooser
  airside dialog accept <user> <password>   sign in (HTTP authentication)
  airside dialog accept [--remember]   open the app ("Open Zoom?"); --remember: Always allow
  airside dialog dismiss           press Cancel
  airside menu -t <id>             the open menu (a <select>'s, the context menu): its items,
                                  numbered; nothing if none is open
  airside menu <label> | #<n>      pick an item (by its label, or its number)
  airside menu dismiss             close it (Esc)
  airside select <target> <label> -t <id>   click a <select> and pick <label> from its menu
  airside downloads [-t <id> | --profile=<p>] [--json]   the profile's downloads (id,
                                  state, name, path)
  airside downloads wait [<id>] [--timeout=60]   until it (or the profile's newest, with -t
                                  or --profile) is complete; prints where it is (exit 1 if it
                                  failed)
  airside downloads get <id> [<file>]   copy its file here (default: its name)
  airside downloads cancel <id>    stop it
  airside downloads send <id>      give it to the user (Airside saves it on their Mac)
  airside clipboard [-t <id> | --profile=<p>]   what the profile copied last (its own
                                  clipboard, never the user's)
  airside clipboard set <text>     put <text> there (then Meta+v, or Control+v on Linux, pastes it)
  airside permission -t <id> [allow [--once] | block | dismiss]
                                  the site's permission prompt ("wants to: Know your location")
  airside popups -t <id> [open <id>]   pop-ups Chrome's blocker held back; open one (prints
                                  the new tab's id)
  airside pause -t <id>            for people: the user takes the tab (as Pause in Airside):
                                  the agent's input on it waits, and ls says they have it
  airside continue -t <id>         for people: lets the agent continue on a tab the user took
                                  (Airside's "Let Agent Continue"). Agents: only when the
                                  user says so
  airside own -t <id> [--request] [--client=<id|label>]
                                  for people, not agents: Airside (or that client) takes the
                                  tab: the person has the page there, and it fits their pane
                                  --request: only if no one has it, else when they let go
  airside disown -t <id> [--client=<id|label>]   give it up (its size stays)
  airside show <message> -t <id> [--no-wait]   show the tab to the user (a card on screen);
                                  waits until they press Done (exit 0) or dismiss it (exit 1)
                                  --link [--ttl=15m]: also a one-time link to the tab that opens
                                  it on any device (their phone): prints the URL (send it to
                                  the user in the chat), then waits the same way
  airside share -t <id> [--ttl=15m] [--uses=1] [--json]   a one-time link to the tab for the
                                  user, through their relay; prints it
  airside share ls [--json]        links that haven't ended
  airside share revoke <id>        end one now
  airside find <css> | @<n> -t <id>   where an element is (open shadow roots too)
  airside eval <js> -t <id> [--timeout=30]   JavaScript in an isolated world (invisible to
                                  the page); prints its last value as JSON. A promise is awaited
                                  and await works at the top: eval 'await (await fetch("/api")).json()'
  airside shot [<file>] -t <id> [--full] [--png | --webp] [--quality=80] [--max=1568]
                                  the viewport as an image, made for agents: CSS px (1x),
                                  JPEG, at most 1568 px on the long side; --full: device px
                                  (2x on a Retina Mac), PNG. Default file $TMPDIR/airside-<tab>.jpg;
                                  prints "<file> <width>x<height> <size>"
  airside window | background -t <id>   show the tab in a window / send it back
  airside viewport [<w>x<h> | --reset] -t <id> [--json]
                                  the page's size (innerWidth x innerHeight) and its window;
                                  <w>x<h> (CSS px) resizes the tab's Chrome window so the page is
                                  that size, a real resize (resize events, media queries), to test
                                  a site at another screen size. It stays until --reset (back to
                                  the profile's window) or the tab closes, restarts too. Smaller
                                  than a person can make Chrome's window (500x288) or wider than
                                  the screen, a site could tell: it says so. No taller than the
                                  screen allows (macOS keeps Chrome's window on it). While the
                                  user has the tab, their window sets its size; yours comes back
                                  once they let you continue

<target>: "x,y" (CSS px in the viewport), "css=<selector>" or "@<n>" (read's
numbers). A command with no -t that needs one exits 2: "which tab? pass -t <id>";
a tab that isn't there exits 2 with not_found. Commands give up after 60 s
(RPC_TIMEOUT=<s> to wait longer). Flags may go anywhere, with a value as
--ttl=30m or --ttl 30m; after a bare --, everything is a word (airside type
-t t_1 -- --text).
AIRSIDE_PERSON (default "default"): the agent's name. Same name, same person
(hand size, speed, typing...), so input stays consistent; Airside shows it
(and its colour) on the tabs it drives, and ls marks the tabs it opened (yours).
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

// How long a call may take before the CLI gives up (and says so): long
// waits (show, a download, network wait) give their own.
int RpcTimeoutMs() {
  const std::string text = Env("RPC_TIMEOUT");
  double seconds = 60;
  if (!text.empty()) {
    std::from_chars(std::to_address(text.cbegin()),
                    std::to_address(text.cend()), seconds);
  }
  return static_cast<int>(seconds * 1000);
}

// Whether the user took this tab (tab.list's): Tab.paused.
bool UserHas(const Json& tab) {
  const Json* paused = tab.Find("paused");
  return paused && paused->boolean();
}

// Whether the user took `tab` (Pause, or their input on it: Tab.paused): the
// agent's input on it waits until they let it continue. False if unknown.
bool UserHasTab(const std::string& tab) {
  const Reply tabs = Call(SocketPath(), "tab.list", Json::Object(), 2000);
  if (!tabs.ok()) {
    return false;
  }
  for (const Json& item : tabs.value.items()) {
    if (item.FindString("id") == tab) {
      return UserHas(item);
    }
  }
  return false;
}

constexpr char kUserHasTab[] = "the user is using this tab; wait or ask them";

// The server said no (exit 2), for a call on `tab`: a tab it doesn't have
// says so plainly.
[[noreturn]] void DieError(const Reply& reply, const std::string& tab) {
  if (std::optional<std::string> gone = TabNotFound(
          reply.value.FindString("code"), reply.message, tab)) {
    Die(*gone, kExitApiError);
  }
  Die(reply.message, kExitApiError);
}

// The call's result; on an error, says why and exits. The agent's hand on a
// tab (input, go, back, forward) waits while the user has it: after a second
// that says so, once.
Json Rpc(std::string_view method, const Json& params, int timeout_ms = 0) {
  const bool hand = method.starts_with("input.") || method == "tab.navigate" ||
                    method == "tab.back" || method == "tab.forward";
  std::string tab = params.FindString("tab");
  if (tab.empty()) {
    tab = params.FindString("id");
  }
  bool said = false;
  auto slow = [&] {
    if (UserHasTab(tab)) {
      said = true;
      Err("airside: " + std::string(kUserHasTab) + " (" + tab +
          ": this waits until they let the agent continue)\n");
    }
  };
  Reply reply =
      Call(SocketPath(), method, params,
           timeout_ms > 0 ? timeout_ms : RpcTimeoutMs(),
           hand && !tab.empty() ? 1000 : -1, slow);
  if (reply.status == Reply::Status::kFailed &&
      reply.message.starts_with("no answer") && hand && !tab.empty() &&
      (said || UserHasTab(tab))) {
    // The server still holds the action: it happens once the user lets the
    // agent continue.
    Die(std::string(kUserHasTab) +
        " (this stopped waiting, but the action still happens once they let "
        "the agent continue; RPC_TIMEOUT=<seconds> waits longer)");
  }
  switch (reply.status) {
    case Reply::Status::kOk:
      return std::move(reply.value);
    case Reply::Status::kError:
      DieError(reply, tab);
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

// --wait=dom|load|none: how long a command waits for a page it opens or
// goes to (dom: DOMContentLoaded, when it can be read and used).
std::string WaitMode(const Args& args) {
  const std::string wait = Opt(args, "wait", "dom");
  if (wait != "dom" && wait != "load" && wait != "none") {
    Die("--wait: dom (the default: the page can be read and used), load "
        "(everything loaded) or none",
        kExitUsage);
  }
  return wait;
}

// How long a page may take to be ready before a command goes on (and
// says it's still loading).
constexpr int kWaitMs = 30000;

// "t_3  Osaka - Wikipedia  https://…": a tab in one line.
std::string TabLine(const Json& tab) {
  const std::string title = tab.FindString("title");
  std::string line = Id(tab) + "  " +
                     (title.empty() ? std::string("(untitled)") : title) +
                     "  " + tab.FindString("url");
  const Json* timed_out = tab.Find("timed_out");
  if (timed_out && timed_out->boolean()) {
    line += "  (still loading after " + std::to_string(kWaitMs / 1000) + " s)";
  }
  return line;
}

// Whether the tab shows nothing yet: about:blank, a new tab.
bool IsBlank(const Json& tab) {
  const std::string url = tab.FindString("url");
  return url.empty() || url == "about:blank" || url == "chrome://newtab/" ||
         url == "chrome://new-tab-page/";
}

// The tab with `url` loaded in place of the blank tab `blank`, once its page
// is ready (--wait).
Json LoadInBlank(const Json& blank, const std::string& url, const Args& args) {
  return Rpc("tab.navigate",
             Object({{"id", Str(Id(blank))},
                     {"url", Str(url)},
                     {"person", Str(Person())},
                     {"wait", Str(WaitMode(args))},
                     {"wait_ms", Json::Number(kWaitMs)}}),
             RpcTimeoutMs() + kWaitMs);
}

// "390x844" from {width, height}.
std::string SizeText(const Json* size) {
  return size ? Raw(size->Find("width")) + "x" + Raw(size->Find("height"))
              : std::string("?");
}

// "390x844" as {width, height}; dies if it isn't one.
Json ViewportSize(std::string_view text) {
  // A whole number of at most 5 digits; -1 if it isn't one.
  auto number = [](std::string_view digits) {
    if (digits.empty() || digits.size() > 5) {
      return -1;
    }
    int value = 0;
    for (const char c : digits) {
      if (c < '0' || c > '9') {
        return -1;
      }
      value = value * 10 + (c - '0');
    }
    return value;
  };
  const size_t x = text.find('x');
  const int width = x == std::string_view::npos ? -1 : number(text.substr(0, x));
  const int height =
      x == std::string_view::npos ? -1 : number(text.substr(x + 1));
  if (width < 0 || height < 0) {
    Die("a size is <width>x<height> in CSS px, as 390x844 (not \"" +
            std::string(text) + "\")",
        kExitUsage);
  }
  return Object({{"width", Json::Number(width)},
                 {"height", Json::Number(height)}});
}


// tab.viewport's warnings (what a page could make of the size), on stderr.
void PrintViewportWarnings(const Json& viewport) {
  if (const Json* warnings = viewport.Find("warnings")) {
    for (const Json& warning : warnings->items()) {
      Err("airside: warning: " + warning.text() + "\n");
    }
  }
}

// tab.viewport's answer, for people.
void PrintViewport(const Json& viewport, const std::string& tab) {
  const Json* window = viewport.Find("window");
  Out(SizeText(&viewport) + " (window " + SizeText(window) + " at " +
      (window ? Raw(window->Find("x")) + "," + Raw(window->Find("y"))
              : std::string("?")) +
      ")\n");
  const Json* set = viewport.Find("set");
  if (!set || set->is_null()) {
    Out("the profile's window (no size set)\n");
  } else if (const Json* owner = viewport.Find("owner");
             owner && owner->is_object()) {
    Out("set to " + SizeText(set) + "; the user has the tab in " +
        owner->FindString("label") +
        ", whose window sets its size until they let you continue\n");
  } else if (const Json* fullscreen = viewport.Find("fullscreen");
             fullscreen && fullscreen->boolean()) {
    Out("set to " + SizeText(set) +
        "; the page is fullscreen, and gets it back once it leaves\n");
  } else {
    Out("set to " + SizeText(set) + " (airside viewport --reset -t " + tab +
        ": the profile's window again)\n");
  }
  PrintViewportWarnings(viewport);
}

// airside viewport [<w>x<h> | --reset] -t <id>: the page's size, or a size
// set for it.
int Viewport(const std::string& tab, const Args& args) {
  Json result;
  if (Flag(args, "reset")) {
    result = Rpc("tab.set_viewport",
                 Object({{"tab", Str(tab)}, {"reset", Json::Bool(true)}}));
  } else if (!args.empty() && !args[0].starts_with("--")) {
    Json params = ViewportSize(args[0]);
    params.Set("tab", Str(tab));
    result = Rpc("tab.set_viewport", params);
  } else {
    result = Rpc("tab.viewport", Object({{"tab", Str(tab)}}));
  }
  if (Flag(args, "json")) {
    Out(result.Write(/*pretty=*/true) + "\n");
    return 0;
  }
  PrintViewport(result, tab);
  return 0;
}

// A new tab; the Tab, once its page is ready (--wait). With `into` (-t),
// the page loads in that tab instead, if it's blank.
Json OpenTab(const Args& args, const std::string& into) {
  const std::string& url = Need(args, 0, "open", "<url>");
  const Args rest = Rest(args, 1);
  if (!Opt(rest, "session", "").empty()) {
    Die("there are no sessions any more: --profile=<name> (or --fresh)");
  }
  const std::string name = Opt(rest, "profile", "");
  const std::string proxy = Opt(rest, "proxy", "");
  const bool fresh = Flag(rest, "fresh");
  const std::string size = Opt(rest, "viewport", "");
  const Json viewport =
      size.empty() ? Json() : ViewportSize(size == "1" ? "" : size);
  const std::string given_board = Opt(rest, "board", "");
  const std::string from = Opt(rest, "from", "");
  if (from == "1") {
    Die("--from needs a tab (t_6) or a page (b_3.2)", kExitUsage);
  }
  if (!into.empty()) {
    if (!given_board.empty() || !from.empty()) {
      Die("-t loads it in that tab, on its board: no --board or --from with "
          "it",
          kExitUsage);
    }
    if (fresh || !name.empty() || !proxy.empty()) {
      Die("-t loads it in that tab, in its profile: no --profile, --fresh or "
          "--proxy with it",
          kExitUsage);
    }
    const std::optional<Json> blank = TabInfo(into);
    if (!blank) {
      Die(*TabNotFound("not_found", "tab not found", into), kExitApiError);
    }
    if (!IsBlank(*blank)) {
      Die(into + " isn't blank: airside go <url> -t " + into +
          " loads a page in it");
    }
    if (!viewport.is_null()) {
      Json params = viewport;
      params.Set("tab", Str(into));
      PrintViewportWarnings(Rpc("tab.set_viewport", params));
    }
    return LoadInBlank(*blank, url, rest);
  }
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
  // No profile: the server opens it in the agents' profile. The answer
  // comes once the page can be used (--wait).
  Json params = Object({{"url", Str(url)},
                        {"person", Str(Person())},
                        {"wait", Str(WaitMode(rest))},
                        {"wait_ms", Json::Number(kWaitMs)}});
  if (!profile.is_null()) {
    params.Set("profile", profile);
  }
  if (!viewport.is_null()) {
    params.Set("viewport", viewport);
  }
  // Its board: --from's page's (a --board title with it is that board's
  // anyway), else --board, else the session's ($AIRSIDE_BOARD), else a new
  // one.
  if (!from.empty()) {
    params.Set("from", Str(from));
  }
  const std::string board =
      !from.empty() ? (IsBoardId(given_board) ? given_board : std::string())
      : given_board.empty() ? Env("AIRSIDE_BOARD") : given_board;
  if (board == "1") {
    Die("--board needs a title or an id (b_3)", kExitUsage);
  }
  if (!board.empty()) {
    params.Set(IsBoardId(board) ? "board" : "board_title", Str(board));
  }
  // Its hands are the agent's, named for people (its input names it too).
  // A new profile with a proxy looks its exit up first (up to a minute).
  const Json made = Rpc("tab.new", params, 180000);
  const std::string profile_id = Id(made, "profile");
  if (!viewport.is_null()) {
    // What a page could make of that size.
    PrintViewportWarnings(
        Rpc("tab.viewport", Object({{"tab", Str(Id(made))}})));
  }
  if (fresh) {
    // One temporary profile per job, not one per tab.
    Err("airside: opened in " + profile_id +
        ", a new temporary profile; open the job's other tabs there with "
        "--profile=" + profile_id + "\n");
  }
  return made;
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

// The profile `tab` is in.
std::string ProfileOf(const std::string& tab) {
  std::optional<Json> info = TabInfo(tab);
  const std::string profile = info ? Id(*info, "profile") : "";
  if (profile.empty()) {
    Die(*TabNotFound("not_found", "tab not found", tab), kExitApiError);
  }
  return profile;
}

// The profile a profile's command (downloads, clipboard, proxy) is about:
// --profile's, else the tab's (-t); "" if neither is given.
std::string GivenProfile(const std::string& tab, const Args& args) {
  if (const std::string name = Opt(args, "profile", "");
      !name.empty() && name != "1") {
    if (!tab.empty()) {
      Die("-t or --profile, not both", kExitUsage);
    }
    const std::string id = FindProfileId(name);
    if (id.empty()) {
      Die("no profile " + name + " (airside ls)", kExitApiError);
    }
    return id;
  }
  return tab.empty() ? std::string() : ProfileOf(tab);
}

// GivenProfile, which the command needs.
std::string NeedProfile(const std::string& tab, const Args& args) {
  const std::string profile = GivenProfile(tab, args);
  if (profile.empty()) {
    Die("which profile? pass -t <id> (its tab's) or --profile=<name|id> "
        "(airside ls lists them)",
        kExitApiError);
  }
  return profile;
}

// airside proxy: a profile's proxy (and exit), set, removed or checked.
int Proxy(const std::string& tab, const Args& args) {
  std::string id = GivenProfile(tab, args);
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
        const Json* viewport = tab->Find("agent_viewport");
        Out("  " + id.text() +
            "  " + (title.empty() ? std::string("(untitled)") : title) +
            "  " + tab->FindString("url") +
            (tab->FindString("opened_by") == Person() ? "  (yours)" : "") +
            (UserHas(*tab) ? "  (the user has it: wait or ask them)" : "") +
            (viewport && viewport->is_object()
                 ? "  (viewport " + SizeText(viewport) + ")"
                 : "") +
            "\n");
      }
    }
  }
  return 0;
}

// airside close -t <id>...: the tabs (or, --profile, all their profiles'
// tabs).
int Close(const std::vector<std::string>& tabs, const Args& args) {
  if (Flag(args, "session")) {
    Die("there are no sessions any more: close --profile");
  }
  if (Flag(args, "profile")) {
    std::vector<std::string> profiles;
    for (const std::string& tab : tabs) {
      if (const std::string profile = ProfileOf(tab);
          std::ranges::find(profiles, profile) == profiles.end()) {
        profiles.push_back(profile);
      }
    }
    for (const std::string& profile : profiles) {
      Rpc("profile.close", Object({{"id", Str(profile)}}));
    }
    return 0;
  }
  for (const std::string& tab : tabs) {
    Rpc("tab.close", Object({{"id", Str(tab)}}));
  }
  return 0;
}

// Whether `target` names an element: css=<selector> or @<n> (read's).
bool IsElement(const std::string& target) {
  return target.starts_with("css=") || (target.size() > 1 && target[0] == '@');
}

// A script (for tab.eval) that finds `target`'s element: {x, y (its
// middle), w, h, vw, vh, inView}, or {error}.
std::string LocateScript(const std::string& target) {
  const bool ref = target[0] == '@';
  return "((spec, ref) => { let el = null; if (ref) { const A = "
         "globalThis.__airside; const w = A && A.refs && A.refs[Number(spec) "
         "- 1]; el = w && w.deref(); if (!el || !el.isConnected) return "
         "{error: 'no element @' + spec + ' on the page now (airside read "
         "again)'}; } else { const find = (r) => { const e = "
         "r.querySelector(spec); if (e) return e; for (const n of "
         "r.querySelectorAll('*')) if (n.shadowRoot) { const f = "
         "find(n.shadowRoot); if (f) return f; } return null; }; el = "
         "find(document); if (!el) return null; } const b = "
         "el.getBoundingClientRect(); const x = b.left + b.width / 2, y = "
         "b.top + b.height / 2; return {x: Math.round(x), y: Math.round(y), "
         "w: Math.round(b.width), h: Math.round(b.height), vw: innerWidth, "
         "vh: innerHeight, inView: y > 0 && y < innerHeight && x > 0 && x < "
         "innerWidth}; })(" +
         Quote(ref ? target.substr(1) : target.substr(4)) + ", " +
         (ref ? "true" : "false") + ")";
}

// For an element target, scrolls it into view first, as a person does
// before they click something below the fold.
void EnsureInView(const std::string& tab, const std::string& target) {
  if (!IsElement(target)) {
    return;
  }
  const Json where = Rpc("tab.eval", Object({{"tab", Str(tab)},
                                             {"js", Str(LocateScript(target))},
                                             {"person", Str(Person())}}));
  const Json* in_view = where.is_object() ? where.Find("inView") : nullptr;
  const Json* y = where.is_object() ? where.Find("y") : nullptr;
  const Json* vh = where.is_object() ? where.Find("vh") : nullptr;
  if (!in_view || in_view->boolean() || !y || !vh) {
    return;  // in view, or not there (the action says why)
  }
  const double dy = y->number() - vh->number() / 2;
  Rpc("input.scroll", Object({{"tab", Str(tab)},
                              {"dy", NumberJson(std::round(dy))},
                              {"person", Str(Person())}}));
}

// What an input command prints: in one line, what the agent needs next.
void PrintActed(const Json& result) {
  const Json* closed = result.Find("tab_closed");
  if (closed && closed->boolean()) {
    Out("the tab closed\n");
    return;
  }
  const Json* tab = result.Find("tab");
  const Json* navigated = result.Find("navigated");
  std::string line = "done";
  if (tab && navigated && navigated->boolean()) {
    const std::string title = tab->FindString("title");
    line = "navigated: " + (title.empty() ? std::string("(untitled)") : title) +
           "  " + tab->FindString("url");
    // Its page on the board (for a later --from).
    if (const std::string page = tab->FindString("page"); !page.empty()) {
      line += "  (page " + page + ")";
    }
    const Json* timed_out = result.Find("timed_out");
    if (timed_out && timed_out->boolean()) {
      line += "  (still loading)";
    }
  }
  if (const Json* opened = result.Find("opened");
      opened && opened->is_object()) {
    line += "; opened a new tab: " + TabLine(*opened) + " (-t " +
            Id(*opened) + " to use it)";
  }
  if (tab) {
    if (const Json* dialog = tab->Find("dialog");
        dialog && dialog->is_object()) {
      line += "; the page asks (" + dialog->FindString("kind") + "): “" +
              dialog->FindString("message") + "” (airside dialog)";
    }
    if (const Json* menu = tab->Find("menu"); menu && menu->is_object()) {
      line += "; a menu is open (airside menu)";
    }
  }
  if (const std::string focus = result.FindString("focus"); !focus.empty()) {
    line += "; focus: " + focus + " field";
  }
  Out(line + "\n");
}

// What go, back and forward print: the page they went to (or what's in
// the way), as an input command does.
void PrintWent(const Json& tab) {
  const Json* dialog = tab.Find("dialog");
  Json result = Object(
      {{"tab", tab},
       {"navigated", Json::Bool(!dialog || !dialog->is_object())}});
  if (const Json* timed_out = tab.Find("timed_out")) {
    result.Set("timed_out", *timed_out);
  }
  PrintActed(result);
}

void PrintOpened(const Json& tab, bool into, const Args& args);

// airside go <url>: in the tab, as typed in the address bar.
int Go(const std::string& tab, const Args& args) {
  const std::string& url = Need(args, 0, "go", "<url>");
  const Args rest = Rest(args, 1);
  if (tab.empty()) {
    // go <page>: back to it in its own tab; its tab closed, it opens again
    // in a new one, in its place on the board.
    const std::string board_id = url.substr(0, url.find('.'));
    const Json board = Rpc("board.get", Object({{"id", Str(board_id)}}));
    const Json* nodes = board.Find("nodes");
    const Json* node = nullptr;
    if (nodes) {
      for (const Json& item : nodes->items()) {
        if (Id(item) == url) {
          node = &item;
        }
      }
    }
    if (!node) {
      Die("no page " + url + " on board " + board_id +
              " (airside board show -b " + board_id + ")",
          kExitApiError);
    }
    const std::string own = node->FindString("tab");
    if (!own.empty() && TabInfo(own)) {
      return Go(own, args);
    }
    const std::string parent = node->FindString("parent");
    Json params = Object({{"url", Str(node->FindString("url"))},
                          {"person", Str(Person())},
                          {"wait", Str(WaitMode(rest))},
                          {"wait_ms", Json::Number(kWaitMs)}});
    params.Set(parent.empty() ? "board" : "from",
               Str(parent.empty() ? board_id : parent));
    Out("its tab " + own + " is closed: opening it again\n");
    PrintOpened(Rpc("tab.new", params, 180000), false, rest);
    return 0;
  }
  // A page of the board (b_3.2): back to it.
  Json params = Object({{"id", Str(tab)},
                        {IsPageId(url) ? "page" : "url", Str(url)},
                        {"person", Str(Person())},
                        {"wait", Str(WaitMode(rest))},
                        {"wait_ms", Json::Number(kWaitMs)}});
  if (const std::string from = Opt(rest, "from", ""); !from.empty()) {
    if (from == "1") {
      Die("--from needs a tab (t_6) or a page (b_3.2)", kExitUsage);
    }
    params.Set("from", Str(from));
  }
  PrintWent(Rpc("tab.navigate", params, RpcTimeoutMs() + kWaitMs));
  return 0;
}

// airside back | forward: as the toolbar's buttons.
int History(const std::string& tab,
            const std::string& command,
            const Args& args) {
  PrintWent(Rpc("tab." + command,
                Object({{"id", Str(tab)},
                        {"person", Str(Person())},
                        {"wait", Str(WaitMode(args))},
                        {"wait_ms", Json::Number(kWaitMs)}}),
                RpcTimeoutMs() + kWaitMs));
  return 0;
}

int Click(const std::string& tab, const Args& args) {
  const std::string& target = Need(args, 0, "click", "<target>");
  const Args rest = Rest(args, 1);
  EnsureInView(tab, target);
  PrintActed(
      Rpc("input.click",
          Object({{"tab", Str(tab)},
                  {"target", Str(target)},
                  {"count", JsonArg(Opt(rest, "count", "1"), "--count")},
                  {"hold_ms", JsonArg(Opt(rest, "hold", "0"), "--hold")},
                  {"button", Str(Flag(rest, "right") ? "right" : "left")},
                  {"when", Str(Opt(rest, "when", ""))},
                  {"wait", Str(WaitMode(rest))},
                  {"wait_ms", Json::Number(kWaitMs)},
                  {"person", Str(Person())}}),
          // --when waits up to a minute for its selector.
          RpcTimeoutMs() + 60000 + kWaitMs));
  return 0;
}

// Where the page is scrolled to, in a line.
void PrintScroll(const std::string& tab) {
  const Json at =
      Rpc("tab.eval",
          Object({{"tab", Str(tab)},
                  {"js", Str("(() => { const r = document.scrollingElement || "
                             "document.documentElement; return [Math.round(r."
                             "scrollTop), r.scrollHeight, innerHeight]; })()")},
                  {"person", Str(Person())}}));
  if (at.is_array() && at.items().size() == 3) {
    const long long y = static_cast<long long>(at.items()[0].number());
    const long long height = static_cast<long long>(at.items()[1].number());
    const long long view = static_cast<long long>(at.items()[2].number());
    Out("at " + std::to_string(y) + " of " + std::to_string(height) + " px" +
        (y + view >= height - 2 ? " (the bottom)"
         : y <= 0               ? " (the top)"
                                : "") +
        "\n");
  }
}

int Scroll(const std::string& tab, const Args& args) {
  const std::string& dy = Need(args, 0, "scroll", "<dy>");
  const Args rest = Rest(args, 1);
  Rpc("input.scroll", Object({{"tab", Str(tab)},
                              {"dy", JsonArg(dy, "<dy>")},
                              {"dx", JsonArg(Opt(rest, "dx", "0"), "--dx")},
                              {"at", Str(Opt(rest, "at", ""))},
                              {"person", Str(Person())}}));
  PrintScroll(tab);
  return 0;
}

int Drag(const std::string& tab, const Args& args) {
  const std::string& from = Need(args, 0, "drag", "<from>");
  const std::string& to = Need(args, 1, "drag", "<to>");
  const Args rest = Rest(args, 2);
  Rpc("input.drag",
      Object({{"tab", Str(tab)},
              {"from", Str(from)},
              {"to", Str(to)},
              {"hold_ms", JsonArg(Opt(rest, "hold", "0"), "--hold")},
              {"person", Str(Person())}}));
  return 0;
}

int Pinch(const std::string& tab, const Args& args) {
  const std::string& scale = Need(args, 0, "pinch", "<scale>");
  const Args rest = Rest(args, 1);
  Rpc("input.pinch", Object({{"tab", Str(tab)},
                             {"scale", JsonArg(scale, "<scale>")},
                             {"at", Str(Opt(rest, "at", ""))},
                             {"person", Str(Person())}}));
  return 0;
}

int Draw(const std::string& tab, const Args& args) {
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
  Rpc("input.draw", Object({{"tab", Str(tab)},
                            {"points", points},
                            {"person", Str(Person())}}));
  return 0;
}

int Permission(const std::string& tab, const Args& args) {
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

int Popups(const std::string& tab, const Args& args) {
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
  std::vector<std::string> before;
  for (const Json& item : Rpc("tab.list", Json::Object()).items()) {
    before.push_back(Id(item));
  }
  Rpc("tab.open_popup",
      Object({{"tab", Str(tab)}, {"id", JsonArg(id, "<id>")}}));
  // The tab it opened (its opener is this one), for the agent's -t.
  for (int i = 0; i < 30; ++i) {
    for (const Json& item : Rpc("tab.list", Json::Object()).items()) {
      const Json* opener = item.Find("opener");
      if (opener && opener->is_object() && opener->FindString("tab") == tab &&
          std::ranges::find(before, Id(item)) == before.end()) {
        Out(Id(item) + "\nopened a new tab: " + TabLine(item) + " (-t " +
            Id(item) + " to use it)\n");
        return 0;
      }
    }
    SleepMs(100);
  }
  Out("opened; no new tab yet (airside ls)\n");
  return 0;
}

int Dialog(const std::string& tab, const Args& args) {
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

int Menu(const std::string& tab, const Args& args) {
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

int Select(const std::string& tab, const Args& args) {
  const std::string& target = Need(args, 0, "select", "<target>");
  const std::string& label = Need(args, 1, "select", "<label>");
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

int Downloads(const std::string& tab, const Args& args) {
  const std::string what = args.empty() || args[0].starts_with("--")
                               ? std::string()
                               : args[0];
  if (what.empty()) {
    const Json list = Rpc("download.list",
                          Object({{"profile", Str(NeedProfile(tab, args))}}));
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
  // A download id is the server's own; with none, the profile's newest.
  const std::string profile =
      id.empty() ? NeedProfile(tab, rest) : GivenProfile(tab, rest);
  const int timeout_ms =
      static_cast<int>(JsonArg(Opt(rest, "timeout", "60"), "--timeout")
                           .number() *
                       1000);
  for (int waited = 0; waited <= timeout_ms; waited += 200) {
    const Json list = Rpc("download.list",
                          profile.empty()
                              ? Json::Object()
                              : Object({{"profile", Str(profile)}}));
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

// A tab of `profile`, for the profile's own calls (clipboard.*).
std::string TabIn(const std::string& profile) {
  for (const Json& item : Rpc("tab.list", Json::Object()).items()) {
    if (Id(item, "profile") == profile) {
      return Id(item);
    }
  }
  Die("profile " + profile + " has no tabs (its clipboard is its tabs')",
      kExitApiError);
}

// airside clipboard: the profile's own clipboard, through -t's tab (or one
// of --profile's).
int Clipboard(const std::string& given, const Args& args) {
  const std::string tab =
      given.empty() ? TabIn(NeedProfile(given, args)) : given;
  if (Opt(args, "profile", "") != "" && !given.empty()) {
    Die("-t or --profile, not both", kExitUsage);
  }
  if (!args.empty() && !args[0].starts_with("--")) {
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

// airside pause | continue: the user takes the tab, or lets the agent go on.
int Control(const std::string& tab, bool pause) {
  const Json result =
      Rpc("tab.control",
          Object({{"tab", Str(tab)}, {"paused", Json::Bool(pause)}}));
  const Json* paused = result.Find("paused");
  Out(paused && paused->boolean()
          ? "the user has the tab (the agent's input on it waits)\n"
          : "the agent can continue on the tab\n");
  return 0;
}

// airside own | disown: a client (Airside, by default) takes the tab or
// gives it up; prints who owns it now.
int Own(const std::string& tab, bool own, const Args& args) {
  const std::string client = Opt(args, "client", "");
  Json params = Object({{"tab", Str(tab)}});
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
int ShowLink(const std::string& tab,
             const std::string& message,
             const Args& args,
             bool wait) {
  Json params = Object({{"tab", Str(tab)},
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

// airside share -t <id> | ls | revoke <id>
int Share(const std::string& tab, const Args& args) {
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
  if (!first.empty()) {
    Die("airside share -t <id> (the tab goes with -t), share ls, or share "
        "revoke <id>",
        kExitUsage);
  }
  Json params = LinkOptions(args);
  params.Set("tab", Str(tab));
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

int Show(const std::string& tab, const Args& args) {
  const std::string& message = Need(args, 0, "show", "<message>");
  const bool wait = !Flag(Rest(args, 1), "no-wait");
  if (Flag(Rest(args, 1), "link")) {
    return ShowLink(tab, message, Rest(args, 1), wait);
  }
  if (wait && !AnyClientCan("show_tab")) {
    Err("airside: no client can show tabs now (is Airside running?); "
        "the card waits for one\n");
  }
  const Json result = Rpc("tab.show",
                          Object({{"tab", Str(tab)},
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

int Find(const std::string& tab, const Args& args) {
  std::string target = Need(args, 0, "find", "<css>");
  if (!IsElement(target)) {
    target = "css=" + target;
  }
  Json where = Rpc("tab.eval", Object({{"tab", Str(tab)},
                                       {"js", Str(LocateScript(target))},
                                       {"person", Str(Person())}}));
  if (where.is_object()) {
    if (const std::string error = where.FindString("error"); !error.empty()) {
      Die(error, kExitApiError);
    }
    Json out = Json::Object();
    for (const char* key : {"x", "y", "w", "h", "inView"}) {
      if (const Json* value = where.Find(key)) {
        out.Set(key, *value);
      }
    }
    where = std::move(out);
  }
  Out(where.Write() + "\n");
  return 0;
}

int Eval(const std::string& tab, const Args& args) {
  const std::string& js = Need(args, 0, "eval", "<js>");
  const double seconds =
      JsonArg(Opt(Rest(args, 1), "timeout", "30"), "--timeout").number();
  const int timeout_ms = static_cast<int>(std::max(seconds, 0.001) * 1000);
  Out(Rpc("tab.eval",
          Object({{"tab", Str(tab)},
                  {"js", Str(js)},
                  {"timeout_ms", Json::Number(timeout_ms)},
                  {"person", Str(Person())}}),
          timeout_ms + RpcTimeoutMs())
          .Write() +
      "\n");
  return 0;
}

// airside read: the page for an agent (tab.read).
int Read(const std::string& tab, const Args& args) {
  const int limit =
      Flag(args, "all")
          ? 0
          : static_cast<int>(
                JsonArg(Opt(args, "limit", "12000"), "--limit").number());
  const Json page =
      Rpc("tab.read",
          Object({{"tab", Str(tab)}, {"limit", Json::Number(limit)}}));
  if (Flag(args, "json")) {
    Out(page.Write(/*pretty=*/true) + "\n");
    return 0;
  }
  const Json* scroll = page.Find("scroll");
  const Json* viewport = page.Find("viewport");
  std::string where;
  if (scroll && viewport) {
    where = "scrolled " + Raw(scroll->Find("y")) + " of " +
            Raw(scroll->Find("height")) + " px, viewport " +
            Raw(viewport->Find("width")) + "x" + Raw(viewport->Find("height")) +
            "; ";
  }
  Out(page.FindString("title") + "\n" + page.FindString("url") + "\n" + where +
      "act on [n]: click @n, type @n <text>\n\n" + page.FindString("text"));
  const Json* cut = page.Find("cut");
  if (cut && cut->boolean()) {
    Out("… (cut at " + std::to_string(limit) +
        " characters: airside read --all for the rest)\n");
  }
  return 0;
}

// airside shot [<file>]: the viewport as an image file, made for agents:
// CSS px (1x), JPEG; --full: device px (2x on a Retina Mac), PNG.
int Shot(const std::string& tab, const Args& args) {
  std::string file =
      !args.empty() && !args[0].starts_with("--") ? args[0] : std::string();
  const bool full = Flag(args, "full");
  std::string format;
  for (const char* f : {"png", "jpeg", "webp"}) {
    if (Flag(args, f)) {
      format = f;
    }
  }
  if (Flag(args, "jpg")) {
    format = "jpeg";
  }
  auto ends_with = [&](std::string_view suffix) {
    return file.size() >= suffix.size() &&
           std::equal(suffix.rbegin(), suffix.rend(), file.rbegin(),
                      [](char a, char b) {
                        return a == (b >= 'A' && b <= 'Z' ? b - 'A' + 'a' : b);
                      });
  };
  if (format.empty()) {
    format = ends_with(".png")                         ? "png"
             : ends_with(".webp")                      ? "webp"
             : ends_with(".jpg") || ends_with(".jpeg") ? "jpeg"
             : full                                    ? "png"
                                                       : "jpeg";
  }
  if (file.empty()) {
    std::string temp = Env("TMPDIR");
    while (!temp.empty() && temp.back() == '/') {
      temp.pop_back();
    }
    file = (temp.empty() ? "/tmp" : temp) + "/airside-" + tab + "." +
           (format == "jpeg" ? "jpg" : format);
  }
  // Vision models take up to ~1568 px on the long side.
  const std::string max = Opt(args, "max", full ? "0" : "1568");
  const std::string path = "/tab/" + tab + "/shot?format=" + format +
                           "&quality=" + Opt(args, "quality", "80") +
                           "&scale=" + (full ? "device" : "css") +
                           "&max=" + max;
  std::string body;
  std::string headers;
  const Reply reply =
      Fetch(SocketPath(), path, RpcTimeoutMs(), &body, &headers);
  if (reply.status == Reply::Status::kNoServer) {
    Die("server not running (" + SocketPath() + ")", kExitNoServer);
  }
  if (!reply.ok()) {
    DieError(reply, tab);
  }
  if (!OverwriteFile(file, body)) {
    Die("can't write " + file);
  }
  // "x-airside-size: 1200x900"
  std::string size;
  constexpr std::string_view kSize = "\r\nx-airside-size:";
  if (const size_t at = headers.find(kSize); at != std::string::npos) {
    const size_t start = at + kSize.size();
    size = headers.substr(start, headers.find("\r\n", start) - start);
    while (!size.empty() && size.front() == ' ') {
      size.erase(0, 1);
    }
  }
  Out(file + "  " + size + "  " + std::to_string((body.size() + 512) / 1024) +
      " KB\n");
  return 0;
}

// airside type [<target>] <text>: into what has focus, or into the field
// `target` names (clicked first).
int Type(const std::string& tab, const Args& args) {
  std::string text = Need(args, 0, "type", "<text>");
  const Args rest = Rest(args, 1);
  if (IsElement(text) && !rest.empty() && !rest[0].starts_with("--")) {
    const std::string target = text;
    text = rest[0];
    EnsureInView(tab, target);
    Rpc("input.click", Object({{"tab", Str(tab)},
                               {"target", Str(target)},
                               {"person", Str(Person())}}));
  }
  Json params = Object({{"tab", Str(tab)},
                        {"text", Str(text)},
                        {"wait", Str(WaitMode(rest))},
                        {"wait_ms", Json::Number(kWaitMs)},
                        {"person", Str(Person())}});
  if (Flag(rest, "paste")) {
    params.Set("paste", Json::Bool(true));
  } else if (Flag(rest, "keys")) {
    params.Set("paste", Json::Bool(false));
  }
  // A person types about 10 characters a second.
  PrintActed(
      Rpc("input.type", params,
          RpcTimeoutMs() + kWaitMs + static_cast<int>(text.size()) * 300));
  return 0;
}

// Input with one word and the person: hover, press.
int Input(const std::string& tab,
          std::string_view method,
          std::string_view command,
          const char* key,
          std::string_view what,
          const Args& args) {
  const std::string& value = Need(args, 0, command, what);
  if (std::string(key) == "target") {
    EnsureInView(tab, value);
  }
  PrintActed(Rpc(method,
                 Object({{"tab", Str(tab)},
                         {key, Str(value)},
                         {"wait", Str(WaitMode(Rest(args, 1)))},
                         {"wait_ms", Json::Number(kWaitMs)},
                         {"person", Str(Person())}}),
                 RpcTimeoutMs() + kWaitMs));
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
int ViewRemote(const std::string& host,
               const std::string& given,
               const Args& args) {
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
  std::optional<std::string> tab = given;
  if (!remote_args.empty()) {
    // Opened under its own name, not as the agent's; open prints the tab's
    // id first.
    if (!given.empty()) {
      remote_args += " -t " + ShellQuote(given);
    }
    tab = Ssh(ssh, host, "AIRSIDE_PERSON=view airside open" + remote_args);
    if (!tab) {
      Die("couldn't open it on " + host);
    }
    tab = tab->substr(0, tab->find('\n'));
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

// What open prints: the tab's id on its own line (to pass with -t), then a
// line for people; --json: {tab, title, url}.
void PrintOpened(const Json& tab, bool into, const Args& args) {
  const std::string board = tab.FindString("board");
  if (Flag(args, "json")) {
    Out(Object({{"tab", Str(Id(tab))},
                {"title", Str(tab.FindString("title"))},
                {"url", Str(tab.FindString("url"))},
                {"board", board.empty() ? Json() : Str(board)}})
            .Write() +
        "\n");
    return;
  }
  const std::string title = tab.FindString("title");
  const Json* timed_out = tab.Find("timed_out");
  Out(Id(tab) + "\n" + (into ? "loaded in " + Id(tab) : "opened a new tab") +
      ": " + (title.empty() ? std::string("(untitled)") : title) + "  " +
      tab.FindString("url") +
      (timed_out && timed_out->boolean()
           ? "  (still loading after " + std::to_string(kWaitMs / 1000) +
                 " s)"
           : "") +
      "\n(-t " + Id(tab) + " with every command for this tab)\n");
  if (board.empty() || into) {
    return;
  }
  const std::string page = tab.FindString("page");
  // The board, so the run's next tabs go on it too.
  const Json info = Rpc("board.get", Object({{"id", Str(board)}}));
  const std::string board_title = info.FindString("title");
  const Json* titled = info.Find("titled");
  Out("board " + board + ": " +
      (board_title.empty() ? std::string("(untitled)") : board_title) +
      (page.empty() ? std::string() : ", page " + page) +
      (titled && titled->boolean()
           ? std::string()
           : "  (name it: airside board title \"<your task>\" -b " + board + ")") +
      "\n(open <url> --from=" + Id(tab) +
      " opens another tab from this page, on this board)\n");
}

// "5 min ago" ...
std::string Ago(double when) {
  const double seconds = static_cast<double>(time(nullptr)) - when;
  if (seconds < 60) {
    return "just now";
  }
  if (seconds < 3600) {
    return std::to_string(static_cast<int>(seconds / 60)) + " min ago";
  }
  if (seconds < 86400) {
    return std::to_string(static_cast<int>(seconds / 3600)) + " h ago";
  }
  const int days = static_cast<int>(seconds / 86400);
  return days == 1 ? std::string("yesterday") : std::to_string(days) + " days ago";
}

double NumberAt(const Json& object, std::string_view key) {
  const Json* value = object.Find(key);
  return value && value->type() == Json::Type::kNumber ? value->number() : 0;
}

// The board -b names (an id, or the latest board with that title), else
// $AIRSIDE_BOARD's.
std::string BoardId(const Args& args) {
  std::string given = Opt(args, "board", "");
  if (given.empty()) {
    given = Env("AIRSIDE_BOARD");
  }
  if (given.empty() || given == "1") {
    Die("which board? pass -b <id> (airside board ls lists them)",
        kExitApiError);
  }
  if (IsBoardId(given)) {
    return given;
  }
  for (const Json& board : Rpc("board.list", Json::Object()).items()) {
    if (board.FindString("title") == given) {
      return Id(board);
    }
  }
  Die("no board titled \"" + given + "\" (airside board ls lists them)",
      kExitApiError);
}

// A page of a board, in a line: how it was reached, its host and title.
std::string PageLine(const Json& page) {
  std::string url = page.FindString("url");
  std::string host = url;
  if (const size_t scheme = url.find("://"); scheme != std::string::npos) {
    host = url.substr(scheme + 3);
    host = host.substr(0, host.find('/'));
  }
  if (host.starts_with("www.")) {
    host = host.substr(4);
  }
  const std::string title = page.FindString("title");
  return page.FindString("cause") + "  " + host + "  " +
         (title.empty() ? std::string("(untitled)") : title) + "  (" +
         Id(page, "tab") + ", " + Id(page) + ")";
}

// airside board [ls | show | title | close | forget]
int Board(const Args& args) {
  const std::string what =
      args.empty() || args[0].starts_with("--") ? "ls" : args[0];
  if (what == "ls") {
    const Json boards = Rpc("board.list", Json::Object());
    if (Flag(args, "json")) {
      Out(boards.Write(/*pretty=*/true) + "\n");
      return 0;
    }
    if (boards.items().empty()) {
      Out("no boards yet (airside open <url> --board=\"<your task>\" starts one)\n");
    }
    for (const Json& board : boards.items()) {
      const Json* open = board.Find("open_tabs");
      const size_t tabs = open ? open->items().size() : 0;
      const int pages = static_cast<int>(NumberAt(board, "pages"));
      Out(Id(board) + "  " + board.FindString("title") + "  " +
          std::to_string(tabs) + (tabs == 1 ? " tab" : " tabs") + " open, " +
          std::to_string(pages) + (pages == 1 ? " page" : " pages") + ", " +
          Ago(NumberAt(board, "active")) + "\n");
    }
    return 0;
  }
  const std::string id = BoardId(Rest(args, 1));
  if (what == "show") {
    const Json board = Rpc("board.get", Object({{"id", Str(id)}}));
    if (Flag(args, "json")) {
      Out(board.Write(/*pretty=*/true) + "\n");
      return 0;
    }
    Out(id + "  " + board.FindString("title") + "\n");
    const Json* nodes = board.Find("nodes");
    if (!nodes || nodes->items().empty()) {
      Out("  no pages yet\n");
      return 0;
    }
    // Depth first, children in order: the tree as Airside draws it.
    std::vector<std::pair<const Json*, int>> stack;
    for (auto it = nodes->items().rbegin(); it != nodes->items().rend(); ++it) {
      if (it->FindString("parent").empty()) {
        stack.emplace_back(&*it, 0);
      }
    }
    while (!stack.empty()) {
      const auto [page, depth] = stack.back();
      stack.pop_back();
      Out(std::string(static_cast<size_t>(depth) * 2 + 2, ' ') + PageLine(*page) +
          "\n");
      for (auto it = nodes->items().rbegin(); it != nodes->items().rend();
           ++it) {
        if (it->FindString("parent") == Id(*page)) {
          stack.emplace_back(&*it, depth + 1);
        }
      }
    }
    return 0;
  }
  if (what == "title") {
    const std::string& title = Need(args, 1, "board title", "<title>");
    const Json board = Rpc("board.rename",
                           Object({{"id", Str(id)}, {"title", Str(title)}}));
    Out(id + "  " + board.FindString("title") + "\n");
    return 0;
  }
  if (what == "close" || what == "forget") {
    Rpc(what == "close" ? "board.close" : "board.forget",
        Object({{"id", Str(id)}}));
    Out(what == "close" ? id + " closed (its tabs; it stays in the list)\n"
                        : id + " deleted, with its pages\n");
    return 0;
  }
  Die("airside board ls | show | title | close | forget (airside help)",
      kExitUsage);
}

// airside view -t <id> | <url> ...: the tab (or a new one) in this terminal.
int View(const std::string& given, const Args& args) {
  std::string tab = given;
  if (!args.empty() && !args[0].starts_with("--")) {
    tab = Id(OpenTab(args, given));
    Err("airside: " + std::string(given.empty() ? "opened " : "loaded in ") +
        tab + "\n");
  }
  const std::string viewer = FindViewer();
  Exec({viewer, "--socket", SocketPath(), tab});
  Die("can't run " + viewer);
}

}  // namespace

int PageCommand(const std::string& command,
                const std::vector<std::string>& given) {
  if (command == "tab") {
    Die("there's no current tab any more: pass -t <id> to each command "
        "(airside ls lists them)",
        kExitApiError);
  }
  // The tab first (-t <id>, anywhere; cli/flags.h), checked against what
  // the command takes.
  // -b <board> is --board=<board> (open, view, board).
  const std::vector<std::string> boarded =
      command == "open" || command == "view" || command == "board"
          ? BoardFlag(given)
          : given;
  const TabArgs taken = TakeTabs(command, boarded);
  if (!taken.error.empty()) {
    Die(taken.error, kExitApiError);
  }
  const std::vector<std::string>& tabs = taken.tabs;
  const std::string tab = tabs.empty() ? std::string() : tabs[0];
  // Flags may come anywhere (`open --profile x <url>`), with their values
  // as --name=value or --name value: the commands read their words first,
  // then the flags as --name=value (cli/flags.h).
  const Args args = ArrangePageArgs(command, taken.rest);
  if (command == "view") {
    const std::string host = Opt(args, "ssh", "");
    if (!host.empty() && host != "1") {
      return ViewRemote(host, tab, args);
    }
  }
  // No server: on a Mac, Airside starts (it runs it), and the command goes
  // on.
  if (!IsSocket(SocketPath()) && !StartOnDemand()) {
    Err("airside: server not running (" + SocketPath() + ")\n");
    return kExitNoServer;
  }
  if (command == "ls") {
    return List(args);
  } else if (command == "board") {
    return Board(args);
  } else if (command == "open") {
    PrintOpened(OpenTab(args, tab), !tab.empty(), args);
    return 0;
  } else if (command == "go") {
    return Go(tab, args);
  } else if (command == "back" || command == "forward") {
    return History(tab, command, args);
  } else if (command == "proxy") {
    return Proxy(tab, args);
  } else if (command == "view") {
    return View(tab, args);
  } else if (command == "socket") {
    Out(SocketPath() + "\n");
    return 0;
  } else if (command == "close") {
    return Close(tabs, args);
  } else if (command == "click") {
    return Click(tab, args);
  } else if (command == "hover") {
    return Input(tab, "input.hover", command, "target", "<target>", args);
  } else if (command == "type") {
    return Type(tab, args);
  } else if (command == "read") {
    return Read(tab, args);
  } else if (command == "press") {
    return Input(tab, "input.press", command, "keys", "<keys>", args);
  } else if (command == "scroll") {
    return Scroll(tab, args);
  } else if (command == "drag") {
    return Drag(tab, args);
  } else if (command == "pinch") {
    return Pinch(tab, args);
  } else if (command == "draw") {
    return Draw(tab, args);
  } else if (command == "menu") {
    return Menu(tab, args);
  } else if (command == "select") {
    return Select(tab, args);
  } else if (command == "downloads") {
    return Downloads(tab, args);
  } else if (command == "clipboard") {
    return Clipboard(tab, args);
  } else if (command == "permission") {
    return Permission(tab, args);
  } else if (command == "popups") {
    return Popups(tab, args);
  } else if (command == "dialog") {
    return Dialog(tab, args);
  } else if (command == "pause" || command == "continue") {
    return Control(tab, command == "pause");
  } else if (command == "own" || command == "disown") {
    return Own(tab, command == "own", args);
  } else if (command == "show") {
    return Show(tab, args);
  } else if (command == "share") {
    return Share(tab, args);
  } else if (command == "find") {
    return Find(tab, args);
  } else if (command == "eval") {
    return Eval(tab, args);
  } else if (command == "shot") {
    return Shot(tab, args);
  } else if (command == "window") {
    Rpc("tab.open_window", Object({{"id", Str(tab)}}));
    return 0;
  } else if (command == "background") {
    Rpc("tab.close_window", Object({{"id", Str(tab)}}));
    return 0;
  } else if (command == "viewport") {
    return Viewport(tab, args);
  }
  Die("unknown command " + command + " (airside help)");
}

}  // namespace airside::cli
