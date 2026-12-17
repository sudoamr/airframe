#ifndef AIRSIDE_CLI_COMMANDS_H_
#define AIRSIDE_CLI_COMMANDS_H_

// The airside command's subcommands (cli/main.cc). `args` are the words
// after the subcommand's name. Each returns the exit code.

#include <string>
#include <vector>

namespace airside::cli {

// Exit codes beyond 0 and 1, as the agent commands have always used them.
inline constexpr int kExitApiError = 2;     // the server said no
inline constexpr int kExitUsage = 64;       // EX_USAGE
inline constexpr int kExitNoServer = 69;    // EX_UNAVAILABLE
inline constexpr int kExitNotRunning = 3;   // `server status`, as systemctl

// airside server run|start|stop|restart|status|logs|install|uninstall
int ServerCommand(const std::vector<std::string>& args);

// A command found no server: on a Mac, opens Airside (which runs it) and
// waits for it; true once it answers. Elsewhere, false.
bool StartOnDemand();

// airside api list|describe|call
int ApiCommand(const std::vector<std::string>& args);

// airside client ls|inspect (client_command.cc)
int ClientCommand(const std::vector<std::string>& args);

// airside relay run|install|uninstall|status|token (relay_command.cc): the
// relay for share links, on a public machine (docs/sharing.md).
int RelayCommand(const std::vector<std::string>& args);

// airside open|click|type|eval|show ... (page_command.cc): the commands
// agents drive pages with. Unknown commands end up here too.
int PageCommand(const std::string& command,
                const std::vector<std::string>& args);

// airside network ..., console (network_command.cc): a tab's
// network log, console, rules and breakpoints.
bool IsNetworkCommand(const std::string& command);
int NetworkCommand(const std::string& command,
                   const std::vector<std::string>& args);

// `airside server run`: the server in this process, on the lib
// (engine_mac.cc, engine_linux.cc). `args` go to the engine, after its
// program name. Returns only if it couldn't start.
int RunEngine(const std::vector<std::string>& args);

// Once, after the rename from Tewaza: moves the server's home and the
// profiles' caches to their new names (with AIRSIDE_HOME set: TEWAZA_HOME,
// if set, to AIRSIDE_HOME). `server_command` (server run,
// start, install): it may also stop a server still running under the old
// name and replace an old login item. False if the move failed (the server
// shouldn't start in an empty home then). Remove once nobody runs a Tewaza
// build (docs/architecture.md, "Names").
bool MoveFromTewaza(bool server_command);

// What `airside help` prints for the commands above.
extern const char kServerHelp[];
extern const char kApiHelp[];
extern const char kClientHelp[];
extern const char kPageHelp[];
extern const char kPagesHelp[];
extern const char kReadHelp[];
std::string PageCommandHelp(const std::string& command);
extern const char kNetworkHelp[];
extern const char kRelayHelp[];

}  // namespace airside::cli

#endif  // AIRSIDE_CLI_COMMANDS_H_
