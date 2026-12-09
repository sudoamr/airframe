#include "airside/cli/flags.h"

#include <algorithm>
#include <utility>

namespace airside::cli {

std::vector<std::string> JoinFlagValues(
    const std::vector<std::string>& args,
    const std::vector<std::string_view>& with_values) {
  std::vector<std::string> out;
  bool words_only = false;
  for (size_t i = 0; i < args.size(); ++i) {
    const std::string& arg = args[i];
    if (words_only) {
      out.push_back(arg);
      continue;
    }
    if (arg == "--") {
      words_only = true;
      out.push_back(arg);
      continue;
    }
    if (std::ranges::find(with_values, std::string_view(arg)) !=
            with_values.end() &&
        i + 1 < args.size() && !args[i + 1].starts_with("--")) {
      out.push_back(arg + "=" + args[++i]);
      continue;
    }
    out.push_back(arg);
  }
  return out;
}

std::optional<std::string> FlagValue(const std::vector<std::string>& args,
                                     std::string_view flag) {
  const std::string prefix = std::string(flag) + "=";
  std::optional<std::string> value;
  for (const std::string& arg : JoinFlagValues(args, {flag})) {
    if (arg == "--") {
      break;
    }
    if (arg.starts_with(prefix)) {
      value = arg.substr(prefix.size());
    }
  }
  return value;
}

std::vector<std::string_view> PageFlagsWithValues(std::string_view command) {
  if (command == "open" || command == "view") {
    // --session is gone; taking its value lets it say so.
    return {"--profile", "--proxy", "--session", "--ssh", "--wait"};
  }
  if (command == "proxy") {
    return {"--profile"};
  }
  if (command == "click") {
    return {"--count", "--hold", "--when", "--wait"};
  }
  if (command == "type" || command == "press" || command == "hover" ||
      command == "select" || command == "go" || command == "back" ||
      command == "forward") {
    return {"--wait"};
  }
  if (command == "eval") {
    return {"--timeout"};
  }
  if (command == "read") {
    return {"--limit"};
  }
  if (command == "shot") {
    return {"--quality", "--max"};
  }
  if (command == "scroll") {
    return {"--dx", "--at"};
  }
  if (command == "pinch") {
    return {"--at"};
  }
  if (command == "drag") {
    return {"--hold"};
  }
  if (command == "draw") {
    return {"--loop"};
  }
  if (command == "downloads") {
    return {"--timeout"};
  }
  if (command == "own" || command == "disown") {
    return {"--tab", "--client"};
  }
  if (command == "show" || command == "share") {
    return {"--ttl", "--uses"};
  }
  // close's --profile is a switch, as are the others' flags.
  return {};
}

std::vector<std::string> ArrangePageArgs(
    std::string_view command,
    const std::vector<std::string>& args) {
  std::vector<std::string> words;
  std::vector<std::string> flags;
  bool words_only = false;
  for (std::string& arg :
       JoinFlagValues(args, PageFlagsWithValues(command))) {
    if (words_only || !arg.starts_with("--")) {
      words.push_back(std::move(arg));
    } else if (arg == "--") {
      words_only = true;
    } else {
      flags.push_back(std::move(arg));
    }
  }
  words.insert(words.end(), flags.begin(), flags.end());
  return words;
}

}  // namespace airside::cli
