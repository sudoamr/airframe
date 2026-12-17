#include "airside/browser/tools.h"

#include <algorithm>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

#include "base/base64.h"
#include "base/containers/span.h"
#include "base/files/file_path.h"
#include "base/files/file_util.h"
#include "base/functional/bind.h"
#include "base/json/json_reader.h"
#include "base/json/json_writer.h"
#include "base/location.h"
#include "base/memory/raw_ptr_exclusion.h"
#include "base/memory/weak_ptr.h"
#include "base/strings/string_number_conversions.h"
#include "base/strings/string_split.h"
#include "base/strings/string_util.h"
#include "base/strings/utf_string_conversions.h"
#include "base/task/sequenced_task_runner.h"
#include "build/build_config.h"
#include "airside/browser/app.h"
#include "airside/browser/c_api.h"
#include "airside/browser/clipboard.h"
#include "airside/browser/dialogs.h"
#include "airside/browser/input/driver.h"
#include "airside/browser/input/page_scripts.h"
#include "airside/browser/menus.h"
#include "airside/browser/network/tab_network.h"
#include "airside/browser/skp_capture.h"
#include "airside/browser/tab.h"
#include "airside/browser/tab_handle.h"
#include "airside/public/airframe.h"

namespace airframe {

namespace {

// ---- How tools are declared ------------------------------------------------

enum class Type {
  kString,
  kTarget,  // "x,y" (CSS px in the viewport), "css=<selector>" or "@<n>"
  kInteger,
  kNumber,
  kPoints,  // [[x, y], ...], CSS px in the viewport
  kBool,
  kJson,  // any JSON (an object or a list)
};

const char* TypeName(Type type) {
  switch (type) {
    case Type::kString:
      return "string";
    case Type::kTarget:
      return "target";
    case Type::kInteger:
      return "integer";
    case Type::kNumber:
      return "number";
    case Type::kPoints:
      return "points";
    case Type::kBool:
      return "boolean";
    case Type::kJson:
      return "json";
  }
  return "string";
}

struct Arg {
  const char* name;
  Type type;
  bool required;
  const char* doc;
  // For strings: the values it takes, "|"-separated; null: any.
  const char* values = nullptr;
};

// What a tool needs of the page before it runs.
enum class Needs {
  // Nothing: it runs whatever the page shows (a compositor copy).
  kNothing,
  // To read it: refused while a dialog stops the page's script.
  kPage,
  // A person's hand on it: refused while any dialog is up (it's modal to
  // the tab), and waits while the person has the page.
  kHand,
};

using Run = void (*)(Tab& tab, const base::DictValue& args, Driver::Done done);

struct Tool {
  const char* name;
  const char* doc;
  // A static table's own arrays: nothing to protect.
  RAW_PTR_EXCLUSION base::span<const Arg> args;
  const char* result;
  Needs needs;
  Run run;
  // Debug only: exists while SkpCaptureEnabled() (AIRSIDE_SKP_CAPTURE=1).
  bool debug = false;
};

// ---- The handlers ------------------------------------------------------------

std::string Str(const base::DictValue& args, const char* key) {
  const std::string* s = args.FindString(key);
  return s ? *s : std::string();
}

// The simulated person behind the input: same name, same hands.
Driver* DriverOf(Tab& tab, const base::DictValue& args) {
  const std::string person = Str(args, "person");
  return tab.DriverFor(person.empty() ? "default" : person);
}

void Click(Tab& tab, const base::DictValue& args, Driver::Done done) {
  DriverOf(tab, args)->Click(Str(args, "target"),
                             args.FindInt("count").value_or(1),
                             args.FindInt("hold_ms").value_or(0),
                             Str(args, "button") == "right", Str(args, "when"),
                             std::move(done));
}

void Hover(Tab& tab, const base::DictValue& args, Driver::Done done) {
  DriverOf(tab, args)->Hover(Str(args, "target"), std::move(done));
}

// Longer text goes in as a paste: what a person would copy rather than
// type out (a message, an address, a URL).
constexpr size_t kPasteOver = 100;

void TypeText(Tab& tab, const base::DictValue& args, Driver::Done done) {
  const std::u16string text = base::UTF8ToUTF16(Str(args, "text"));
  if (args.FindBool("paste").value_or(text.size() > kPasteOver)) {
    // On the profile's own clipboard (never the person's), then pasted.
    WriteClipboardText(tab.contents(), text, /*copied=*/false);
#if BUILDFLAG(IS_MAC)
    DriverOf(tab, args)->Press("Meta+v", std::move(done));
#else
    DriverOf(tab, args)->Press("Control+v", std::move(done));
#endif
    return;
  }
  DriverOf(tab, args)->Type(text, std::move(done));
}

void Press(Tab& tab, const base::DictValue& args, Driver::Done done) {
  DriverOf(tab, args)->Press(Str(args, "keys"), std::move(done));
}

void Scroll(Tab& tab, const base::DictValue& args, Driver::Done done) {
  DriverOf(tab, args)->Scroll(args.FindDouble("dx").value_or(0),
                              args.FindDouble("dy").value_or(0),
                              Str(args, "at"), std::move(done));
}

void Pinch(Tab& tab, const base::DictValue& args, Driver::Done done) {
  DriverOf(tab, args)->Pinch(args.FindDouble("scale").value_or(1),
                             Str(args, "at"), std::move(done));
}

void Drop(Tab& tab, const base::DictValue& args, Driver::Done done) {
  const auto* files = args.FindList("files");
  if (!files || files->empty()) {
    std::move(done).Run(base::unexpected("files: expected a list of paths"));
    return;
  }
  content::DropData data;
  for (const auto& file : *files) {
    if (!file.is_string() || file.GetString().find('\0') != std::string::npos) {
      std::move(done).Run(base::unexpected("files: expected a file path"));
      return;
    }
    const auto path = base::FilePath::FromUTF8Unsafe(file.GetString());
    if (!path.IsAbsolute() || !base::PathExists(path) || base::DirectoryExists(path)) {
      std::move(done).Run(base::unexpected("not a file: " + file.GetString()));
      return;
    }
    data.filenames.emplace_back(path, path.BaseName());
  }
  DriverOf(tab, args)->Drop(Str(args, "target"), std::move(data), std::move(done));
}

void Drag(Tab& tab, const base::DictValue& args, Driver::Done done) {
  DriverOf(tab, args)->Drag(Str(args, "from"), Str(args, "to"),
                            args.FindInt("hold_ms").value_or(0),
                            std::move(done));
}

void Draw(Tab& tab, const base::DictValue& args, Driver::Done done) {
  std::vector<person::Point> points;
  if (const base::ListValue* list = args.FindList("points")) {
    for (const base::Value& v : *list) {
      const base::ListValue& xy = v.GetList();  // checked: [x, y]
      points.push_back({xy[0].GetIfDouble().value_or(0),
                        xy[1].GetIfDouble().value_or(0)});
    }
  }
  DriverOf(tab, args)->Draw(points, std::move(done));
}

void Eval(Tab& tab, const base::DictValue& args, Driver::Done done) {
  DriverOf(tab, args)->Eval(
      Str(args, "js"), std::max(1, args.FindInt("timeout_ms").value_or(30000)),
      std::move(done));
}

// The page for an agent, in one call (page_scripts.h): its text in reading
// order, the elements a person acts on numbered for targets ("@12").
void Read(Tab& tab, const base::DictValue& args, Driver::Done done) {
  Driver::RunScript(
      tab.contents(),
      page_scripts::Read(std::max(0, args.FindInt("limit").value_or(12000))),
      base::BindOnce(
          [](Driver::Done done, base::Value value) {
            if (!value.is_dict()) {
              std::move(done).Run(
                  base::unexpected("failed: can't read the page"));
              return;
            }
            std::move(done).Run(std::move(value));
          },
          std::move(done)));
}

void Screenshot(Tab& tab, const base::DictValue& args, Driver::Done done) {
  tab.CaptureScreenshot(base::BindOnce(
      [](Driver::Done done, std::optional<std::vector<uint8_t>> png) {
        if (!png) {
          std::move(done).Run(base::unexpected("nothing rendered yet"));
          return;
        }
        std::move(done).Run(base::Value(
            base::DictValue().Set("png", base::Base64Encode(*png))));
      },
      std::move(done)));
}

void ClipboardRead(Tab& tab, const base::DictValue& args, Driver::Done done) {
  std::move(done).Run(base::Value(ReadClipboard(tab.contents())));
}

void ClipboardWrite(Tab& tab, const base::DictValue& args, Driver::Done done) {
  WriteClipboardText(tab.contents(), base::UTF8ToUTF16(Str(args, "text")),
                     /*copied=*/false);
  std::move(done).Run(base::Value(base::DictValue()));
}

// network.*: the tab's network debugging (network/tab_network.h).
void Network(const char* tool,
             Tab& tab,
             const base::DictValue& args,
             Driver::Done done) {
  tab.network()->Call(tool, args, std::move(done));
}
#define NETWORK_TOOL(fn, name)                                            \
  void fn(Tab& tab, const base::DictValue& args, Driver::Done done) {     \
    Network(name, tab, args, std::move(done));                            \
  }
NETWORK_TOOL(NetRule, "network.rule")
NETWORK_TOOL(NetRules, "network.rules")
NETWORK_TOOL(NetUnrule, "network.unrule")
NETWORK_TOOL(NetBreak, "network.break")
NETWORK_TOOL(NetBreakpoints, "network.breakpoints")
NETWORK_TOOL(NetUnbreak, "network.unbreak")
NETWORK_TOOL(NetWait, "network.wait")
NETWORK_TOOL(NetContinue, "network.continue")
NETWORK_TOOL(NetFulfill, "network.fulfill")
NETWORK_TOOL(NetFail, "network.fail")
NETWORK_TOOL(NetBody, "network.body")
NETWORK_TOOL(NetFetch, "network.fetch")
#undef NETWORK_TOOL

void CaptureSkpTool(Tab& tab, const base::DictValue& args, Driver::Done done) {
  CaptureSkp(tab.contents(), base::FilePath::FromUTF8Unsafe(Str(args, "dir")),
             std::move(done));
}

// ---- The tools ---------------------------------------------------------------

constexpr Arg kPerson = {
    "person", Type::kString, false,
    "Whose hands: same name, same simulated person (hand size, speed, "
    "typing). Default \"default\"."};

constexpr Arg kClickArgs[] = {
    {"target", Type::kTarget, true, "What to click."},
    {"count", Type::kInteger, false, "Clicks: 2 double-clicks. Default 1."},
    {"hold_ms", Type::kInteger, false,
     "Hold the button down this long (a long press)."},
    {"button", Type::kString, false, "Default left.", "left|right"},
    {"when", Type::kString, false,
     "A CSS selector: the hand waits on the target until it matches, then "
     "reacts and clicks."},
    kPerson,
};
constexpr Arg kHoverArgs[] = {
    {"target", Type::kTarget, true, "Where to point."},
    kPerson,
};
constexpr Arg kTypeArgs[] = {
    {"text", Type::kString, true, "What to type (accents via dead keys)."},
    {"paste", Type::kBool, false,
     "Put it on the profile's clipboard and paste it, as a person does "
     "with text they copied. Default: only text over 100 characters."},
    kPerson,
};
// The key Chrome's shortcuts use here (select all, paste, close tab), for
// the descriptions.
#if BUILDFLAG(IS_MAC)
#define SHORTCUT "Meta"
#define CHROME_OS "macOS"
#else
#define SHORTCUT "Control"
#define CHROME_OS "Linux"
#endif

constexpr Arg kPressArgs[] = {
    {"keys", Type::kString, true,
     "A key or chord: Enter, " SHORTCUT "+a, Shift+Tab. Chrome's shortcuts "
     "work as in Chrome on " CHROME_OS "; " SHORTCUT "+w closes the tab "
     "after its beforeunload."},
    kPerson,
};
constexpr Arg kScrollArgs[] = {
    {"dy", Type::kNumber, true, "Page px down (negative: up)."},
    {"dx", Type::kNumber, false, "Page px right (negative: left)."},
    {"at", Type::kTarget, false, "Over this (default: where the hand is)."},
    kPerson,
};
constexpr Arg kPinchArgs[] = {
    {"scale", Type::kNumber, true, "2 zooms in, 0.5 out."},
    {"at", Type::kTarget, false, "Over this (default: where the hand is)."},
    kPerson,
};
constexpr Arg kDropArgs[] = {
    {"target", Type::kTarget, true, "Where to drop files."},
    {"files", Type::kJson, true, "List of absolute file paths."},
    kPerson,
};
constexpr Arg kDragArgs[] = {
    {"from", Type::kTarget, true, "Where to press."},
    {"to", Type::kTarget, true, "Where to release."},
    {"hold_ms", Type::kInteger, false,
     "Press and hold this long before moving (long-press lifts)."},
    kPerson,
};
constexpr Arg kDrawArgs[] = {
    {"points", Type::kPoints, true, "The stroke: [[x, y], ...]."},
    kPerson,
};
constexpr Arg kEvalArgs[] = {
    {"js", Type::kString, true,
     "The script; its last expression is the result (or what it returns). "
     "A promise is awaited, and await works at the top."},
    {"timeout_ms", Type::kInteger, false,
     "How long to wait for a promise. Default 30000."},
    {"person", Type::kString, false,
     "Whose driver runs it (busy while that person acts). Default "
     "\"default\"."},
};

constexpr Arg kReadArgs[] = {
    {"limit", Type::kInteger, false,
     "At most this many characters of text. Default 12000; 0: all."},
};

constexpr Arg kClipboardWriteArgs[] = {
    {"text", Type::kString, true, "What to put there."},
};

constexpr Arg kCaptureSkpArgs[] = {
    {"dir", Type::kString, false,
     "Folder to write into (made if needed). Default "
     "<home>/Captures/skp-<time>."},
};

// The edits a rule, a continue and a fetch take (network/edits.h).
#define EDIT_ARGS                                                              \
  {"request", Type::kBool, false,                                              \
   "set, replace, headers and body edit the request, not the response."},     \
      {"set", Type::kJson, false,                                              \
       "JSON paths to set in the body: {\"user.name\": \"\\\"Bo\\\"\"} or "      \
       "[{\"path\", \"value\"}]; a value is JSON (else a string). Paths: "     \
       "a.b[0].c, ..name (every key so named), *."},                          \
      {"replace", Type::kJson, false,                                          \
       "Text to replace in the body, every time: {old: new} or [{\"old\", "    \
       "\"new\"}]."},                                                         \
      {"headers", Type::kJson, false,                                          \
       "Headers to set: {name: value}; null removes one."},                    \
      {"status", Type::kInteger, false,                                        \
       "The response's status. With body (and not request): a mock, the "     \
       "request isn't sent."},                                                 \
      {"body", Type::kString, false, "A new body (text)."},                    \
      {"body_base64", Type::kString, false, "A new body (bytes)."},            \
      {"block", Type::kBool, false,                                            \
       "Fail it as Chrome's blocker does (ERR_BLOCKED_BY_CLIENT)."},           \
      {"fail", Type::kString, false,                                           \
       "Fail it with this net error: ERR_CONNECTION_REFUSED, ERR_TIMED_OUT, "  \
       "ERR_NAME_NOT_RESOLVED..."},                                            \
      {"throttle", Type::kString, false,                                       \
       "Chrome's network conditions for it (DevTools' presets).",             \
       "offline|slow-3g|fast-3g|slow-4g|fast-4g"}

constexpr Arg kNetRuleArgs[] = {
    {"url", Type::kString, true,
     "Which requests: a part of the URL (api/me), a glob (*/api/*), or "
     "/regex/."},
    {"method", Type::kString, false, "Only this method."},
    {"type", Type::kString, false,
     "Only this type: document, script, stylesheet, image, font, media, "
     "fetch, xhr, websocket, ping, other..."},
    EDIT_ARGS,
};
constexpr Arg kNetIdOrAllArgs[] = {
    {"id", Type::kString, false, "Its id."},
    {"all", Type::kBool, false, "All of this tab's."},
};
constexpr Arg kNetBreakArgs[] = {
    {"url", Type::kString, true,
     "Which requests: a part of the URL, a glob, or /regex/."},
    {"method", Type::kString, false, "Only this method."},
    {"type", Type::kString, false, "Only this type (as network.rule's)."},
    {"stage", Type::kString, false,
     "Hold it before it is sent (request, the default) or before the page "
     "gets its response.",
     "request|response"},
    {"timeout_ms", Type::kInteger, false,
     "It goes on by itself after this long. Default 60000."},
};
constexpr Arg kNetWaitArgs[] = {
    {"timeout_ms", Type::kInteger, false,
     "Give up after this long (error timeout). Default: until the tab "
     "closes."},
};
constexpr Arg kNetContinueArgs[] = {
    {"id", Type::kString, true, "The held request's."},
    EDIT_ARGS,
    {"new_url", Type::kString, false,
     "Request stage: send it here instead (the page doesn't see it)."},
    {"method_to", Type::kString, false, "Request stage: another method."},
};
constexpr Arg kNetFulfillArgs[] = {
    {"id", Type::kString, true, "The held request's."},
    {"status", Type::kInteger, false, "Default 200."},
    {"headers", Type::kJson, false, "{name: value}."},
    {"body", Type::kString, false, "Text."},
    {"body_base64", Type::kString, false, "Bytes."},
};
constexpr Arg kNetFailArgs[] = {
    {"id", Type::kString, true, "The held request's."},
    {"reason", Type::kString, false,
     "Chrome's net error: ERR_FAILED (default), ERR_CONNECTION_REFUSED, "
     "ERR_TIMED_OUT, ERR_BLOCKED_BY_CLIENT..."},
};
constexpr Arg kNetBodyArgs[] = {
    {"id", Type::kString, true, "The request's."},
    {"request", Type::kBool, false, "The request's body (what was sent)."},
};
constexpr Arg kNetFetchArgs[] = {
    {"url", Type::kString, true, "An http(s) URL."},
    {"method", Type::kString, false, "Default GET."},
    {"request_headers", Type::kJson, false, "{name: value}."},
    {"request_body", Type::kString, false, "Text."},
    {"request_body_base64", Type::kString, false, "Bytes."},
    {"timeout_ms", Type::kInteger, false, "Default 60000."},
    {"like", Type::kString, false,
     "A logged request's id: its method, headers and body (the server "
     "adds the method and headers from its log)."},
    EDIT_ARGS,
};
#undef EDIT_ARGS

constexpr char kInputResult[] =
    "{} when done; {\"tab_closed\": true} if the tab closed meanwhile "
    "(" SHORTCUT "+w, window.close()).";

constexpr Tool kTools[] = {
    {"input.click",
     "Move the hand to the target and click (target: \"x,y\", "
     "\"css=...\" or \"@12\").",
     kClickArgs, kInputResult, Needs::kHand, &Click},
    {"input.hover", "Move the hand onto the target.", kHoverArgs, kInputResult,
     Needs::kHand, &Hover},
    {"input.type", "Type into the focused element.", kTypeArgs, kInputResult,
     Needs::kHand, &TypeText},
    {"input.press", "A key or chord: Enter, " SHORTCUT "+a, Shift+Tab.",
     kPressArgs, kInputResult, Needs::kHand, &Press},
    {"input.scroll", "Two-finger trackpad scroll.", kScrollArgs, kInputResult,
     Needs::kHand, &Scroll},
    {"input.drop", "Drop local files onto the page.", kDropArgs, kInputResult,
     Needs::kHand, &Drop},
    {"input.drag", "Press, move, release.", kDragArgs, kInputResult,
     Needs::kHand, &Drag},
    {"input.pinch", "Two-finger trackpad pinch zoom.", kPinchArgs, kInputResult,
     Needs::kHand, &Pinch},
    {"input.draw", "A freehand stroke, button held, through [[x, y], ...].",
     kDrawArgs, kInputResult, Needs::kHand, &Draw},
    {"tab.eval", "Run JavaScript in an isolated world (invisible to the page).",
     kEvalArgs, "The value of the script's last expression.", Needs::kPage,
     &Eval},
    {"tab.read",
     "The page for an agent: its text in reading order, one line per "
     "block, with the elements a person acts on (links, buttons, fields, "
     "selects) numbered in place, [12 link: Osaka], for targets \"@12\". "
     "A number stays with its element while the page lives.",
     kReadArgs,
     "{\"title\", \"url\", \"text\", \"cut\" (true if limit cut it), "
     "\"refs\", \"scroll\": {\"y\", \"height\"}, \"viewport\": {\"width\", "
     "\"height\"}}",
     Needs::kPage, &Read},
    {"tab.screenshot",
     "PNG of the viewport (base64).",
     {},
     "{\"png\": \"<base64>\"}, at device resolution.",
     Needs::kNothing,
     &Screenshot},
    {"clipboard.read",
     "What this tab's profile copied last: its own clipboard, never the "
     "person's.",
     {},
     "{\"text\", \"html\", \"png\": \"<base64>\"}, each only if "
     "copied.",
     Needs::kNothing,
     &ClipboardRead},
    {"clipboard.write",
     "Put text on this tab's profile's clipboard (input.press " SHORTCUT
     "+v then pastes it, as a person would).",
     kClipboardWriteArgs, "{}", Needs::kNothing, &ClipboardWrite},
    {"network.rule",
     "A rule for this tab's requests, until removed: edit, mock, block, "
     "fail or throttle them.",
     kNetRuleArgs, "The rule: {\"id\": \"n_1\", \"url\", ...}.",
     Needs::kNothing, &NetRule},
    {"network.rules",
     "This tab's rules.",
     {},
     "[Rule]",
     Needs::kNothing,
     &NetRules},
    {"network.unrule", "Remove one of this tab's rules (or all).",
     kNetIdOrAllArgs, "{\"removed\": [ids]}", Needs::kNothing, &NetUnrule},
    {"network.break",
     "Hold this tab's matching requests (network.paused) until "
     "network.continue, network.fulfill or network.fail; or they go on by "
     "themselves after timeout_ms.",
     kNetBreakArgs, "The breakpoint: {\"id\": \"b_1\", ...}.", Needs::kNothing,
     &NetBreak},
    {"network.breakpoints",
     "This tab's breakpoints and held requests.",
     {},
     "{\"breakpoints\": [...], \"held\": [Paused]}",
     Needs::kNothing,
     &NetBreakpoints},
    {"network.unbreak", "Remove one of this tab's breakpoints (or all).",
     kNetIdOrAllArgs, "{\"removed\": [ids]}", Needs::kNothing, &NetUnbreak},
    {"network.wait", "The oldest request held on this tab, now or when one is.",
     kNetWaitArgs,
     "{\"id\", \"stage\", \"request\", \"response\"?, \"timeout_ms\"}",
     Needs::kNothing, &NetWait},
    {"network.continue",
     "Let a held request go on, edited: at the request stage edits of the "
     "request go now and of the response when it comes (status + body: a "
     "mock); at the response stage the page gets it edited.",
     kNetContinueArgs, "{\"id\"}", Needs::kNothing, &NetContinue},
    {"network.fulfill",
     "Answer a held request without the network (or replace its response).",
     kNetFulfillArgs, "{\"id\"}", Needs::kNothing, &NetFulfill},
    {"network.fail", "Fail a held request with a net error.", kNetFailArgs,
     "{\"id\"}", Needs::kNothing, &NetFail},
    {"network.body",
     "A logged request's response body (or request body), as kept (up to "
     "10 MB each).",
     kNetBodyArgs,
     "{\"id\", \"mime_type\", \"size\", \"truncated\", \"body\" | "
     "\"body_base64\"}",
     Needs::kNothing, &NetBody},
    {"network.fetch",
     "A request through this tab's profile's own network (its cookies, "
     "proxy, Chrome's TLS), from the browser: the page sees nothing. Logged "
     "in this tab.",
     kNetFetchArgs,
     "{\"id\", \"status\", \"headers\", \"body\" | \"body_base64\", "
     "\"size\"}",
     Needs::kNothing, &NetFetch},
    {"tab.capture_skp",
     "Debug (AIRSIDE_SKP_CAPTURE=1): the page's draw commands as Skia "
     "pictures, one .skp per composited layer plus page.skp (flattened), "
     "capture.json (where each layer goes) and a screenshot to compare "
     "(docs/streaming.md).",
     kCaptureSkpArgs,
     "{\"dir\", \"layers\", \"layer_bytes\", \"page_bytes\", "
     "\"screenshot_png_bytes\", \"screenshot_jpeg_bytes\", \"viewport\", "
     "\"timing\"}.",
     Needs::kNothing, &CaptureSkpTool, /*debug=*/true},
};

#undef SHORTCUT
#undef CHROME_OS

bool Available(const Tool& tool) {
  return !tool.debug || SkpCaptureEnabled();
}

const Tool* FindTool(std::string_view name) {
  for (const Tool& tool : kTools) {
    if (name == tool.name && Available(tool)) {
      return &tool;
    }
  }
  return nullptr;
}

// ---- Running them ------------------------------------------------------------

bool IsNumber(const base::Value& value) {
  return value.is_int() || value.is_double();
}

// Why `args` don't fit `tool` (types and required args only; others are
// ignored), or empty.
std::string Problem(const Tool& tool, const base::DictValue& args) {
  for (const Arg& arg : tool.args) {
    const std::string name = arg.name;
    const base::Value* value = args.Find(arg.name);
    if (!value || value->is_none()) {
      if (arg.required) {
        return name + " is required";
      }
      continue;
    }
    switch (arg.type) {
      case Type::kString:
      case Type::kTarget:
        if (!value->is_string()) {
          return name + " must be a string";
        }
        if (arg.values) {
          const std::vector<std::string> values = base::SplitString(
              arg.values, "|", base::TRIM_WHITESPACE, base::SPLIT_WANT_ALL);
          if (!std::ranges::contains(values, value->GetString())) {
            return name + " must be one of: " + base::JoinString(values, ", ");
          }
        }
        break;
      case Type::kInteger:
        if (!value->is_int()) {
          return name + " must be an integer";
        }
        break;
      case Type::kNumber:
        if (!IsNumber(*value)) {
          return name + " must be a number";
        }
        break;
      case Type::kBool:
        if (!value->is_bool()) {
          return name + " must be true or false";
        }
        break;
      case Type::kJson:
        if (!value->is_dict() && !value->is_list()) {
          return name + " must be an object or a list";
        }
        break;
      case Type::kPoints: {
        const base::ListValue* list = value->GetIfList();
        if (!list) {
          return name + " must be [[x, y], ...]";
        }
        for (const base::Value& point : *list) {
          const base::ListValue* xy = point.GetIfList();
          if (!xy || xy->size() != 2 || !IsNumber((*xy)[0]) ||
              !IsNumber((*xy)[1])) {
            return name + " must be [[x, y], ...]";
          }
        }
        break;
      }
    }
  }
  return std::string();
}

ToolError Closed() {
  return {"closed", "the tab closed"};
}

// Holds a call's `done`, so it runs even if the call is dropped (its tab
// went while it waited): then "closed", soon, never from inside the drop.
class DoneGuard {
 public:
  DoneGuard(Tab* tab, ToolDone done)
      : done_(std::move(done)),
        tool_(tab ? tab->BeginTool() : base::ScopedClosureRunner()) {}
  DoneGuard(const DoneGuard&) = delete;
  DoneGuard& operator=(const DoneGuard&) = delete;
  ~DoneGuard() {
    if (done_) {
      base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
          FROM_HERE, base::BindOnce(std::move(done_), ToolResult(
                                                          base::unexpected(
                                                              Closed()))));
    }
  }

