#ifndef AIRSIDE_CLI_FLAGS_H_
#define AIRSIDE_CLI_FLAGS_H_

// Flags on the airside command line. A flag that takes a value may be given
// as `--name=value` or `--name value`; the commands read `--name=value`, so
// these turn the second into the first. Tests: cli/flags_test.cc.

#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace airside::cli {

// `args` with each `--name value` (for a flag in `with_values`) joined into
// `--name=value`. The next word is the value unless it starts with "--"
// (`--tab --json`: --tab has none, as `--tab` alone). Words after a bare
// "--" are left as they are.
std::vector<std::string> JoinFlagValues(
    const std::vector<std::string>& args,
    const std::vector<std::string_view>& with_values);

// The value of `flag` ("--name") in `args`: from `--name=value`, or the word
// after `--name` (as JoinFlagValues takes it); nullopt if it isn't there or
// has no value. The last one wins.
std::optional<std::string> FlagValue(const std::vector<std::string>& args,
                                     std::string_view flag);

// The flags of `airside <command>` (cli/page_command.cc) that take a value.
std::vector<std::string_view> PageFlagsWithValues(std::string_view command);

// The words of a page command, in order, then its flags (values joined), so
// a command reads its words first wherever the flags were (`open
// --profile x <url>`). After a bare "--", everything is a word (`type --
// --text`).
std::vector<std::string> ArrangePageArgs(std::string_view command,
                                         const std::vector<std::string>& args);

// `-b <board>` (and `-b=<board>`) as `--board=<board>`, before a bare
// "--": open, view and board name a board this way too.
std::vector<std::string> BoardFlag(const std::vector<std::string>& args);

// Whether `text` is a board's id ("b_3") rather than a title.
bool IsBoardId(std::string_view text);
// "b_3.12": a page of a board.
bool IsPageId(std::string_view text);

// There's no current tab: a command that acts on a tab names it with
// `-t <id>`, `--tab=<id>` or `--tab <id>`, anywhere before a bare "--".

// What's said when a command needs a tab and has none.
inline constexpr char kWhichTab[] =
    "which tab? pass -t <id> (airside ls lists them)";

enum class TabUse {
  kNone,      // takes no tab (ls, socket, share ls ...)
  kOptional,  // open, view <url>: a blank tab to load into; proxy,
              // downloads, clipboard: the tab's profile (or --profile)
  kOne,       // acts on one tab: -t is required
  kSeveral,   // close: one or more
};

// How `airside <command>` uses a tab. `args`: its words and flags without
// the tab's (`share ls`, `view` with or without a URL). A command it
// doesn't know takes a tab if one is given (and then says it's unknown).
TabUse PageTabUse(std::string_view command,
                  const std::vector<std::string>& args);

struct TabArgs {
  std::vector<std::string> tabs;  // as given, without repeats
  std::vector<std::string> rest;  // the other words and flags, in order
  std::string error;              // what's wrong (kWhichTab ...), or ""
};

// The command line (after the program's name) with tab flags that came
// before the command moved after it (`-t t_3 eval x` → `eval x -t t_3`),
// so the command is the first word.
std::vector<std::string> CommandFirst(const std::vector<std::string>& args);

// Takes the tab out of a page or network command's words, and checks it
// against what the command takes (PageTabUse).
TabArgs TakeTabs(std::string_view command,
                 const std::vector<std::string>& args);

// What the CLI says when the server answers error `code` with `message`
// for a call on `tab`: for a tab it doesn't have (not_found), that the tab
// isn't there; nullopt for any other error.
std::optional<std::string> TabNotFound(std::string_view code,
                                       std::string_view message,
                                       std::string_view tab);

}  // namespace airside::cli

#endif  // AIRSIDE_CLI_FLAGS_H_
