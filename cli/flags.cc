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
    return {"--profile", "--proxy", "--session", "--ssh", "--wait",
            "--viewport", "--board", "--from"};
  }
  if (command == "board") {
    return {"--board"};
  }
  if (command == "proxy" || command == "downloads" ||
      command == "clipboard") {
    // downloads' --timeout too (for wait).
    return {"--profile", "--timeout"};
  }
  if (command == "click") {
    return {"--count", "--hold", "--when", "--wait"};
  }
  if (command == "go") {
    return {"--wait", "--from"};
  }
  if (command == "type" || command == "press" || command == "hover" ||
      command == "select" || command == "back" || command == "forward") {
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
  if (command == "own" || command == "disown") {
    return {"--client"};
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

std::vector<std::string> BoardFlag(const std::vector<std::string>& args) {
  std::vector<std::string> out;
  bool words_only = false;
  for (size_t i = 0; i < args.size(); ++i) {
    const std::string& arg = args[i];
    if (words_only) {
      out.push_back(arg);
    } else if (arg == "--") {
      words_only = true;
      out.push_back(arg);
    } else if (arg.starts_with("-b=")) {
      out.push_back("--board=" + arg.substr(3));
    } else if (arg == "-b" && i + 1 < args.size()) {
      out.push_back("--board=" + args[++i]);
    } else {
      out.push_back(arg);
    }
  }
  return out;
}

bool IsPageId(std::string_view text) {
  const size_t dot = text.find('.');
  return dot != std::string_view::npos && IsBoardId(text.substr(0, dot)) &&
         dot + 1 < text.size() &&
         std::ranges::all_of(text.substr(dot + 1),
                             [](char c) { return c >= '0' && c <= '9'; });
}

bool IsBoardId(std::string_view text) {
  if (!text.starts_with("b_") || text.size() < 3) {
    return false;
  }
  return std::ranges::all_of(text.substr(2),
                             [](char c) { return c >= '0' && c <= '9'; });
}

TabUse PageTabUse(std::string_view command,
                  const std::vector<std::string>& args) {
  const std::vector<std::string> words = ArrangePageArgs(command, args);
  const std::string first =
      words.empty() || words[0].starts_with("--") ? std::string() : words[0];
  if (command == "ls" || command == "socket" || command == "board") {
    return TabUse::kNone;
  }
  if (command == "share" && (first == "ls" || first == "revoke")) {
    return TabUse::kNone;
  }
  if (command == "close") {
    return TabUse::kSeveral;
  }
  if (command == "open" || command == "proxy" || command == "downloads" ||
      command == "clipboard") {
    return TabUse::kOptional;
  }
  if (command == "go" && IsPageId(first)) {
    // A page of a board: in its own tab.
    return TabUse::kOptional;
  }
  if (command == "view") {
    // A URL opens a new tab (or loads in the blank one -t names).
    return first.empty() ? TabUse::kOne : TabUse::kOptional;
  }
  for (const std::string_view one :
       {"go", "back", "forward", "read", "click", "hover", "type", "press",
        "scroll", "pinch", "drag", "draw", "dialog", "menu", "select",
        "permission", "popups", "pause", "continue", "own", "disown", "show",
        "share", "find", "eval", "shot", "window", "background", "network",
        "console", "reload", "viewport"}) {
    if (command == one) {
      return TabUse::kOne;
    }
  }
  return TabUse::kOptional;
}

std::vector<std::string> CommandFirst(const std::vector<std::string>& args) {
  std::vector<std::string> tab_flags;
  size_t i = 0;
  while (i < args.size()) {
    const std::string& arg = args[i];
    if (arg.starts_with("--tab=") || arg.starts_with("-t=")) {
      tab_flags.push_back(arg);
      ++i;
    } else if (arg == "-t" || arg == "--tab") {
      tab_flags.push_back(arg);
      if (i + 1 < args.size() && !args[i + 1].starts_with("-")) {
        tab_flags.push_back(args[i + 1]);
        ++i;
      }
      ++i;
    } else {
      break;
    }
  }
  if (tab_flags.empty() || i == args.size()) {
    return args;  // no command after them: as it was (help, or the error)
  }
  std::vector<std::string> out(args.begin() + static_cast<long>(i),
                               args.end());
  // Before any bare "--", so they stay flags.
  auto end = std::ranges::find(out, std::string("--"));
  out.insert(end, tab_flags.begin(), tab_flags.end());
  return out;
}

TabArgs TakeTabs(std::string_view command,
                 const std::vector<std::string>& args) {
  TabArgs out;
  bool words_only = false;
  for (size_t i = 0; i < args.size(); ++i) {
    const std::string& arg = args[i];
    if (words_only) {
      out.rest.push_back(arg);
      continue;
    }
    if (arg == "--") {
      words_only = true;
      out.rest.push_back(arg);
      continue;
    }
    std::string tab;
    if (arg.starts_with("--tab=")) {
      tab = arg.substr(6);
    } else if (arg.starts_with("-t=")) {
      tab = arg.substr(3);
    } else if (arg == "-t" || arg == "--tab") {
      if (i + 1 < args.size() && !args[i + 1].starts_with("-")) {
        tab = args[++i];
      }
    } else {
      out.rest.push_back(arg);
      continue;
    }
    if (tab.empty()) {
      out.error = arg.starts_with("--") ? "--tab needs a tab id (--tab=t_3)"
                                        : "-t needs a tab id (-t t_3)";
      return out;
    }
    if (std::ranges::find(out.tabs, tab) == out.tabs.end()) {
      out.tabs.push_back(std::move(tab));
    }
  }
  switch (PageTabUse(command, out.rest)) {
    case TabUse::kNone:
      if (!out.tabs.empty()) {
        out.error = "airside " + std::string(command) + " takes no tab (-t)";
      }
      break;
    case TabUse::kOne:
    case TabUse::kSeveral:
      if (out.tabs.empty()) {
        out.error = kWhichTab;
      }
      break;
    case TabUse::kOptional:
      break;
  }
  if (out.error.empty() && out.tabs.size() > 1 && command != "close") {
    out.error = "one tab per command (-t " + out.tabs[0] + " -t " +
                out.tabs[1] + "); only close takes several";
  }
  return out;
}

std::optional<std::string> TabNotFound(std::string_view code,
                                       std::string_view message,
                                       std::string_view tab) {
  if (code != "not_found" || message != "tab not found" || tab.empty()) {
    return std::nullopt;
  }
  return "no tab " + std::string(tab) +
         " (not_found: closed, or not a tab id; airside ls lists them)";
}

}  // namespace airside::cli
