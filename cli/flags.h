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

}  // namespace airside::cli

#endif  // AIRSIDE_CLI_FLAGS_H_