  void Run(ToolResult result) { std::move(done_).Run(std::move(result)); }

 private:
  ToolDone done_;
  base::ScopedClosureRunner tool_;
};

ToolDone Guarded(Tab* tab, ToolDone done) {
  return base::BindOnce(
      &DoneGuard::Run,
      base::Owned(std::make_unique<DoneGuard>(tab, std::move(done))));
}

// The driver's messages (driver.cc) as public/airframe.h's error codes.
ToolError FromDriver(std::string message) {
  if (message.starts_with("busy:")) {
    return {"busy", std::move(message)};
  }
  if (message == "the tab closed") {
    return {"closed", std::move(message)};
  }
  // "<code>: <message>" (the network tools).
  for (const char* code :
       {"not_found", "bad_request", "timeout", "closed", "failed"}) {
    const std::string prefix = std::string(code) + ": ";
    if (message.starts_with(prefix)) {
      return {code, message.substr(prefix.size())};
    }
  }
  return {"failed", std::move(message)};
}

}  // namespace

std::string DialogInTheWay(const Dialog& dialog, std::string_view answer_with) {
  return std::string("the page is showing ") +
         (dialog.kind() == "alert" ? "an " : "a ") + dialog.kind() +
         " dialog; answer it first (" + std::string(answer_with) + ")";
}

