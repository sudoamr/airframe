// airside-cli-tests: checks cli/flags.cc, the command line's flags. Plain
// C++ like the CLI; prints what failed and exits 1, else "ok".
//   out/Release/airside-cli-tests

#include <iostream>
#include <optional>
#include <string>
#include <vector>

#include "airside/cli/flags.h"

namespace airside::cli {
namespace {

using Args = std::vector<std::string>;

int g_failed = 0;

void Print(const std::string& text) {
  std::cout << text;
}

std::string Show(const Args& args) {
  std::string text = "[";
  for (const std::string& arg : args) {
    text += (text.size() > 1 ? ", \"" : "\"") + arg + "\"";
  }
  return text + "]";
}

void Expect(const char* what, const Args& got, const Args& want) {
  if (got != want) {
    ++g_failed;
    Print(std::string("FAIL ") + what + "\n  got  " + Show(got) + "\n  want " +
          Show(want) + "\n");
  }
}

void ExpectValue(const char* what,
                 const std::optional<std::string>& got,
                 const std::optional<std::string>& want) {
  if (got != want) {
    ++g_failed;
    Print(std::string("FAIL ") + what + "\n  got  " + got.value_or("(none)") +
          "\n  want " + want.value_or("(none)") + "\n");
  }
}

void TestJoin() {
  Expect("space", JoinFlagValues({"--ttl", "30m"}, {"--ttl"}), {"--ttl=30m"});
  Expect("equals", JoinFlagValues({"--ttl=30m"}, {"--ttl"}), {"--ttl=30m"});
  Expect("not a value flag", JoinFlagValues({"--json", "t_1"}, {"--ttl"}),
         {"--json", "t_1"});
  Expect("at the end", JoinFlagValues({"t_1", "--tab"}, {"--tab"}),
         {"t_1", "--tab"});
  Expect("before a flag",
         JoinFlagValues({"--tab", "--client", "x"}, {"--tab", "--client"}),
         {"--tab", "--client=x"});
  Expect("negative number", JoinFlagValues({"--dx", "-100"}, {"--dx"}),
         {"--dx=-100"});
  Expect("empty value", JoinFlagValues({"--when", ""}, {"--when"}),
         {"--when="});
  Expect("after --", JoinFlagValues({"--", "--ttl", "5"}, {"--ttl"}),
         {"--", "--ttl", "5"});
  Expect("short flag", JoinFlagValues({"-n", "50"}, {"-n"}), {"-n=50"});
}

void TestFlagValue() {
  ExpectValue("space", FlagValue({"--url", "r.example", "--on"}, "--url"),
              "r.example");
  ExpectValue("equals", FlagValue({"--url=r.example"}, "--url"),
              "r.example");
  ExpectValue("last wins", FlagValue({"--url=a", "--url", "b"}, "--url"),
              "b");
  ExpectValue("absent", FlagValue({"--token", "t"}, "--url"), std::nullopt);
  ExpectValue("no value", FlagValue({"--url", "--on"}, "--url"),
              std::nullopt);
  ExpectValue("prefix only", FlagValue({"--urls=x"}, "--url"), std::nullopt);
  ExpectValue("after --", FlagValue({"--", "--url=x"}, "--url"),
              std::nullopt);
}

void TestPageArgs() {
  // The bug: 30m was taken for the tab.
  Expect("share --ttl 30m", ArrangePageArgs("share", {"--ttl", "30m"}),
         {"--ttl=30m"});
  Expect("share tab and flags",
         ArrangePageArgs("share", {"--uses", "2", "t_3", "--ttl", "1h",
                                   "--json"}),
         {"t_3", "--uses=2", "--ttl=1h", "--json"});
  Expect("share ls --json", ArrangePageArgs("share", {"ls", "--json"}),
         {"ls", "--json"});
  Expect("show --link --ttl",
         ArrangePageArgs("show", {"Sign in", "--link", "--ttl", "10m"}),
         {"Sign in", "--link", "--ttl=10m"});
  Expect("open --profile before the url",
         ArrangePageArgs("open", {"--profile", "work", "https://a.example"}),
         {"https://a.example", "--profile=work"});
  Expect("open --fresh --proxy",
         ArrangePageArgs("open", {"https://a.example", "--fresh", "--proxy",
                                  "socks5://h:1"}),
         {"https://a.example", "--fresh", "--proxy=socks5://h:1"});
  Expect("close --profile is a switch",
         ArrangePageArgs("close", {"--profile"}), {"--profile"});
  Expect("proxy --profile x <url>",
         ArrangePageArgs("proxy", {"--profile", "work", "http://p:8"}),
         {"http://p:8", "--profile=work"});
  Expect("proxy --profile x --off",
         ArrangePageArgs("proxy", {"--profile", "work", "--off"}),
         {"--profile=work", "--off"});
  Expect("click", ArrangePageArgs("click", {"10,20", "--count", "2", "--hold",
                                            "300", "--when", ".done"}),
         {"10,20", "--count=2", "--hold=300", "--when=.done"});
  Expect("scroll", ArrangePageArgs("scroll", {"--dx", "-40", "200", "--at",
                                              "css=main"}),
         {"200", "--dx=-40", "--at=css=main"});
  Expect("pinch", ArrangePageArgs("pinch", {"2", "--at", "1,2"}),
         {"2", "--at=1,2"});
  Expect("drag", ArrangePageArgs("drag", {"1,1", "--hold", "400", "9,9"}),
         {"1,1", "9,9", "--hold=400"});
  Expect("draw", ArrangePageArgs("draw", {"--loop", "100,100,20"}),
         {"--loop=100,100,20"});
  Expect("downloads wait",
         ArrangePageArgs("downloads", {"wait", "--timeout", "30", "d_1"}),
         {"wait", "d_1", "--timeout=30"});
  Expect("own --client",
         ArrangePageArgs("own", {"--client", "Airside", "--request"}),
         {"--client=Airside", "--request"});
  Expect("downloads --profile",
         ArrangePageArgs("downloads", {"--profile", "work", "wait"}),
         {"wait", "--profile=work"});
  Expect("clipboard --profile",
         ArrangePageArgs("clipboard", {"set", "--profile", "work", "hi"}),
         {"set", "hi", "--profile=work"});
  Expect("open --viewport",
         ArrangePageArgs("open", {"--viewport", "390x844", "https://a.example"}),
         {"https://a.example", "--viewport=390x844"});
  Expect("viewport --reset", ArrangePageArgs("viewport", {"--reset"}),
         {"--reset"});
  Expect("view --ssh", ArrangePageArgs("view", {"--ssh", "me@box"}),
         {"--ssh=me@box"});
  Expect("type -- --text", ArrangePageArgs("type", {"--", "--text"}),
         {"--text"});
  Expect("flags after -- are words",
         ArrangePageArgs("share", {"--", "--ttl", "5m"}), {"--ttl", "5m"});
  Expect("go --wait", ArrangePageArgs("go", {"--wait", "load", "example.com"}),
         {"example.com", "--wait=load"});
  Expect("back --wait", ArrangePageArgs("back", {"--wait", "none"}),
         {"--wait=none"});
  Expect("type keeps its words", ArrangePageArgs("type", {"hello", "world"}),
         {"hello", "world"});
}

// TakeTabs: `tabs` (or the error) and `rest`.
void ExpectTabs(const char* what,
                std::string_view command,
                const Args& args,
                const Args& tabs,
                const Args& rest,
                const std::string& error = std::string()) {
  const TabArgs got = TakeTabs(command, args);
  Expect(what, got.tabs, tabs);
  Expect(what, got.rest, rest);
  ExpectValue(what, got.error, error);
}

void TestTabs() {
  // -t anywhere, in each form.
  ExpectTabs("-t first", "click", {"-t", "t_3", "@4"}, {"t_3"}, {"@4"});
  ExpectTabs("-t last", "click", {"@4", "-t", "t_3"}, {"t_3"}, {"@4"});
  ExpectTabs("-t between", "type", {"@2", "-t", "t_3", "Sample User"},
             {"t_3"}, {"@2", "Sample User"});
  ExpectTabs("--tab=", "eval", {"--tab=t_3", "document.title"}, {"t_3"},
             {"document.title"});
  ExpectTabs("--tab <id>", "read", {"--all", "--tab", "t_3"}, {"t_3"},
             {"--all"});
  ExpectTabs("-t=", "shot", {"-t=t_3"}, {"t_3"}, {});
  ExpectTabs("among flags", "click",
             {"css=#a", "--count", "2", "-t", "t_9", "--right"}, {"t_9"},
             {"css=#a", "--count", "2", "--right"});
  ExpectTabs("network", "network", {"rule", "api/", "-t", "t_1", "--block"},
             {"t_1"}, {"rule", "api/", "--block"});
  ExpectTabs("fetch keeps -X -H", "network",
             {"fetch", "/x", "-X", "POST", "-t", "t_1", "-H", "a: b"},
             {"t_1"}, {"fetch", "/x", "-X", "POST", "-H", "a: b"});
  ExpectTabs("after -- it's text", "type", {"-t", "t_3", "--", "-t", "x"},
             {"t_3"}, {"--", "-t", "x"});
  ExpectTabs("the same twice", "click", {"-t", "t_3", "@1", "--tab=t_3"},
             {"t_3"}, {"@1"});

  // Missing.
  ExpectTabs("missing", "click", {"@4"}, {}, {"@4"}, kWhichTab);
  ExpectTabs("missing (network)", "console", {}, {}, {}, kWhichTab);
  ExpectTabs("missing (share)", "share", {"--ttl", "5m"}, {},
             {"--ttl", "5m"}, kWhichTab);
  ExpectTabs("missing (view)", "view", {}, {}, {}, kWhichTab);
  ExpectTabs("missing (close)", "close", {"--profile"}, {}, {"--profile"},
             kWhichTab);
  ExpectTabs("-t with no id", "click", {"@4", "-t"}, {}, {"@4"},
             "-t needs a tab id (-t t_3)");
  ExpectTabs("-t before a flag", "read", {"-t", "--all"}, {}, {},
             "-t needs a tab id (-t t_3)");
  ExpectTabs("--tab= empty", "read", {"--tab="}, {}, {},
             "--tab needs a tab id (--tab=t_3)");

  // Commands with no tab, or an optional one.
  ExpectTabs("ls", "ls", {"--json"}, {}, {"--json"});
  ExpectTabs("ls -t", "ls", {"-t", "t_1"}, {"t_1"}, {},
             "airside ls takes no tab (-t)");
  ExpectTabs("share ls", "share", {"ls"}, {}, {"ls"});
  ExpectTabs("share revoke", "share", {"revoke", "s_1"}, {},
             {"revoke", "s_1"});
  ExpectTabs("open", "open", {"https://a.example"}, {},
             {"https://a.example"});
  ExpectTabs("open into a blank tab", "open",
             {"-t", "t_2", "https://a.example"}, {"t_2"},
             {"https://a.example"});
  ExpectTabs("view <url>", "view", {"https://a.example"}, {},
             {"https://a.example"});
  ExpectTabs("downloads --profile", "downloads", {"--profile", "work"}, {},
             {"--profile", "work"});
  ExpectTabs("proxy", "proxy", {}, {}, {});

  // Several.
  ExpectTabs("close several", "close", {"-t", "t_1", "-t", "t_2"},
             {"t_1", "t_2"}, {});
  ExpectTabs("one tab per command", "click", {"-t", "t_1", "@1", "-t", "t_2"},
             {"t_1", "t_2"}, {"@1"},
             "one tab per command (-t t_1 -t t_2); only close takes several");

  // Before the command.
  Expect("-t before the command", CommandFirst({"-t", "t_3", "eval", "1"}),
         {"eval", "1", "-t", "t_3"});
  Expect("--tab= before the command",
         CommandFirst({"--tab=t_3", "click", "@2"}),
         {"click", "@2", "--tab=t_3"});
  Expect("before the command, and a --",
         CommandFirst({"-t", "t_3", "type", "--", "-t"}),
         {"type", "-t", "t_3", "--", "-t"});
  Expect("command first already", CommandFirst({"eval", "1", "-t", "t_3"}),
         {"eval", "1", "-t", "t_3"});
  Expect("no command", CommandFirst({"-t", "t_3"}), {"-t", "t_3"});

  // A tab the server doesn't have.
  ExpectValue("bad id", TabNotFound("not_found", "tab not found", "t_99"),
              "no tab t_99 (not_found: closed, or not a tab id; airside ls "
              "lists them)");
  ExpectValue("another not_found",
              TabNotFound("not_found", "blocked pop-up not found", "t_1"),
              std::nullopt);
  ExpectValue("another error", TabNotFound("bad_request", "x", "t_1"),
              std::nullopt);
}

void TestBoards() {
  Expect("-b", BoardFlag({"title", "Kyoto", "-b", "b_3"}),
         {"title", "Kyoto", "--board=b_3"});
  Expect("-b=", BoardFlag({"-b=b_3", "close"}), {"--board=b_3", "close"});
  Expect("-b after --", BoardFlag({"--", "-b", "x"}), {"--", "-b", "x"});
  Expect("--board stays", BoardFlag({"--board", "Find a ryokan"}),
         {"--board", "Find a ryokan"});
  Expect("open --board value",
         ArrangePageArgs("open", {"--board", "Find a ryokan", "kyoto.jp"}),
         {"kyoto.jp", "--board=Find a ryokan"});
  Expect("open --from value",
         ArrangePageArgs("open", {"--from", "t_6", "example.com"}),
         {"example.com", "--from=t_6"});
  Expect("go --from value",
         ArrangePageArgs("go", {"example.com", "--from", "b_3.2"}),
         {"example.com", "--from=b_3.2"});
  if (PageTabUse("go", {"b_3.2"}) != TabUse::kOptional ||
      PageTabUse("go", {"example.com"}) != TabUse::kOne) {
    ++g_failed;
    Print("FAIL go <page> needs no tab\n");
  }
  if (!IsPageId("b_3.12") || IsPageId("b_3") || IsPageId("b_3.") ||
      IsPageId("b_3.1x") || IsPageId("example.com")) {
    ++g_failed;
    Print("FAIL IsPageId\n");
  }
  if (!IsBoardId("b_12") || IsBoardId("b_") || IsBoardId("b_1x") ||
      IsBoardId("Find b_1")) {
    ++g_failed;
    Print("FAIL IsBoardId\n");
  }
  if (PageTabUse("board", {"ls"}) != TabUse::kNone) {
    ++g_failed;
    Print("FAIL board takes no tab\n");
  }
}

}  // namespace
}  // namespace airside::cli

int main() {
  airside::cli::TestJoin();
  airside::cli::TestFlagValue();
  airside::cli::TestPageArgs();
  airside::cli::TestTabs();
  airside::cli::TestBoards();
  if (airside::cli::g_failed > 0) {
    airside::cli::Print(std::to_string(airside::cli::g_failed) + " failed\n");
    return 1;
  }
  airside::cli::Print("ok\n");
  return 0;
}
