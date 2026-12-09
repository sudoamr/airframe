#ifndef AIRSIDE_BROWSER_INPUT_PAGE_SCRIPTS_H_
#define AIRSIDE_BROWSER_INPUT_PAGE_SCRIPTS_H_

// The scripts the driver runs in its isolated world (invisible to the page):
// tab.eval's wrappers, tab.read's snapshot, and finding a target. Plain
// C++ (no Chromium). What they keep between calls lives on the isolated
// world's own global, `__airside`, which the page can't see and which goes
// with the document.

#include <string>
#include <vector>

namespace airframe::page_scripts {

// tab.eval: the ways to run `script`, to try in order until one compiles.
// Each returns {"done": true, "value"} or {"done": true, "error"}, or
// {"airside_eval": id} when its value is a promise (poll it with
// EvalPoll); anything else (null) means it didn't compile. A promise is
// awaited, and `await` works at the top. The value is the script's last
// expression (or what it returns). `raw_last`: the last form is the script
// as given, whose value is the answer as it is (statements such as `if`,
// whose value only a script gives); it runs only once `check` says the
// script compiles.
struct EvalForms {
  std::vector<std::string> forms;
  bool raw_last = false;
  // The form that only compiles the script (it runs nothing): {"compiled":
  // true}, or null for a syntax error; -1 if none.
  int check = -1;
};
EvalForms EvalFormsFor(const std::string& script);
// {"pending": true}, {"done": true, "value" | "error"}, or {"gone": true}
// (the page went away).
std::string EvalPoll(int id);

// A target the driver reaches for: "css=<selector>" (the page and its open
// shadow roots) or "@<n>" (tab.read's numbered elements). Returns {x, y, w,
// h, vw, vh, field, draggable} (its rect in the viewport, CSS px; field: a
// text field) or {error}.
bool IsElementTarget(const std::string& target);
std::string FindTarget(const std::string& target);

// tab.read: the page for an agent (see tools.cc), at most `limit`
// characters of text (0: all).
std::string Read(int limit);

}  // namespace airframe::page_scripts

#endif  // AIRSIDE_BROWSER_INPUT_PAGE_SCRIPTS_H_