std::string MenuInTheWay(const Menu& menu, std::string_view answer_with) {
  return std::string("the page is showing ") +
         (menu.kind() == "select" ? "a <select>'s menu" : "a context menu") +
         "; pick an item or close it first (" + std::string(answer_with) + ")";
}

namespace {

void Start(base::WeakPtr<Tab> tab,
           const Tool* tool,
           base::DictValue args,
           ToolDone done,
           base::OnceClosure started) {
  if (!tab) {
    std::move(done).Run(base::unexpected(Closed()));
    return;
  }
  // A dialog is modal to the tab (and some stop the page's script): a person
  // answers it before touching the page again.
  if (const Dialog* dialog = tab->dialog();
      dialog && (tool->needs == Needs::kHand ||
                 (tool->needs == Needs::kPage && dialog->blocks_page()))) {
    std::move(done).Run(base::unexpected(ToolError{
        "dialog",
        DialogInTheWay(*dialog,
                       "airframe_tab_answer, prompt " +
                           base::NumberToString(dialog->prompt_id()))}));
    return;
  }
  // A menu (a <select>'s, the context menu) is modal too, as Chrome's
  // native menus are: picked from or closed first.
  if (const Menu* menu = tab->menu(); menu && tool->needs == Needs::kHand) {
    std::move(done).Run(base::unexpected(ToolError{
        "menu", MenuInTheWay(*menu, "airframe_tab_answer, prompt " +
                                        base::NumberToString(
                                            menu->prompt_id()))}));
    return;
  }
  // The person has the page (they paused the agent, or a request is up):
  // the agent's hand waits for it. Reading doesn't.
  if (tool->needs == Needs::kHand &&
      tab->control() == Tab::Control::kPerson) {
    Tab* waiting = tab.get();
    waiting->WhenAgentHasPage(base::BindOnce(&Start, std::move(tab), tool,
                                             std::move(args), std::move(done),
                                             std::move(started)));
    return;
  }
  if (started) {
    std::move(started).Run();
  }
  tool->run(*tab, args,
            base::BindOnce(
                [](ToolDone done, Driver::Result result) {
                  if (result.has_value()) {
                    std::move(done).Run(std::move(result).value());
                  } else {
                    std::move(done).Run(
                        base::unexpected(FromDriver(std::move(result).error())));
                  }
                },
                std::move(done)));
}

}  // namespace

