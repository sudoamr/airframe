// airside: the server and the CLI in one binary (docs/architecture.md).
//
//   airside server run           loads the lib and runs the server here
//   airside server start|stop... manages it as a daemon (server_command.cc)
//   airside api ...              any API method (api_command.cc)
//   airside client ls|inspect    who's connected (client_command.cc)
//   airside relay ...            the relay for share links (relay_command.cc)
//   airside ls|open|click ...    driving pages (page_command.cc)
//
// Everything but `server run` is a small client of the server's socket and
// never loads the lib. So this binary must not link //base or anything else
// the lib contains (the process would hold two copies once it loads):
// plain C++, the standard library and POSIX.

#include <unistd.h>

#include <string>
#include <vector>

#include "airside/airside_version.h"  // generated (BUILD.gn)
#include "airside/cli/commands.h"
#include "airside/cli/system.h"

namespace airside::cli {
namespace {

int Help() {
  Out(std::string(
          "airside: a real Chrome for agents, run by the Airside server.\n"
          "https://airside.run · https://github.com/AirsideHQ\n"
          "\n"
          "The server:\n") +
      kServerHelp +
      "\n"
      "Its API (docs/api.md):\n" +
      kApiHelp +
      "\n"
      "Clients:\n" +
      kClientHelp +
      "\n"
      "  airside version\n"
      "\n"
      "Driving pages:\n" +
      kPageHelp +
      "\n"
      "The tab's network and console:\n" +
      kNetworkHelp +
      "\n"
      "The relay for share links, on a public machine (docs/sharing.md):\n" +
      kRelayHelp);
  return 0;
}

}  // namespace
}  // namespace airside::cli

int main(int argc, char** argv) {
  using namespace airside::cli;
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

  if (command == "relay") {
    // A small program on a public machine: never the engine, nor the
    // server's home.
    return RelayCommand(rest);
  }

  const bool starts_server =
      command == "server" && !rest.empty() &&
      (rest[0] == "run" || rest[0] == "start" || rest[0] == "install");
  if (!MoveFromTewaza(starts_server) && starts_server) {
    return 1;
  }

  if (command == "server") {
#if defined(__APPLE__)
    // Run through a symlink (~/.local/bin/airside): the engine finds its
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
  if (command == "client") {
    return ClientCommand(rest);
  }

  if (command == "help" || command == "-h" || command == "--help") {
    return Help();
  }
  if (command == "version" || command == "--version") {
    Out("airside " AIRSIDE_VERSION " (build " + std::to_string(AIRSIDE_BUILD) +
        ")\nhttps://airside.run\n");
    return 0;
  }
  if (IsNetworkCommand(command)) {
    return NetworkCommand(command, rest);
  }
  return PageCommand(command, rest);
}
