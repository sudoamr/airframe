// airside: the server and the CLI in one binary (docs/architecture.md).
//
//   airside server run           loads the lib and runs the server here
//   airside server start|stop... manages it as a daemon (server_command.cc)
//   airside api ...              any API method (api_command.cc)
//   airside client ls|inspect    who's connected (client_command.cc)
//   airside relay ...            the relay for share links (relay_command.cc)
//   airside ls|open|click ...    driving pages (page_command.cc)
//   airside update|uninstall     runs the installer inside this release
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
#include "airside/cli/flags.h"
#include "airside/cli/rpc.h"
#include "airside/cli/system.h"

namespace airside::cli {
namespace {

constexpr char kInstallHelp[] =
    "  airside update [--check] [--json] [--beta|--stable] [--version=X.Y.Z]\n"
    "                                       update Airside from airside.run "
    "(--check: only say\n"
    "                                       whether there's a newer one)\n"
    "  airside uninstall [--keep-data] [--yes]\n"
    "                                       remove Airside, the server and "
    "this command (and your\n"
    "                                       profiles, unless --keep-data)\n";

// `airside update|uninstall ...`: the installer that came with this release
// (install/install.sh; Airside Server.app's Resources on a Mac, beside
// airside on Linux), so updating is the same code as installing.
int Installer(const std::string& command,
              const std::vector<std::string>& rest) {
#if defined(__APPLE__)
  const std::string script =
      Dirname(Dirname(ExePath())) + "/Resources/install.sh";
#else
  const std::string script = Dirname(ExePath()) + "/install.sh";
#endif
  if (!Exists(script)) {
    Err("airside: this airside has no installer beside it (" + script +
        "): update with curl -fsSL https://airside.run/install | sh\n");
    return 1;
  }
  std::vector<std::string> argv = {"/bin/sh", script, command};
  argv.insert(argv.end(), rest.begin(), rest.end());
  Exec(argv);
  Err("airside: couldn't run " + script + "\n");
  return 1;
}

// airside help [pages | network | server | all]: an agent's commands, short;
// a topic in full.
int Help(const std::vector<std::string>& rest) {
  const std::string topic = rest.empty() ? std::string() : rest[0];
  const std::string pages =
      std::string("Driving pages:\n") + kReadHelp + kPagesHelp;
  const std::string network =
      std::string("The tab's network and console:\n") + kNetworkHelp;
  const std::string server =
      std::string("The server:\n") + kServerHelp +
      "\n"
      "Its API:\n" +
      kApiHelp +
      "\n"
      "Clients:\n" +
      kClientHelp +
      "\n"
      "Airside itself:\n"
      "  airside version\n" +
      kInstallHelp +
      "\n"
      "The relay for share links, on a public machine "
      "(airside.run/docs/sharing):\n" +
      kRelayHelp;
  if (topic == "pages") {
    Out(pages);
  } else if (topic == "network" || topic == "console") {
    Out(network);
  } else if (topic == "server") {
    Out(server);
  } else if (topic == "client") {
    Out(kClientHelp);
  } else if (topic == "api") {
    Out(kApiHelp);
  } else if (topic == "relay") {
    Out(kRelayHelp);
  } else if (topic == "update" || topic == "uninstall") {
    Out(kInstallHelp);
  } else if (topic == "all") {
    Out(pages + "\n" + network + "\n" + server);
  } else {
    if (!topic.empty()) {
      if (const std::string detail = PageCommandHelp(topic); !detail.empty()) {
        Out(detail);
        return 0;
      }
      Err("airside: no help on " + topic + "\n\n");
    }
    Out(std::string(
            "airside: a real Chrome for agents. https://airside.run\n\n") +
        kPageHelp);
    return topic.empty() ? 0 : 2;
  }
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
  // `airside -t t_3 eval ...`: the tab may come before the command too.
  args = CommandFirst(args);
  const std::string command = args.empty() ? "help" : args[0];
  const std::vector<std::string> rest(args.begin() + (args.empty() ? 0 : 1),
                                      args.end());

  // Local, even for commands that would otherwise start or modify a tab.
  // After -- the same words can be literal input.
  for (const auto& arg : rest) {
    if (arg == "--") {
      break;
    }
    if (arg == "--help" || arg == "-h") {
      return Help({command});
    }
  }

  if (command == "update" || command == "uninstall") {
    return Installer(command, rest);
  }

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

  // Agents just work: a command that finds no server starts it (on a Mac,
  // through Airside). Not the server's own commands, nor `api` describing
  // methods... any call does it.
  if (command != "server" && command != "help" && command != "-h" &&
      command != "--help" && command != "version" &&
      command != "--version") {
    SetServerStarter(&StartOnDemand);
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
    return Help(rest);
  }
  if (command == "version" || command == "--version") {
    Out("airside " AIRSIDE_VERSION " (build " + std::to_string(AIRSIDE_BUILD) +
        ")\nhttps://airside.run\n");
    return 0;
  }
  // There's no current tab any more (each command names its tab with -t):
  // forget the old CLI's (<home>/cli-tab-<person>). Remove once nobody runs
  // a build from before.
  RemoveFilesStartingWith(HomeDir(), "cli-tab-");
  if (IsNetworkCommand(command)) {
    return NetworkCommand(command, rest);
  }
  return PageCommand(command, rest);
}
