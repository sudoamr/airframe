// airside ls, open, click, type, eval, show ...: driving pages like a person,
// on the server's API (docs/api.md). There's no current tab: each command
// that acts on a tab names it with -t <id> (cli/flags.h, TakeTabs), so
// agents working at once never cross.

#include <signal.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cmath>
#include <initializer_list>
#include <memory>
#include <optional>
#include <sstream>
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

// `airside help`: what an agent needs, short.
const char kPageHelp[] =
    R"(  Tabs
    airside ls                                 tabs, prompts and last user activity
    airside take -t t_12                       take control and read an existing tab
    airside open --fresh https://example.org --read
                                               temporary profile; tab id on line one
    airside open --profile Work <url>          named profile (created if new)
    airside show -t t_12 "Your turn"           hand over until Done (also --link)
    airside close -t t_12

  Page
    airside read -t t_12                       text with targets like [4 button: Save]
    airside click @4 -t t_12 --read            click, wait for navigation, read
    airside type @2 "Kyoto" -t t_12 --submit --until="Results"
    airside upload @5 photo.jpg -t t_12        choose files through a button or input
    airside drop @6 photo.jpg -t t_12          drop files; drag @2 @6 moves an element
    airside prompts -t t_12                    browser questions and how to answer
    airside permission block -t t_12 --id=8 --read    or allow [--once], dismiss
    airside dialog accept "Iris" -t t_12 --id=9 --read
    --id is optional; it prevents answering a different prompt.

  Targets: @number from this page, x,y in the viewport, or css=<selector>.
  --read returns the page after an action. --until=TEXT or --until=css=SELECTOR
  waits for a result and reads it. --json with either returns one object.
  More: go, back, forward, reload, press, select, hover, scroll, shot, eval,
        dialog, menu, popups, downloads, clipboard, viewport, proxy, view.

  airside <command> --help    airside help pages | network | server | all
)";

const char kReadHelp[] =
    R"(  Page actions: --read returns the resulting page (a new tab if one opened).
  Click and Enter also wait briefly for an unchanged page to update.
  --until="Saved" or --until=css=#results waits for visible text or an element,
  then reads. Also works on read itself. --timeout=10 (seconds, max 300).
  An unmet condition exits 1 with the latest page, early for a browser prompt.
  --all removes the read limit; --json returns one object including the tab id.

)";

