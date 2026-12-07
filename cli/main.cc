// tewaza: the server and the CLI in one binary (docs/architecture.md).
//
//   tewaza server run           loads the lib and runs the server here
//   tewaza server start|stop... manages it as a daemon (server_command.cc)
//   tewaza api ...              any API method (api_command.cc)
//
// Everything but `server run` is a small client of the server's socket and
// never loads the lib. So this binary must not link //base or anything else
// the lib contains (the process would hold two copies once it loads):
// plain C++, the standard library and POSIX.

#include <stdlib.h>
#include <unistd.h>

#include <string>
#include <vector>

#include "tewaza/cli/commands.h"
#include "tewaza/cli/system.h"

namespace tewaza::cli {
namespace {

// TODO(13): the agent commands (open, click, type, eval, show ...) are
// still the shell script cli/tewaza, shipped beside this binary as
// tewaza-legacy. Commands this binary doesn't know go there until they're
// ported.
std::string LegacyScript() {
  if (std::string script = Env("TEWAZA_LEGACY_CLI"); !script.empty()) {
    return script;
  }
  const std::string exe = ExePath();
#if defined(__APPLE__)
  // <App>.app/Contents/MacOS/tewaza -> <App>.app/Contents/Resources/
  return Dirname(Dirname(exe)) + "/Resources/tewaza-legacy";
#else
  return Dirname(exe) + "/tewaza-legacy";
#endif
}

int Forward(const std::vector<std::string>& args) {
  const std::string script = LegacyScript();
  if (!Exists(script)) {
    Err("tewaza: unknown command " + (args.empty() ? "" : args[0]) +
        " (tewaza help)\n");
    return kExitUsage;
  }
#if defined(__APPLE__)
  // The script looks for tewaza-view beside itself; on a Mac it's beside
  // the bundle (out/Release).
  if (Env("TEWAZA_VIEW").empty()) {
    const std::string bundle = Dirname(Dirname(Dirname(ExePath())));
    const std::string view = Dirname(bundle) + "/tewaza-view";
    if (IsExecutable(view)) {
      setenv("TEWAZA_VIEW", view.c_str(), 1);
    }
  }
#endif
  std::vector<std::string> argv = {"/bin/sh", script};
  argv.insert(argv.end(), args.begin(), args.end());
  Exec(argv);
  Err("tewaza: can't run " + script + "\n");
  return 1;
}

int Help() {
  Out(std::string(
          "tewaza: a real Chrome for agents, run by the tewaza server.\n"
          "\n"
          "The server:\n") +
      kServerHelp +
      "\n"
      "Its API (docs/api.md):\n" +
      kApiHelp +
      "\n"
      "  tewaza version\n"
      "\n"
      "Driving pages:\n");
  return Forward({"help"});
}

}  // namespace
}  // namespace tewaza::cli

int main(int argc, char** argv) {
  using namespace tewaza::cli;
  std::vector<std::string> args;
#pragma clang unsafe_buffer_usage begin
  for (int i = 1; i < argc; ++i) {
    args.emplace_back(argv[i]);
  }
#pragma clang unsafe_buffer_usage end
  // Very old macOS adds a process serial number to apps it launches.
  if (!args.empty() && args[0].starts_with("-psn_")) {
    args.erase(args.begin());
  }
  // Opened as an app (Finder, a login item) rather than from a shell: run
  // the server.
  if (args.empty() && getppid() == 1) {
    args = {"server", "run"};
  }
  const std::string command = args.empty() ? "help" : args[0];
  const std::vector<std::string> rest(args.begin() + (args.empty() ? 0 : 1),
                                      args.end());

  if (command == "server") {
#if defined(__APPLE__)
    // Run through a symlink (~/.local/bin/tewaza): the engine finds its
    // bundle from its executable's path, so start again from the real one.
    if (!rest.empty() && rest[0] == "run" && StartedExePath() != ExePath()) {
      std::vector<std::string> again = {ExePath()};
      again.insert(again.end(), args.begin(), args.end());
      Exec(again);
    }
#endif
    return ServerCommand(rest);
  }
  if (command == "api") {
    return ApiCommand(rest);
  }
  if (command == "help" || command == "-h" || command == "--help") {
    return Help();
  }
  if (command == "version" || command == "--version") {
    Out("tewaza " TEWAZA_VERSION "\n");
    return 0;
  }
  return Forward(args);
}
