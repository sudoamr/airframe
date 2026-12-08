#ifndef AIRSIDE_BROWSER_TOOLS_H_
#define AIRSIDE_BROWSER_TOOLS_H_

#include <string>
#include <string_view>

#include "base/functional/callback.h"
#include "base/types/expected.h"
#include "base/values.h"

namespace airframe {

class Dialog;
class Menu;
class Tab;

// What an agent does on a tab, as a person would (public/airframe.h, "Agent
// tools"). Each tool is declared once, in tools.cc's table: airframe_tools
// lists it, and airframe_call and the server's input.* / tab.eval /
// tab.screenshot run it.

// {"code", "message"}, with public/airframe.h's codes.
struct ToolError {
  std::string code;
  std::string message;
};
using ToolResult = base::expected<base::Value, ToolError>;
using ToolDone = base::OnceCallback<void(ToolResult)>;

// Why input is refused while `dialog` is up: "the page is showing a
// confirm dialog; answer it first (<answer_with>)".
std::string DialogInTheWay(const Dialog& dialog, std::string_view answer_with);

// Why input is refused while `menu` is open: "the page is showing a
// <select>'s menu; pick an item or close it first (<answer_with>)".
std::string MenuInTheWay(const Menu& menu, std::string_view answer_with);

// Whether `name` is a tool.
bool IsTool(std::string_view name);

// The registry, for airframe_tools and server.methods:
// [{"name", "doc", "params": "target, count?, ...", "args": [{"name",
//   "type", "required", "doc", "values"?}], "result"}].
base::ListValue ToolList();

// Runs tool `name` with `args` on `tab` (null: it closed). `done` runs once,
// always, maybe before this returns: when the tool finished, failed, or
// its tab closed first (then soon after). Hand tools wait while the person
// has the page; `started` runs when the tool really starts on the page (not
// if it fails before).
void CallTool(Tab* tab,
              std::string_view name,
              base::DictValue args,
              ToolDone done,
              base::OnceClosure started = base::OnceClosure());

}  // namespace airframe

#endif  // AIRSIDE_BROWSER_TOOLS_H_
