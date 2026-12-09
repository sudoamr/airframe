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
  Expect("own --tab --client",
         ArrangePageArgs("own", {"--tab", "t_2", "--client", "Airside"}),
         {"--tab=t_2", "--client=Airside"});
  Expect("own --tab alone", ArrangePageArgs("own", {"--tab", "--request"}),
         {"--tab", "--request"});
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

}  // namespace
}  // namespace airside::cli

int main() {
  airside::cli::TestJoin();
  airside::cli::TestFlagValue();
  airside::cli::TestPageArgs();
  if (airside::cli::g_failed > 0) {
    airside::cli::Print(std::to_string(airside::cli::g_failed) + " failed\n");
    return 1;
  }
  airside::cli::Print("ok\n");
  return 0;
}