bool IsTool(std::string_view name) {
  return FindTool(name) != nullptr;
}

base::ListValue ToolList() {
  base::ListValue list;
  for (const Tool& tool : kTools) {
    if (!Available(tool)) {
      continue;
    }
    std::vector<std::string> params;
    base::ListValue args;
    for (const Arg& arg : tool.args) {
      params.push_back(std::string(arg.name) + (arg.required ? "" : "?"));
      base::DictValue a;
      a.Set("name", arg.name);
      a.Set("type", TypeName(arg.type));
      a.Set("required", arg.required);
      a.Set("doc", arg.doc);
      if (arg.values) {
        base::ListValue values;
        for (const std::string& v : base::SplitString(
                 arg.values, "|", base::TRIM_WHITESPACE, base::SPLIT_WANT_ALL)) {
          values.Append(v);
        }
        a.Set("values", std::move(values));
      }
      args.Append(std::move(a));
    }
    list.Append(base::DictValue()
                    .Set("name", tool.name)
                    .Set("doc", tool.doc)
                    .Set("params", base::JoinString(params, ", "))
                    .Set("args", std::move(args))
                    .Set("result", tool.result));
  }
  return list;
}

void CallTool(Tab* tab,
              std::string_view name,
              base::DictValue args,
              ToolDone done,
              base::OnceClosure started) {
  done = Guarded(tab, std::move(done));
  const Tool* tool = FindTool(name);
  if (!tool) {
    std::move(done).Run(base::unexpected(
        ToolError{"not_found", "no tool " + std::string(name)}));
    return;
  }
  if (!tab) {
    std::move(done).Run(base::unexpected(Closed()));
    return;
  }
  if (std::string problem = Problem(*tool, args); !problem.empty()) {
    std::move(done).Run(
        base::unexpected(ToolError{"bad_request", std::move(problem)}));
    return;
  }
  Start(tab->GetWeakPtr(), tool, std::move(args), std::move(done),
        std::move(started));
}

}  // namespace airframe