// `airside help pages`: every page command, with its options.
const char kPagesHelp[] =
    R"(  Every command that acts on a tab names it: -t <id> (or --tab=<id>), anywhere in
  the line. No tab: ls, open, share, downloads get|cancel|send.
  A tab or --profile=<name|id> (its profile's): proxy, downloads, clipboard.
  One or more: close. One: everything else.

  airside ls [--json]              the profiles and their tabs (yours: tabs you opened, as
                                  AIRSIDE_PERSON, or that your pages opened), control and
                                  last user activity (kind and time, not what they typed)
  airside take -t <id> [--json]    take a tab for agent input and read it. A user click, key,
                                  scroll or Pause can take it back. While paused, CLI input
                                  returns immediately without queueing. An open show lasts
                                  until Done or dismissal.
  airside open <url> (--profile=<name|id> | --fresh) [--viewport=<w>x<h>] [--wait=dom|load|none]
                                  a new tab; prints its id on the first line (t_12), then
                                  "opened a new tab: <title> <url>". Choose a profile by id or
                                  name; a new name makes a saved profile.
                                  --fresh: a new temporary profile (no cookies), erased when its
                                  last tab closes; reuse it with --profile=<its id>
                                  --proxy=socks5://user:pass@host:port (or http://...): with --fresh,
                                  the profile's traffic (and WebRTC, with SOCKS5) leaves through it
                                  --viewport=390x844: the page that size from the start
                                  Returns once the page can be used (--wait=dom; load: everything;
                                  none: at once), at most 30 s. Airside draws your tabs as one
                                  board, with arrows from the pages that led to them
  airside go <url> -t <id> [--wait=dom|load|none]
                                  load <url> in the tab, as typed in the address bar; waits as
                                  open does; prints "navigated: <title> <url>"
  airside back -t <id> [--wait=dom|load|none]     as the toolbar's Back button
  airside forward -t <id> [--wait=dom|load|none]  as the toolbar's Forward button
  airside reload -t <id>           reload and wait for the page
  airside read -t <id> [--all] [--json]
                                  the page for an agent: title, URL, its text in reading order
                                  with links, buttons and fields numbered in place
                                  ([12 link: Osaka], [7 email: Email = ""]); act on them with
                                  @12 as the target. Cut at 12000 characters (--all: none)
  airside click <target> -t <id> [--count=2] [--hold=1200] [--right]
                                  an element out of view is scrolled to first. If it navigates,
                                  waits for the new page as open does (--wait); prints what
                                  happened: "navigated: <title> <url>", a dialog, or a new tab
                                  with its id ("opened a new tab: t_13 …"; -t t_13 to use it)
  airside hover <target> -t <id>
  airside type [<target>] <text> -t <id> [--paste | --keys] [--submit]
                                  into whatever has focus (or the field <target>, clicked
                                  first), at a fast typist's speed; text over 100 characters
                                  goes in as a paste (through the profile's own clipboard);
                                  --paste / --keys: always paste / always type; --submit: press Enter
                                  for literal flags: airside type @2 -t t_12 --read -- --help
  airside press <keys> -t <id>     Enter, Tab, Shift+Tab, Meta+a (Control+a on Linux) ...
                                  (waits for a page it navigates to, as click)
  airside scroll <dy> -t <id> [--dx=N] [--at=<target>]   two-finger trackpad swipes;
                                  prints where the page is now
  airside select <target> <label> -t <id>   click a <select> and pick <label> from its menu
  airside pinch <scale> -t <id> [--at=<target>]   trackpad pinch: 2 zooms in, 0.5 out
  airside upload <target> <file>... -t <id>   click and choose one or more local files
                                  (already open? dialog accept <file>...)
  airside drop <target> <file>... -t <id>   drop local files on a drop zone
  airside drag <from> <to> -t <id> [--hold=400]   --hold: long-press before moving
  airside draw <x,y> <x,y> ... -t <id>   freehand stroke with the button held
  airside draw --loop=<x,y,r> -t <id>    a loop around a point
  airside shot [<file>] -t <id> [--full]
                                  the viewport as an image, made for agents: CSS px (1x), JPEG,
                                  at most 1568 px on the long side; --full: device px (2x on a
                                  Retina Mac), PNG. The file's .png, .webp or .jpg picks the
                                  format. Default $TMPDIR/airside-<tab>.jpg; prints
                                  "<file> <width>x<height> <size>"
  airside eval <js> -t <id> [--timeout=30]   JavaScript in an isolated world (invisible to
                                  the page); prints its last value as JSON. A promise is awaited
                                  and await works at the top: eval 'await (await fetch("/api")).json()'
  airside prompts -t <id> [--json] dialogs, permissions, menus and blocked pop-ups
                                  dialog, permission and menu answers take --id=<prompt id>
                                  to match exactly the question shown, even if it changed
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
  airside menu <label> | '#<n>'      pick an item (by its label, or its number)
  airside menu dismiss             close it (Esc)
  airside permission -t <id> [allow [--once] | block | dismiss]
                                  site permission (camera, location, cross-site storage, etc.).
                                  block can persist; dismiss closes without choosing.
                                  --once when offered. OS permission is separate.
  airside popups -t <id> [open <id>]   pop-ups Chrome's blocker held back; open one (prints
                                  the new tab's id)
  airside show <message> -t <id> [--no-wait]   show the tab to the user (a card on screen);
                                  waits until they press Done (exit 0) or dismiss it (exit 1)
                                  --link [--ttl=15m]: also a one-time link to the tab that opens
                                  it on any device (their phone): prints the URL (send it to
                                  the user in the chat), then waits the same way
  airside share ls [--json]        show's links that haven't ended
  airside share revoke <id>        end one now
  airside close -t <id> [-t <id>...]   close the tabs (a temporary profile is erased with its
                                  last tab)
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
  airside viewport [<w>x<h> | --reset] -t <id> [--json]
                                  the page's size; <w>x<h> (CSS px) resizes the tab's window so
                                  the page is that size (a real resize), until --reset or the tab
                                  closes. It says when a site could tell the size is odd
  airside proxy [-t <id> | --profile=<name|id>] [<url> | --off | --check] [--json]
                                  a profile's proxy and where it exits (IP, country, time zone);
                                  <url> sets it, --off removes it, --check looks the exit up
                                  again. Requests fail (never go direct) while it can't be
                                  reached. Pass -t or --profile.
  airside view -t <id> | <url> [open's options]   the tab (or <url>, opened as `open` does)
                                  in this terminal: the page drawn with kitty graphics, your
                                  mouse and keyboard on it; Ctrl+Q leaves (the tab stays)
                                  --ssh=<user@host>: a tab on that server, drawn here

<target>: "x,y" (CSS px in the viewport), "css=<selector>" or "@<n>" (read's
numbers). A command with no -t that needs one exits 2: "which tab? pass -t <id>";
a tab that isn't there exits 2 with not_found. Commands give up after 60 s
(RPC_TIMEOUT=<s> to wait longer). Flags may go anywhere, with a value as
--ttl=30m or --ttl 30m; after a bare --, everything is a word (airside type
-t t_1 -- --text).
AIRSIDE_PERSON (default "default"): the agent's name. Same name, same person
(hand size, speed, typing...), so input stays consistent; Airside shows it on the
tabs it drives, and ls marks the tabs it opened (yours).
AIRSIDE_SESSION: the run its tabs' board is for (default: the agent's process,
the first above the shell).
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

// Take one option before arranging positional words. A literal after --
// stays a word, even for commands with variable-length argument lists.
std::string TakeOption(Args& args, std::string_view flag, bool value = true) {
  if (value) {
    args = JoinFlagValues(args, {flag});
  }
  const std::string prefix = std::string(flag) + "=";
  std::string result;
  for (auto it = args.begin(); it != args.end() && *it != "--";) {
    if (*it != flag && !it->starts_with(prefix)) {
      ++it;
      continue;
    }
    if (!result.empty() ||
        (value ? it->size() <= prefix.size() : *it != flag)) {
      Die("expected " + std::string(flag) + (value ? "=<value>" : ""),
          kExitUsage);
    }
    result = value ? it->substr(prefix.size()) : "1";
    it = args.erase(it);
  }
  return result;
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

// List and takeover give the context; subsequent reads only call out
// gestures since the last agent action. JSON always carries the history.
enum class ActivityView { kList, kTake, kRead };

std::string Collaboration(const Json& tab, ActivityView view) {
  std::string text;
  if (const Json* handoff = tab.Find("handoff");
      handoff && handoff->boolean()) {
    text = "handoff open until Done";
  } else if (const Json* paused = tab.Find("paused");
             paused && paused->boolean()) {
    text = "paused by user; resume: airside take -t " + Id(tab);
  } else if (tab.FindString("control") == "person") {
    text = "user tab, available";
  } else if (view == ActivityView::kTake) {
    text = "agent has control";
  }
  const Json* human = tab.Find("last_human");
  const Json* since = human ? human->Find("since_action") : nullptr;
  const bool recent = since && since->boolean();
  if (human && human->Find("at") && (recent || view != ActivityView::kRead)) {
    const auto age = std::max(
        0LL,
        static_cast<long long>(time(nullptr) - human->Find("at")->number()));
    if (!text.empty()) {
      text += "; ";
    }
    text += "last user activity: " + human->FindString("action") + " " +
            std::to_string(age) + "s ago";
    if (recent) {
      text += " (since last agent action)";
    }
  }
  return text.empty() ? "" : "  [" + text + "]";
}

// The server said no (exit 2), for a call on `tab`: a tab it doesn't have
// says so plainly.
[[noreturn]] void DieError(const Reply& reply, const std::string& tab) {
  if (std::optional<std::string> gone = TabNotFound(
          reply.value.FindString("code"), reply.message, tab)) {
    Die(*gone, kExitApiError);
  }
  Die(reply.message, kExitApiError);
}

std::optional<Json> TabInfo(const std::string& tab);
void PrintPrompts(const Json& tab);

// CLI actions don't queue behind a person's work. The check belongs to
// the server, so taking the tab between two calls stops the second action.
Json Rpc(std::string_view method, Json params, int timeout_ms = 0) {
  if (method.starts_with("input.") || method == "tab.navigate" ||
      method == "tab.back" || method == "tab.forward" ||
      method == "tab.reload") {
    params.Set("queue", Json::Bool(false));
  }
  std::string tab = params.FindString("tab");
  if (tab.empty()) {
    tab = params.FindString("id");
  }
  Reply reply = Call(SocketPath(), method, params,
                     timeout_ms > 0 ? timeout_ms : RpcTimeoutMs());
  switch (reply.status) {
    case Reply::Status::kOk:
      return std::move(reply.value);
    case Reply::Status::kError: {
      const std::string code = reply.value.FindString("code");
      if (!tab.empty() && (code == "dialog" || code == "menu")) {
        if (auto info = TabInfo(tab)) {
          if (method == "tab.read" && info->Find("dialog") &&
              info->Find("dialog")->is_object()) {
            // A modal JS dialog stops the renderer. The browser can still
            // describe the tab, and the question is the useful read here.
            return Object({{"title", Str(info->FindString("title"))},
                           {"url", Str(info->FindString("url"))},
                           {"blocked", Json::Bool(true)}});
          }
          PrintPrompts(*info);
        }
      }
      DieError(reply, tab);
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

// The tab's entry in tab.list, or nullopt if it's gone.
std::optional<Json> TabInfo(const std::string& tab) {
  Json tabs = Rpc("tab.list", Object({{"id", Str(tab)}}));
  for (const Json& item : tabs.items()) {
    if (Id(item) == tab) {
      return item;
    }
  }
  return std::nullopt;
}

Json Prompts(const Json& tab) {
  Json prompts = Json::Object();
  for (const char* key :
       {"dialog", "permission_prompt", "menu", "blocked_popups"}) {
    const Json* p = tab.Find(key);
    if (p && (p->is_object() || !p->items().empty())) {
      prompts.Set(key, *p);
    }
  }
  return prompts;
}

// Keep the server's wording, buttons, file types and account choices. Quote
// site-supplied text separately from the commands that answer the question.
void PrintPrompts(const Json& tab) {
  const std::string target = " -t " + Id(tab);
  const Json prompts = Prompts(tab);
  for (const std::string& key : prompts.keys()) {
    const Json& p = *prompts.Find(key);
    if (key == "blocked_popups") {
      for (const Json& popup : p.items()) {
        Out("Blocked pop-up: " + Quote(popup.FindString("url")) +
            "  airside popups open " + Id(popup) + target + "\n");
      }
      continue;
    }
    const std::string flags = target + " --id=" + Id(p);
    if (key == "permission_prompt") {
      Out("Permission: " + Quote(p.FindString("title")) + "\n");
      if (const Json* requests = p.Find("requests")) {
        for (const Json& request : requests->items()) {
          Out("  " + request.Write() + "\n");
        }
      }
      auto choice = [&](const char* action, const char* label) {
        Out("  airside permission " + std::string(action) + flags +
            " --read    # " + Quote(p.FindString(label)) + "\n");
      };
      choice("allow", "allow");
      if (p.Find("allow_once")) {
        choice("allow --once", "allow_once");
      }
      choice("block", "block");
      Out("  airside permission dismiss" + flags + " --read\n");
    } else if (key == "dialog") {
      const std::string kind = p.FindString("kind");
      std::string value;
      if (kind == "file") {
        value = " <file>...";
      } else if (kind == "prompt") {
        value = " [<text>]";
      } else if (kind == "protocol") {
        value = " [--remember]";
      } else if (kind == "passkey" && p.Find("accounts")) {
        value = " <account>";
      }
      Out("Dialog: " + p.Write() + "\n  airside dialog accept" + value + flags +
          " --read\n  airside dialog dismiss" + flags + " --read\n");
    } else {
      Out("Menu: " + p.FindString("kind") + "\n  airside menu" + flags +
          " <label> | dismiss\n");
      if (const Json* items = p.Find("items")) {
        size_t n = 0;
        for (const Json& item : items->items()) {
          if (n == 12) {
            Out("  … airside menu" + target + " for all items\n");
            break;
          }
          Out("  #" + std::to_string(n++) + " " +
              Quote(item.FindString("label")) +
              (item.Find("enabled") && !item.Find("enabled")->boolean()
                   ? " (disabled)"
                   : "") +
              "\n");
        }
      }
    }
  }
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

// A new tab; the Tab, once its page is ready (--wait).
Json OpenTab(const Args& args) {
  const std::string& url = Need(args, 0, "open", "<url>");
  const Args rest = Rest(args, 1);
  const std::string name = Opt(rest, "profile", "");
  const std::string proxy = Opt(rest, "proxy", "");
  const bool fresh = Flag(rest, "fresh");
  const std::string size = Opt(rest, "viewport", "");
  const Json viewport =
      size.empty() ? Json() : ViewportSize(size == "1" ? "" : size);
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
  } else {
    Die("choose --profile=<name|id> (airside ls), or --fresh", kExitUsage);
  }
  Json params = Object({{"profile", profile},
                        {"url", Str(url)},
                        {"person", Str(Person())},
                        {"wait", Str(WaitMode(rest))},
                        {"wait_ms", Json::Number(kWaitMs)}});
  if (!viewport.is_null()) {
    params.Set("viewport", viewport);
  }
  // Its board: the agent's run's (the server draws where it came from).
  if (const std::string session = AgentSession(); !session.empty()) {
    params.Set("session", Str(session));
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
  const std::string id = NeedProfile(tab, args);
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
        Out("  " + id.text() + "  " +
            (title.empty() ? std::string("(untitled)") : title) + "  " +
            tab->FindString("url") +
            (tab->FindString("opened_by") == Person() ? "  (yours)" : "") +
            (Prompts(*tab).keys().empty() ? "" : "  (prompts)") +
            Collaboration(*tab, ActivityView::kList) +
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
int Close(const std::vector<std::string>& tabs) {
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
  if (const std::string focus = result.FindString("focus"); !focus.empty()) {
    line += "; focus: " + focus + " field";
  }
  Out(line + "\n");
  if (tab) {
    PrintPrompts(*tab);
  }
  if (const Json* opened = result.Find("opened");
      opened && opened->is_object()) {
    PrintPrompts(*opened);
  }
}

// Navigation and input share one result shape.
Json Went(const Json& tab) {
  const Json* dialog = tab.Find("dialog");
  Json result = Object(
      {{"tab", tab},
       {"navigated", Json::Bool(!dialog || !dialog->is_object())}});
  if (const Json* timed_out = tab.Find("timed_out")) {
    result.Set("timed_out", *timed_out);
  }
  return result;
}

// airside go <url>: in the tab, as typed in the address bar.
Json Go(const std::string& tab, const Args& args) {
  const std::string& url = Need(args, 0, "go", "<url>");
  const Args rest = Rest(args, 1);
  return Went(Rpc("tab.navigate",
                  Object({{"id", Str(tab)},
                          {"url", Str(url)},
                          {"person", Str(Person())},
                          {"wait", Str(WaitMode(rest))},
                          {"wait_ms", Json::Number(kWaitMs)}}),
                  RpcTimeoutMs() + kWaitMs));
}

// airside back | forward | reload: as the toolbar's buttons.
Json History(const std::string& tab,
             const std::string& command,
             const Args& args) {
  if (command == "reload") {
    return Went(Rpc("tab.reload",
                    Object({{"id", Str(tab)}, {"person", Str(Person())}}),
                    RpcTimeoutMs() + 60000));
  }
  return Went(Rpc("tab." + command,
                  Object({{"id", Str(tab)},
                          {"person", Str(Person())},
                          {"wait", Str(WaitMode(args))},
                          {"wait_ms", Json::Number(kWaitMs)}}),
                  RpcTimeoutMs() + kWaitMs));
}

Json Click(const std::string& tab, const Args& args) {
  const std::string& target = Need(args, 0, "click", "<target>");
  const Args rest = Rest(args, 1);
  EnsureInView(tab, target);
  return Rpc("input.click",
             Object({{"tab", Str(tab)},
                     {"target", Str(target)},
                     {"count", JsonArg(Opt(rest, "count", "1"), "--count")},
                     {"hold_ms", JsonArg(Opt(rest, "hold", "0"), "--hold")},
                     {"button", Str(Flag(rest, "right") ? "right" : "left")},
                     {"wait", Str(WaitMode(rest))},
                     {"wait_ms", Json::Number(kWaitMs)},
                     {"person", Str(Person())}}),
             RpcTimeoutMs() + kWaitMs);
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

Json Scroll(const std::string& tab, const Args& args) {
  const std::string& dy = Need(args, 0, "scroll", "<dy>");
  const Args rest = Rest(args, 1);
  return Rpc("input.scroll",
             Object({{"tab", Str(tab)},
                     {"dy", JsonArg(dy, "<dy>")},
                     {"dx", JsonArg(Opt(rest, "dx", "0"), "--dx")},
                     {"at", Str(Opt(rest, "at", ""))},
                     {"person", Str(Person())}}));
}

Json Drag(const std::string& tab, const Args& args) {
  const std::string& from = Need(args, 0, "drag", "<from>");
  const std::string& to = Need(args, 1, "drag", "<to>");
  const Args rest = Rest(args, 2);
  EnsureInView(tab, from);
  return Rpc("input.drag",
             Object({{"tab", Str(tab)},
                     {"from", Str(from)},
                     {"to", Str(to)},
                     {"hold_ms", JsonArg(Opt(rest, "hold", "0"), "--hold")},
                     {"person", Str(Person())}}));
}

Json Pinch(const std::string& tab, const Args& args) {
  const std::string& scale = Need(args, 0, "pinch", "<scale>");
  const Args rest = Rest(args, 1);
  return Rpc("input.pinch", Object({{"tab", Str(tab)},
                                    {"scale", JsonArg(scale, "<scale>")},
                                    {"at", Str(Opt(rest, "at", ""))},
                                    {"person", Str(Person())}}));
}

Json Draw(const std::string& tab, const Args& args) {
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
  return Rpc("input.draw", Object({{"tab", Str(tab)},
                                   {"points", points},
                                   {"person", Str(Person())}}));
}

// Match the prompt before interpreting its arguments and again in the
// server, where a simultaneous answer from the viewer can race this one.
Json CurrentPrompt(const std::string& tab,
                   const char* key,
                   const std::string& expected) {
  auto info = TabInfo(tab);
  const Json* p = info ? info->Find(key) : nullptr;
  if (!p || !p->is_object() || Id(*p).empty() ||
      (!expected.empty() && expected != Id(*p))) {
    Die("no matching " + std::string(key) + " (airside prompts -t " + tab + ")",
        kExitApiError);
  }
  return *p;
}

int Permission(const std::string& tab,
               const Args& args,
               const std::string& id) {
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
      Object(
          {{"tab", Str(tab)},
           {"decision", Str(decision)},
           {"id", *CurrentPrompt(tab, "permission_prompt", id).Find("id")}}));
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

Json FilePaths(const Args& paths, bool regular) {
  Json files = Json::Array();
  for (const auto& file : paths) {
    const std::string path = AbsolutePath(file);
    if (file.empty() || path.empty()) {
      Die(file + ": invalid path");
    }
    struct stat st;
    if (regular && (stat(path.c_str(), &st) != 0 || !S_ISREG(st.st_mode) ||
                    access(path.c_str(), R_OK) != 0)) {
      Die(file + ": not a readable file");
    }
    files.Append(Str(path));
  }
  return files;
}

Json SendFiles(const std::string& tab,
               const std::string& command,
               const Args& args) {
  const std::string& target = Need(args, 0, command, "<target> <file>...");
  Need(args, 1, command, "<file>...");
  const Json files = FilePaths(Rest(args, 1), true);
  EnsureInView(tab, target);
  Json params = Object({{"tab", Str(tab)},
                        {"target", Str(target)},
                        {"person", Str(Person())},
                        {"wait", Str("dom")}});
  if (command == "drop") {
    params.Set("files", files);
    return Rpc("input.drop", params);
  }
  // Only answer a file picker from this click, never an unrelated dialog,
  // a save panel, or the next question after someone else answered it.
  const Json result = Rpc("input.click", params);
  const Json* current = result.Find("tab");
  const Json* dialog = current ? current->Find("dialog") : nullptr;
  if (!dialog || dialog->FindString("kind") != "file" ||
      (dialog->FindString("mode") != "open" &&
       dialog->FindString("mode") != "open_multiple") ||
      !dialog->Find("id") ||
      (result.Find("navigated") && result.Find("navigated")->boolean())) {
    PrintActed(result);
    Die("click did not open a file picker on this page (airside prompts -t " +
        tab + ")");
  }
  Rpc("tab.dialog", Object({{"tab", Str(tab)},
                            {"id", *dialog->Find("id")},
                            {"accept", Json::Bool(true)},
                            {"files", files}}));
  return Json::Object();
}

int Dialog(const std::string& tab, const Args& args, const std::string& id) {
  const std::string what = args.empty() ? "" : args[0];
  if (what.empty()) {
    if (std::optional<Json> info = TabInfo(tab)) {
      PrintUnlessEmpty(info->Find("dialog"));
    }
    return 0;
  }
  const Json dialog = CurrentPrompt(tab, "dialog", id);
  Json params = Object({{"tab", Str(tab)},
                        {"id", *dialog.Find("id")},
                        {"accept", Json::Bool(what == "accept")}});
  if (what == "dismiss") {
    Rpc("tab.dialog", params);
    return 0;
  }
  if (what != "accept") {
    Die("airside dialog [accept [<text>] | dismiss]");
  }
  const Args rest = Rest(args, 1);
  const std::string kind = dialog.FindString("kind");
  if (kind == "file") {
    params.Set("files", FilePaths(rest, false));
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
void PickFromMenu(const std::string& tab,
                  const std::string& what,
                  const Json& menu) {
  Json params = Object({{"tab", Str(tab)}, {"id", *menu.Find("id")}});
  if (what == "dismiss") {
    params.Set("dismiss", Json::Bool(true));
  } else if (what.size() > 1 && what[0] == '#') {
    params.Set("index", JsonArg(what.substr(1), "#<n>"));
  } else {
    params.Set("label", Str(what));
  }
  Rpc("tab.menu", params);
}

int Menu(const std::string& tab, const Args& args, const std::string& id) {
  if (!args.empty()) {
    PickFromMenu(tab, args[0], CurrentPrompt(tab, "menu", id));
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
    if (auto menu = OpenMenu(tab)) {
      PickFromMenu(tab, label, *menu);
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

// airside share ls | revoke <id> (a link: show --link)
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
  Die("airside share ls, or share revoke <id> (a link to a tab: airside "
      "show <message> --link -t <id>)",
      kExitUsage);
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

bool SupportsRead(const std::string& command) {
  static constexpr std::string_view actions[] = {
      "open",   "go",   "back",   "forward",    "reload", "click", "hover",
      "press",  "type", "scroll", "pinch",      "draw",   "drag",  "select",
      "upload", "drop", "dialog", "permission", "menu",   "take",  "read"};
  return std::ranges::find(actions, command) != std::end(actions);
}

struct ReadOptions {
  ActivityView activity = ActivityView::kRead;
  bool enabled = false;
  bool all = false;
  bool json = false;
  std::string until;
  int timeout_ms = 10000;
};

// Parse before doing anything: a bad wait must not leave a click behind.
ReadOptions TakeReadOptions(const std::string& command, Args& args) {
  ReadOptions options;
  if (!SupportsRead(command)) {
    return options;
  }
  if (command == "take") {
    options.activity = ActivityView::kTake;
  }
  options.until = TakeOption(args, "--until");
  options.enabled = !TakeOption(args, "--read", false).empty() ||
                    command == "read" || command == "take" ||
                    !options.until.empty();
  const std::string seconds = TakeOption(args, "--timeout");
  if (!seconds.empty()) {
    const double n = JsonArg(seconds, "--timeout").number();
    if (options.until.empty() || !(n >= 0.001 && n <= 300)) {
      Die("--timeout needs --until and 0.001 to 300 seconds", kExitUsage);
    }
    options.timeout_ms = static_cast<int>(n * 1000);
  }
  if (options.until == "css=") {
    Die("--until=css=<selector>", kExitUsage);
  }
  if (options.enabled) {
    options.all = !TakeOption(args, "--all", false).empty();
    options.json = !TakeOption(args, "--json", false).empty();
  }
  return options;
}

// Probe just the condition, not a whole numbered snapshot on every tick.
// Poll across document replacements and stop for questions the page needs
// answered before it can make progress.
std::string WaitUntil(const std::string& tab, const ReadOptions& options) {
  if (options.until.empty()) {
    return {};
  }
  using namespace std::chrono;
  const auto deadline = steady_clock::now() + milliseconds(options.timeout_ms);
  const std::string js = options.until.starts_with("css=")
                             ? "((r) => !!r && r.w > 0 && r.h > 0)(" +
                                   LocateScript(options.until) + ")"
                             : "(document.body?.innerText || '').includes(" +
                                   Quote(options.until) + ")";
  const Json params =
      Object({{"tab", Str(tab)}, {"person", Str(Person())}, {"js", Str(js)}});
  for (;;) {
    const auto left =
        duration_cast<milliseconds>(deadline - steady_clock::now());
    if (left.count() <= 0) {
      return "timed out";
    }
    Reply result =
        Call(SocketPath(), "tab.eval", params, static_cast<int>(left.count()));
    if (result.ok() && result.value.boolean()) {
      return {};
    }
    if (steady_clock::now() >= deadline) {
      return "timed out";
    }
    if (auto info = TabInfo(tab)) {
      const Json prompts = Prompts(*info);
      if (prompts.Find("dialog") || prompts.Find("permission_prompt") ||
          prompts.Find("menu")) {
        return "interrupted by a prompt";
      }
    }
    if (!result.ok()) {
      DieError(result, tab);
    }
    SleepMs(static_cast<int>(std::min(left, milliseconds(100)).count()));
  }
}

Json Snapshot(const std::string& tab, int limit) {
  return Rpc("tab.read",
             Object({{"tab", Str(tab)}, {"limit", Json::Number(limit)}}));
}

// airside read, or the last step of an action with --read. A same-page
// click can start a request without navigating. If the numbered page still
// looks exactly as it did before the action, give it a short chance to
// update. Don't delay a visible change, a question, or a user's takeover.
int Read(const std::string& tab,
         const ReadOptions& options,
         const Json* before = nullptr) {
  const std::string error = WaitUntil(tab, options);
  const int status = error.empty() ? 0 : 1;
  const int limit = options.all ? 0 : 12000;
  Json page = Snapshot(tab, limit);
  auto info = TabInfo(tab);
  if (before && !page.Find("blocked")) {
    for (int delay : {80, 160, 240, 320}) {
      if (!info || info->FindString("control") == "person" ||
          !Prompts(*info).keys().empty() || page.Find("blocked") ||
          page.FindString("url") != before->FindString("url") ||
          page.FindString("title") != before->FindString("title") ||
          page.FindString("text") != before->FindString("text")) {
        break;
      }
      SleepMs(delay);
      page = Snapshot(tab, limit);
      info = TabInfo(tab);
    }
  }
  page.Set("tab", Str(tab));
  if (info) {
    page.Set("prompts", Prompts(*info));
    for (const char* key :
         {"control", "paused", "handoff", "last_human", "agent"}) {
      if (const Json* field = info->Find(key)) {
        page.Set(key, *field);
      }
    }
  }
  if (!error.empty()) {
    const std::string reason = error + " waiting for " + Quote(options.until);
    Err("airside: " + reason + "\n");
    page.Set("wait_error", Str(reason));
  }
  if (options.json) {
    Out(page.Write(/*pretty=*/true) + "\n");
    return status;
  }
  if (info) {
    const std::string activity = Collaboration(*info, options.activity);
    if (!activity.empty()) {
      Out(tab + activity + "\n");
    }
    PrintPrompts(*info);
  }
  if (page.Find("blocked")) {
    Out("This dialog pauses the page. Answer with --read to see the page "
        "when it resumes.\n");
    return status;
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
  return status;
}

// airside shot [<file>]: the viewport as an image file, made for agents:
// CSS px (1x), JPEG; --full: device px (2x on a Retina Mac), PNG. A file's
// .png, .webp or .jpg says which.
int Shot(const std::string& tab, const Args& args) {
  std::string file =
      !args.empty() && !args[0].starts_with("--") ? args[0] : std::string();
  const bool full = Flag(args, "full");
  std::string format;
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
  const std::string max = full ? "0" : "1568";
  const std::string path = "/tab/" + tab + "/shot?format=" + format +
                           "&quality=80" +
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
Json Type(const std::string& tab, const Args& args, size_t words, bool submit) {
  if (words != 1 && words != 2) {
    Die("airside type [<target>] <text> (quote text with spaces)", kExitUsage);
  }
  const std::string& text = args[words - 1];
  const Args rest = Rest(args, words);
  const std::string wait = WaitMode(rest);
  if (words == 2) {
    const std::string& target = args[0];
    EnsureInView(tab, target);
    Rpc("input.click", Object({{"tab", Str(tab)},
                               {"target", Str(target)},
                               {"person", Str(Person())}}));
  }
  Json params = Object({{"tab", Str(tab)},
                        {"text", Str(text)},
                        {"wait", Str(wait)},
                        {"wait_ms", Json::Number(kWaitMs)},
                        {"person", Str(Person())}});
  if (Flag(rest, "paste")) {
    params.Set("paste", Json::Bool(true));
  } else if (Flag(rest, "keys")) {
    params.Set("paste", Json::Bool(false));
  }
  // A person types about 10 characters a second.
  Json result =
      Rpc("input.type", params,
          RpcTimeoutMs() + kWaitMs + static_cast<int>(text.size()) * 300);
  const Json* current = result.Find("tab");
  if (!submit || !current || result.Find("opened") ||
      (result.Find("navigated") && result.Find("navigated")->boolean()) ||
      (current->Find("dialog") && current->Find("dialog")->is_object())) {
    return result;
  }
  return Rpc("input.press",
             Object({{"tab", Str(tab)},
                     {"keys", Str("Enter")},
                     {"person", Str(Person())},
                     {"wait", Str(wait)},
                     {"wait_ms", Json::Number(kWaitMs)}}),
             RpcTimeoutMs() + kWaitMs);
}

// Input with one word and the person: hover, press.
Json Input(const std::string& tab,
           std::string_view method,
           std::string_view command,
           const char* key,
           std::string_view what,
           const Args& args) {
  const std::string& value = Need(args, 0, command, what);
  if (std::string(key) == "target") {
    EnsureInView(tab, value);
  }
  return Rpc(method,
             Object({{"tab", Str(tab)},
                     {key, Str(value)},
                     {"wait", Str(WaitMode(Rest(args, 1)))},
                     {"wait_ms", Json::Number(kWaitMs)},
                     {"person", Str(Person())}}),
             RpcTimeoutMs() + kWaitMs);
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
    tab = Ssh(ssh, host, "AIRSIDE_PERSON=view airside open" + remote_args);
    if (!tab) {
      Die("couldn't open it on " + host);
    }
    tab = tab->substr(0, tab->find('\n'));
  }
  const std::optional<std::string> status =
      Ssh(ssh, host, "airside server status --json");
  const std::optional<Json> parsed =
      status ? Json::Parse(*status) : std::nullopt;
  const std::optional<std::string> remote_socket =
      parsed ? std::optional<std::string>(parsed->FindString("socket"))
             : std::nullopt;
  if (!remote_socket || remote_socket->empty()) {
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
// line for people.
void PrintOpened(const Json& tab) {
  const std::string title = tab.FindString("title");
  const Json* timed_out = tab.Find("timed_out");
  Out(Id(tab) + "\nopened a new tab: " + (title.empty() ? std::string("(untitled)") : title) + "  " +
      tab.FindString("url") +
      (timed_out && timed_out->boolean()
           ? "  (still loading after " + std::to_string(kWaitMs / 1000) +
                 " s)"
           : "") +
      "\n(-t " + Id(tab) + " with every command for this tab)\n");
}

// airside view -t <id> | <url> ...: the tab (or a new one) in this terminal.
int View(const std::string& given, const Args& args) {
  std::string tab = given;
  if (!args.empty() && !args[0].starts_with("--")) {
    tab = Id(OpenTab(args));
    Err("airside: opened " + tab + "\n");
  }
  const std::string viewer = FindViewer();
  Exec({viewer, "--socket", SocketPath(), tab});
  Die("can't run " + viewer);
}

}  // namespace

// One source for the reference and per-command help. Each synopsis starts
// with two spaces and the command; indented lines describe that form.
std::string PageCommandHelp(const std::string& command) {
  std::istringstream pages(kPagesHelp);
  const std::string heading = "  airside " + command + " ";
  bool include = false;
  std::string help;
  for (std::string line; std::getline(pages, line);) {
    if (line.starts_with("  airside ")) {
      include = line.starts_with(heading);
    } else if (line.empty()) {
      include = false;
    }
    if (include) {
      help += line + "\n";
    }
  }
  if (!help.empty() && SupportsRead(command)) {
    if (command == "dialog" || command == "permission" || command == "menu") {
      help +=
          "  Optional --id=<prompt id> answers only that question (airside "
          "prompts -t "
          "<id>).\n";
    }
    if (help.find("<target>") != std::string::npos || command == "drag") {
      help +=
          "  Target: @number from read, x,y in the viewport, or "
          "css=<selector>.\n";
    }
    help += "\n";
    help += kReadHelp;
  }
  return help;
}

int PageCommand(const std::string& command,
                const std::vector<std::string>& given) {
  if (command == "tab") {
    Die("there's no current tab any more: pass -t <id> to each command "
        "(airside ls lists them)",
        kExitApiError);
  }
  // The tab first (-t <id>, anywhere; cli/flags.h), checked against what
  // the command takes.
  const TabArgs taken = TakeTabs(command, given);
  if (!taken.error.empty()) {
    Die(taken.error, kExitApiError);
  }
  const std::vector<std::string>& tabs = taken.tabs;
  const std::string tab = tabs.empty() ? std::string() : tabs[0];
  // Flags may come anywhere (`open --profile x <url>`), with their values
  // as --name=value or --name value: the commands read their words first,
  // then the flags as --name=value (cli/flags.h).
  Args rest = taken.rest;
  std::string prompt_id;
  if (command == "dialog" || command == "permission" || command == "menu") {
    prompt_id = TakeOption(rest, "--id");
  }
  const ReadOptions read = TakeReadOptions(command, rest);
  const bool submit =
      command == "type" && !TakeOption(rest, "--submit", false).empty();
  size_t words = 0;
  const Args args = ArrangePageArgs(command, rest, &words);
  if (submit && WaitMode(Rest(args, words)) == "none") {
    Die("--submit needs --wait=dom or load", kExitUsage);
  }
  std::optional<Json> before;
  auto after = [&](const Json& result) {
    const Json* closed = result.Find("tab_closed");
    if (closed && closed->boolean()) {
      if (read.json) {
        Out(result.Write() + "\n");
      } else {
        PrintActed(result);
      }
      return 0;
    }
    if (read.enabled) {
      const Json* opened = result.Find("opened");
      const std::string id = opened && opened->is_object() ? Id(*opened) : tab;
      if (id != tab && !read.json) {
        Out("opened a new tab: " + id + " (-t " + id + ")\n");
      }
      const Json* field = result.Find("field");
      const Json* navigated = result.Find("navigated");
      const bool same_page = id == tab && !(field && field->boolean()) &&
                             !(navigated && navigated->boolean());
      return Read(id, read, same_page && before ? &*before : nullptr);
    }
    if (command == "scroll") {
      PrintScroll(tab);
    } else {
      PrintActed(result);
    }
    return 0;
  };
  auto answered = [&](int status) {
    return status == 0 && read.enabled ? Read(tab, read) : status;
  };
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
  if (read.enabled && read.until.empty() &&
      (command == "click" || submit ||
       (command == "press" && !args.empty() && args.front() == "Enter")) &&
      WaitMode(Rest(args, words)) != "none") {
    before = Snapshot(tab, read.all ? 0 : 12000);
  }
  if (command == "ls") {
    return List(args);
  } else if (command == "open") {
    const Json made = OpenTab(args);
    if (read.enabled) {
      if (!read.json) {
        Out(Id(made) + "\n");
      }
      return Read(Id(made), read);
    }
    PrintOpened(made);
    PrintPrompts(made);
    return 0;
  } else if (command == "go") {
    return after(Go(tab, args));
  } else if (command == "back" || command == "forward" || command == "reload") {
    return after(History(tab, command, args));
  } else if (command == "proxy") {
    return Proxy(tab, args);
  } else if (command == "view") {
    return View(tab, args);
  } else if (command == "close") {
    return Close(tabs);
  } else if (command == "click") {
    return after(Click(tab, args));
  } else if (command == "hover") {
    return after(
        Input(tab, "input.hover", command, "target", "<target>", args));
  } else if (command == "type") {
    return after(Type(tab, args, words, submit));
  } else if (command == "take" || command == "read") {
    if (command == "take") {
      if (!args.empty()) {
        Die("airside take -t <id> [--json]", kExitUsage);
      }
      Rpc("tab.take", Object({{"tab", Str(tab)}, {"person", Str(Person())}}));
    }
    return Read(tab, read);
  } else if (command == "press") {
    return after(Input(tab, "input.press", command, "keys", "<keys>", args));
  } else if (command == "scroll") {
    return after(Scroll(tab, args));
  } else if (command == "upload" || command == "drop") {
    return after(SendFiles(tab, command, args));
  } else if (command == "drag") {
    return after(Drag(tab, args));
  } else if (command == "pinch") {
    return after(Pinch(tab, args));
  } else if (command == "draw") {
    return after(Draw(tab, args));
  } else if (command == "menu") {
    return args.empty() && read.enabled ? Read(tab, read)
                                        : answered(Menu(tab, args, prompt_id));
  } else if (command == "prompts") {
    auto info = TabInfo(tab);
    if (!info) {
      Die("no tab " + tab + " (airside ls)", kExitApiError);
    }
    if (Flag(args, "json")) {
      Out(Prompts(*info).Write() + "\n");
    } else if (Prompts(*info).keys().empty()) {
      Out("No pending prompts.\n");
    } else {
      PrintPrompts(*info);
    }
    return 0;
  } else if (command == "select") {
    return answered(Select(tab, args));
  } else if (command == "downloads") {
    return Downloads(tab, args);
  } else if (command == "clipboard") {
    return Clipboard(tab, args);
  } else if (command == "permission") {
    return args.empty() && read.enabled
               ? Read(tab, read)
               : answered(Permission(tab, args, prompt_id));
  } else if (command == "popups") {
    return Popups(tab, args);
  } else if (command == "dialog") {
    return args.empty() && read.enabled
               ? Read(tab, read)
               : answered(Dialog(tab, args, prompt_id));
  } else if (command == "show") {
    return Show(tab, args);
  } else if (command == "share") {
    return Share(args);
  } else if (command == "eval") {
    return Eval(tab, args);
  } else if (command == "shot") {
    return Shot(tab, args);
  } else if (command == "viewport") {
    return Viewport(tab, args);
  }
  Die("unknown command " + command + " (airside help)");
}

}  // namespace airside::cli
