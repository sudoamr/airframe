#ifndef TEWAZA_CLI_COMMANDS_H_
#define TEWAZA_CLI_COMMANDS_H_

// The tewaza command's subcommands (cli/main.cc). `args` are the words
// after the subcommand's name. Each returns the exit code.

#include <string>
#include <vector>

namespace tewaza::cli {

// Exit codes beyond 0 and 1, as the agent commands have always used them.
inline constexpr int kExitApiError = 2;     // the server said no
inline constexpr int kExitUsage = 64;       // EX_USAGE
inline constexpr int kExitNoServer = 69;    // EX_UNAVAILABLE
inline constexpr int kExitNotRunning = 3;   // `server status`, as systemctl

// tewaza server run|start|stop|status|logs|install|uninstall
int ServerCommand(const std::vector<std::string>& args);

// tewaza api list|describe|call
int ApiCommand(const std::vector<std::string>& args);

// tewaza client ls|inspect (client_command.cc)
int ClientCommand(const std::vector<std::string>& args);

// tewaza open|click|type|eval|show ... (page_command.cc): the commands
// agents drive pages with. Unknown commands end up here too.
int PageCommand(const std::string& command,
                const std::vector<std::string>& args);

// `tewaza server run`: the server in this process, on the lib
// (engine_mac.cc, engine_linux.cc). `args` go to the engine, after its
// program name. Returns only if it couldn't start.
int RunEngine(const std::vector<std::string>& args);

// What `tewaza help` prints for the commands above.
extern const char kServerHelp[];
extern const char kApiHelp[];
extern const char kClientHelp[];
extern const char kPageHelp[];

}  // namespace tewaza::cli

#endif  // TEWAZA_CLI_COMMANDS_H_