// ---- The C API: agent tools -------------------------------------------------

airframe_string_t airframe_tools(airframe_app_t* app) {
  return airframe::ToCString(base::Value(airframe::ToolList()));
}

void airframe_call(airframe_tab_t* tab,
                 const char* tool,
                 const char* args,
                 airframe_reply_cb reply,
                 void* userdata) {
  // Replies always come from the loop (App::Reply).
  auto answer = base::BindOnce(
      [](airframe_reply_cb reply, void* userdata, airframe::ToolResult result) {
        airframe::App* app = airframe::App::Get();
        if (!app || !reply) {
          return;
        }
        if (result.has_value()) {
          app->Reply(reply, userdata, true,
                     base::WriteJson(*result).value_or("null"));
        } else {
          app->Reply(reply, userdata, false,
                     airframe::ErrorJson(result.error().code,
                                       result.error().message));
        }
      },
      reply, userdata);
  if (!tab || !tool) {
    std::move(answer).Run(base::unexpected(
        airframe::ToolError{"bad_request", "a tab and a tool are required"}));
    return;
  }
  base::DictValue dict;
  if (args) {
    std::optional<base::DictValue> parsed =
        base::JSONReader::ReadDict(args, base::JSON_PARSE_RFC);
    if (!parsed) {
      std::move(answer).Run(base::unexpected(
          airframe::ToolError{"bad_request", "args must be a JSON object"}));
      return;
    }
    dict = std::move(*parsed);
  }
  airframe::Tab* open = airframe::TabHandle::From(tab)->tab();
  if (open) {
    // A restored tab's page loads first (the host waits for it).
    open->Load();
  }
  airframe::CallTool(open, tool, std::move(dict), std::move(answer));
}
