// airside server run|start|stop|restart|status|logs|install|uninstall: the
// server as a daemon, Rex-style. On a Mac the server is Airside's (the menu
// bar app runs it, and Quit stops both): start opens Airside, stop quits
// it, and Airside's Open at login starts it at login. On Linux it's a
// server alone, started at login by a systemd user unit.

#include <fcntl.h>
#include <pwd.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <cstdio>
#include <ctime>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "airside/cli/commands.h"
#include "airside/cli/flags.h"
#include "airside/cli/json.h"
#include "airside/cli/rpc.h"
#include "airside/cli/system.h"

#if defined(__APPLE__)
extern char** environ;
#endif

namespace airside::cli {

const char kServerHelp[] =
    "  airside server run [<engine flags>]   the server, in the foreground\n"
    "  airside server start                  start it in the background "
    "(on a Mac: opens\n"
    "                                       Airside in the menu bar, which "
    "runs it); returns\n"
    "                                       once it answers (commands start "
    "it by themselves)\n"
    "  airside server stop                   stop it (on a Mac: quits "
    "Airside too); saved\n"
    "                                       profiles' tabs come back at the "
    "next start\n"
    "  airside server restart                stop and start again at once; "
    "tabs come back\n"
    "  airside server status [--json]        running?, pid, version, uptime, "
    "socket, home\n"
    "  airside server logs [-f] [-n <lines>] its log (<home>/server.log)\n"
    "  airside server install [--dry-run]    put airside on the PATH "
    "(~/.local/bin); on Linux\n"
    "                                       also start the server at login "
    "and keep it running\n"
    "                                       (on a Mac, Airside's Open at "
    "login does)\n"
    "  airside server uninstall [--dry-run]  undo install\n"
    "  airside server relay [--url <relay> --token <token>] [--hostname <name>]\n"
    "                      [--staging | --production] [--off] [--renew] [--json]\n"
    "                                       share links through your relay "
    "(airside.run/docs/sharing):\n"
    "                                       set it up, or show its state "
    "(<relay>: wss://<name>\n"
    "                                       through Cloudflare, or "
    "host[:port] directly)\n";

namespace {

#if defined(__APPLE__)
constexpr char kLaunchAgentLabel[] = "run.airside.server";
#else
constexpr char kUnitName[] = "airside.service";
#endif

constexpr int kStartTimeoutMs = 90 * 1000;
constexpr int kStopTimeoutMs = 30 * 1000;

void Say(std::string_view text) {
  Out(std::string(text) + "\n");
}

void Complain(std::string_view text) {
  Err("airside: " + std::string(text) + "\n");
}

bool HasFlag(const std::vector<std::string>& args, std::string_view flag) {
  return std::ranges::find(args, flag) != args.end();
}

std::string LogPath() {
  return HomeDir() + "/server.log";
}

// The server's pid from <home>/server.json, or 0.
int ServerPid() {
  std::optional<std::string> text = ReadFile(HomeDir() + "/server.json");
  std::optional<Json> info = text ? Json::Parse(*text) : std::nullopt;
  const Json* pid = info ? info->Find("pid") : nullptr;
  if (!pid || pid->type() != Json::Type::kNumber) {
    return 0;
  }
  return static_cast<int>(pid->number());
}

// Waits until `done` holds, up to `timeout_ms`.
template <typename Done>
bool WaitFor(Done done, int timeout_ms) {
  for (int waited = 0; waited < timeout_ms; waited += 250) {
    if (done()) {
      return true;
    }
    SleepMs(250);
  }
  return done();
}

// Asks a running server to quit and waits until it's gone.
bool QuitServer() {
  const int pid = ServerPid();
  Call(SocketPath(), "server.quit", Json::Object(), 10 * 1000);
  // Its process gone (a new server may already answer: Airside
  // starts one when it finds none).
  return WaitFor(
      [&] {
        return pid > 0 ? !ProcessAlive(pid) : !Answers(SocketPath(), 1000);
      },
      kStopTimeoutMs);
}

// The AIRSIDE_* variables, for a server started elsewhere (LaunchServices,
// launchd, systemd) to see the same home.
std::vector<std::string> AirsideEnvironment() {
  std::vector<std::string> vars;
  for (char** env = environ; env && *env; env = std::next(env)) {
    std::string_view var(*env);
    if (var.starts_with("AIRSIDE_")) {
      vars.emplace_back(var);
    }
  }
  return vars;
}

void PrintCommand(const std::vector<std::string>& argv) {
  std::string line = "would run:";
  for (const std::string& arg : argv) {
    line += ' ';
    line += arg.find_first_of(" '\"") == std::string::npos
                ? arg
                : "'" + arg + "'";
  }
  Say(line);
}

// Runs `argv`, or with `dry_run` prints it. False if it failed.
bool Do(const std::vector<std::string>& argv, bool dry_run) {
  if (dry_run) {
    PrintCommand(argv);
    return true;
  }
  const int code = Run(argv, /*quiet=*/false);
  if (code != 0) {
    Complain(argv[0] + " failed (" + std::to_string(code) + ")");
  }
  return code == 0;
}

// ---- Airside, which runs the server on a Mac ---------------------------------

#if defined(__APPLE__)

// <home>/app.json, which Airside writes while it runs: {"pid", "path"}.
struct AppInfo {
  int pid = 0;
  std::string path;
};

AppInfo ReadAppInfo() {
  AppInfo app;
  std::optional<std::string> text = ReadFile(HomeDir() + "/app.json");
  std::optional<Json> info = text ? Json::Parse(*text) : std::nullopt;
  if (!info) {
    return app;
  }
  if (const Json* pid = info->Find("pid");
      pid && pid->type() == Json::Type::kNumber) {
    app.pid = static_cast<int>(pid->number());
  }
  app.path = info->FindString("path");
  return app;
}

// Airside runs (for this home).
bool AppRunning() {
  const AppInfo app = ReadAppInfo();
  return app.pid > 0 && ProcessAlive(app.pid);
}

// This command was run by Airside (it starts and stops the server itself).
bool FromAirside() {
  return !Env("AIRSIDE_APP_PID").empty();
}

// Opens Airside in the menu bar (`open -g`), which starts the server: the
// copy that ran last for this home, else /Applications/Airside.app (the
// person's own home only), else the one LaunchServices knows. False if
// there's none.
bool OpenAirside() {
  const bool default_home = Env("AIRSIDE_HOME").empty();
  std::string path = ReadAppInfo().path;
  if (!path.ends_with(".app") || !Exists(path)) {
    path = default_home && Exists("/Applications/Airside.app")
               ? "/Applications/Airside.app"
               : std::string();
  }
  if (path.empty() && !default_home) {
    return false;  // a test home opens only its own copy
  }
  // Not this shell's dev settings (open hands its environment on).
  std::vector<std::string> argv = {"/usr/bin/env", "-u", "AIRSIDE_SERVER_APP",
                                   "-u", "AIRSIDE_APP_PID", "/usr/bin/open",
                                   "-g"};
  if (!default_home) {
    argv.insert(argv.end(), {"--env", "AIRSIDE_HOME=" + Env("AIRSIDE_HOME")});
  }
  if (path.empty()) {
    argv.insert(argv.end(), {"-b", "run.airside.app"});
  } else {
    argv.insert(argv.end(), {"-a", path});
  }
  std::string ignored;
  return RunCapture(argv, &ignored) == 0;
}

#endif

// ---- start at login ---------------------------------------------------------

#if defined(__APPLE__)

std::string Uid() {
  return std::to_string(getuid());
}

std::string XmlEscape(std::string_view text) {
  std::string out;
  for (const char c : text) {
    switch (c) {
      case '&':
        out += "&amp;";
        break;
      case '<':
        out += "&lt;";
        break;
      case '>':
        out += "&gt;";
        break;
      default:
        out += c;
    }
  }
  return out;
}

std::string LaunchAgentPath() {
  return UserHome() + "/Library/LaunchAgents/" + kLaunchAgentLabel + ".plist";
}

std::string LaunchdTarget() {
  return "gui/" + Uid() + "/" + kLaunchAgentLabel;
}

bool LaunchAgentLoaded() {
  std::string ignored;
  return RunCapture({"/bin/launchctl", "print", LaunchdTarget()}, &ignored) ==
         0;
}

std::string LaunchAgentPlist() {
  const std::string log = XmlEscape(LogPath());
  std::string plist =
      "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
      "<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" "
      "\"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">\n"
      "<plist version=\"1.0\">\n<dict>\n"
      "  <key>Label</key><string>" +
      std::string(kLaunchAgentLabel) +
      "</string>\n"
      "  <key>ProgramArguments</key>\n  <array>\n"
      "    <string>" +
      XmlEscape(StableExePath()) +
      "</string>\n"
      "    <string>server</string>\n    <string>run</string>\n"
      "  </array>\n"
      "  <key>RunAtLoad</key><true/>\n"
      "  <!-- Back after a crash; `airside server stop` keeps it stopped. -->\n"
      "  <key>KeepAlive</key><dict><key>SuccessfulExit</key><false/></dict>\n"
      "  <key>ProcessType</key><string>Interactive</string>\n"
      "  <key>LimitLoadToSessionType</key><string>Aqua</string>\n"
      "  <key>StandardOutPath</key><string>" +
      log +
      "</string>\n"
      "  <key>StandardErrorPath</key><string>" +
      log + "</string>\n";
  const std::vector<std::string> env = AirsideEnvironment();
  if (!env.empty()) {
    plist += "  <key>EnvironmentVariables</key>\n  <dict>\n";
    for (const std::string& var : env) {
      const size_t eq = var.find('=');
      plist += "    <key>" + XmlEscape(var.substr(0, eq)) + "</key><string>" +
               XmlEscape(var.substr(eq + 1)) + "</string>\n";
    }
    plist += "  </dict>\n";
  }
  plist += "</dict>\n</plist>\n";
  return plist;
}

bool LoginItemInstalled() {
  return Exists(LaunchAgentPath());
}

// Starts the installed LaunchAgent's server.
bool StartLoginItem() {
  if (LaunchAgentLoaded()) {
    return Do({"/bin/launchctl", "kickstart", LaunchdTarget()}, false);
  }
  return Do({"/bin/launchctl", "bootstrap", "gui/" + Uid(), LaunchAgentPath()},
            false);
}

bool InstallLoginItem(bool dry_run) {
  const std::string path = LaunchAgentPath();
  const std::string plist = LaunchAgentPlist();
  if (dry_run) {
    Say("would write " + path + ":");
    Out(plist);
  } else if (!MakeDirs(Dirname(path)) || !WriteFile(path, plist)) {
    Complain("can't write " + path);
    return false;
  }
  if (!dry_run && LaunchAgentLoaded()) {
    Do({"/bin/launchctl", "bootout", LaunchdTarget()}, false);
  }
  // A server started some other way hands over to launchd.
  if (!dry_run && Answers(SocketPath())) {
    Say("Restarting the server under launchd (its tabs close; saved "
        "profiles stay).");
    QuitServer();
  }
  return Do({"/bin/launchctl", "bootstrap", "gui/" + Uid(), path}, dry_run);
}

bool UninstallLoginItem(bool dry_run) {
  const std::string path = LaunchAgentPath();
  if (!dry_run && LaunchAgentLoaded()) {
    if (Answers(SocketPath())) {
      QuitServer();  // cleanly, before launchd's SIGTERM
    }
    Do({"/bin/launchctl", "bootout", LaunchdTarget()}, false);
  } else if (dry_run) {
    PrintCommand({"/bin/launchctl", "bootout", LaunchdTarget()});
  }
  if (dry_run) {
    Say("would remove " + path);
  } else {
    RemoveFile(path);
  }
  return true;
}

#else  // Linux

std::string UnitPath() {
  std::string config = Env("XDG_CONFIG_HOME");
  if (config.empty() || config[0] != '/') {
    config = UserHome() + "/.config";
  }
  return config + "/systemd/user/" + kUnitName;
}

std::string SystemdQuote(std::string_view text) {
  std::string out = "\"";
  for (const char c : text) {
    if (c == '"' || c == '\\') {
      out += '\\';
    }
    out += c;
  }
  return out + "\"";
}

std::string Unit() {
  std::string unit =
      "[Unit]\n"
      "Description=airside server\n"
      "After=network.target\n"
      "\n"
      "[Service]\n"
      "ExecStart=" +
      SystemdQuote(StableExePath()) +
      " server run\n"
      "# Back after a crash; `airside server stop` keeps it stopped.\n"
      "Restart=on-failure\n"
      "# SIGTERM to the browser only: it quits its child processes itself.\n"
      "KillMode=mixed\n"
      "StandardOutput=append:" +
      LogPath() + "\nStandardError=append:" + LogPath() + "\n";
  for (const std::string& var : AirsideEnvironment()) {
    unit += "Environment=" + SystemdQuote(var) + "\n";
  }
  unit +=
      "\n"
      "[Install]\n"
      "WantedBy=default.target\n";
  return unit;
}

bool LoginItemInstalled() {
  return Exists(UnitPath());
}

bool StartLoginItem() {
  return Do({"/usr/bin/env", "systemctl", "--user", "start", kUnitName},
            false);
}

bool InstallLoginItem(bool dry_run) {
  const std::string path = UnitPath();
  const std::string unit = Unit();
  if (dry_run) {
    Say("would write " + path + ":");
    Out(unit);
  } else if (!MakeDirs(Dirname(path)) || !MakePrivateDirs(HomeDir()) ||
             !WriteFile(path, unit)) {
    Complain("can't write " + path);
    return false;
  }
  if (!Do({"/usr/bin/env", "systemctl", "--user", "daemon-reload"},
          dry_run)) {
    return false;
  }
  if (!dry_run && Answers(SocketPath())) {
    Say("Restarting the server under systemd (its tabs close; saved "
        "profiles stay).");
    QuitServer();
  }
  if (!Do({"/usr/bin/env", "systemctl", "--user", "enable", "--now",
           kUnitName},
          dry_run)) {
    return false;
  }
  // systemd starts a lingering user's units at boot.
  const passwd* pw = getpwuid(getuid());
  const std::string user = pw && pw->pw_name ? pw->pw_name : Env("USER");
  if (!Exists("/var/lib/systemd/linger/" + user)) {
    Say("To start it at boot rather than at login: loginctl enable-linger " +
        user);
  }
  return true;
}

bool UninstallLoginItem(bool dry_run) {
  if (!dry_run && Answers(SocketPath())) {
    QuitServer();
  }
  Do({"/usr/bin/env", "systemctl", "--user", "disable", "--now", kUnitName},
     dry_run);
  if (dry_run) {
    Say("would remove " + UnitPath());
  } else {
    RemoveFile(UnitPath());
  }
  Do({"/usr/bin/env", "systemctl", "--user", "daemon-reload"}, dry_run);
  return true;
}

#endif

// ---- airside on the PATH -----------------------------------------------------

std::string PathLink() {
  return UserHome() + "/.local/bin/airside";
}

bool OnPath(const std::string& dir) {
  const std::string path = Env("PATH");
  size_t start = 0;
  while (start <= path.size()) {
    size_t end = path.find(':', start);
    if (end == std::string::npos) {
      end = path.size();
    }
    if (path.substr(start, end - start) == dir) {
      return true;
    }
    start = end + 1;
  }
  return false;
}

void InstallPathLink(bool dry_run) {
  const std::string link = PathLink();
  const std::string exe = StableExePath();
  if (Exists(link) && !IsSymlink(link)) {
    Complain(link + " is there and isn't a symlink: left alone");
    return;
  }
  if (IsSymlink(link) && ReadLink(link) == exe) {
    Say(link + " -> " + exe);
  } else if (dry_run) {
    Say("would link " + link + " -> " + exe);
  } else {
    MakeDirs(Dirname(link));
    RemoveFile(link);
    if (symlink(exe.c_str(), link.c_str()) != 0) {
      Complain("can't link " + link);
      return;
    }
    Say(link + " -> " + exe);
  }
  if (!OnPath(Dirname(link))) {
    Say(Dirname(link) + " isn't on your PATH: add it to use `airside`.");
  }
}

void UninstallPathLink(bool dry_run) {
  const std::string link = PathLink();
  const std::string target = IsSymlink(link) ? ReadLink(link) : "";
  if (target != StableExePath() && target != ExePath()) {
    return;  // not ours
  }
  if (dry_run) {
    Say("would remove " + link);
  } else {
    RemoveFile(link);
  }
}

// ---- from Tewaza, the name before Airside ----------------------------------

#if !defined(__APPLE__)
std::string ConfigRoot() {
  std::string config = Env("XDG_CONFIG_HOME");
  if (config.empty() || config[0] != '/') {
    config = UserHome() + "/.config";
  }
  return config;
}
#endif

// Where the profiles' caches are (browser/profile.cc, CacheDirFor).
std::string CacheRoot() {
#if defined(__APPLE__)
  return UserHome() + "/Library/Caches";
#else
  std::string cache = Env("XDG_CACHE_HOME");
  if (cache.empty() || cache[0] != '/') {
    cache = UserHome() + "/.cache";
  }
  return cache;
#endif
}

#if defined(__APPLE__)
constexpr char kOldName[] = "Tewaza";
constexpr char kNewName[] = "Airside";
constexpr char kOldLaunchAgentLabel[] = "dev.tewaza.server";
#else
constexpr char kOldName[] = "tewaza";
constexpr char kNewName[] = "airside";
constexpr char kOldUnitName[] = "tewaza.service";
#endif

std::string OldHomeDir() {
#if defined(__APPLE__)
  return UserHome() + "/Library/Application Support/" + kOldName;
#else
  return ConfigRoot() + "/" + kOldName;
#endif
}

// Takes out the login item (or systemd unit) made under the old name, and
// the old name's link on the PATH. True if there was a login item.
bool RemoveOldLoginItem() {
  bool had = false;
#if defined(__APPLE__)
  const std::string agent = UserHome() + "/Library/LaunchAgents/" +
                            kOldLaunchAgentLabel + ".plist";
  if (Exists(agent)) {
    had = true;
    Run({"/bin/launchctl", "bootout",
         "gui/" + Uid() + "/" + kOldLaunchAgentLabel},
        /*quiet=*/true);
    RemoveFile(agent);
  }
#else
  const std::string unit = ConfigRoot() + "/systemd/user/" + kOldUnitName;
  if (Exists(unit)) {
    had = true;
    Run({"/usr/bin/env", "systemctl", "--user", "disable", "--now",
         kOldUnitName},
        /*quiet=*/true);
    RemoveFile(unit);
    Run({"/usr/bin/env", "systemctl", "--user", "daemon-reload"},
        /*quiet=*/true);
  }
#endif
  const std::string link = UserHome() + "/.local/bin/tewaza";
  if (IsSymlink(link) && Basename(ReadLink(link)) == "tewaza") {
    RemoveFile(link);
  }
  return had;
}

}  // namespace

bool MoveFromTewaza(bool server_command) {
  // A home of its own (AIRSIDE_HOME) was TEWAZA_HOME before, if anything;
  // the default home also brings the caches and the login item along.
  const bool default_home = Env("AIRSIDE_HOME").empty();
  const std::string old_home =
      default_home ? OldHomeDir() : Env("TEWAZA_HOME");
  if (old_home.empty()) {
    return true;
  }
  // Only the server commands stop or replace an old server.
  const bool reinstall =
      default_home && server_command && RemoveOldLoginItem();
  const std::string home = HomeDir();
  if (Exists(old_home) && !Exists(home)) {
    const std::string old_socket = old_home + "/server.sock";
    if (Answers(old_socket, 1000)) {
      if (!server_command) {
        return true;  // later, from `airside server start`
      }
      Err("Stopping the server from before the rename (Tewaza is now "
          "Airside); its tabs close, saved profiles stay.\n");
      Call(old_socket, "server.quit", Json::Object(), 10 * 1000);
      if (!WaitFor([&] { return !Answers(old_socket, 1000); },
                   kStopTimeoutMs)) {
        Complain("the old server didn't stop; its data stays in " +
                 old_home);
        return false;
      }
    }
    MakeDirs(Dirname(home));
    if (rename(old_home.c_str(), home.c_str()) != 0) {
      Complain("can't move " + old_home + " to " + home);
      return false;
    }
    Err("Moved " + old_home + " to " + home + " (Tewaza is now Airside).\n");
    const std::string old_cache = CacheRoot() + "/" + kOldName;
    const std::string cache = CacheRoot() + "/" + kNewName;
    if (default_home && Exists(old_cache) && !Exists(cache)) {
      rename(old_cache.c_str(), cache.c_str());
    }
  }
  if (reinstall) {
    Err("Installing the login item under the new name.\n");
    InstallPathLink(/*dry_run=*/false);
    return InstallLoginItem(/*dry_run=*/false);
  }
  return true;
}

namespace {

// ---- the commands -----------------------------------------------------------

// Held while a server starts: Desktop and a shell starting it at the same
// time would start two. The second waits, then finds it running.
class StartLock {
 public:
  StartLock() {
    MakePrivateDirs(HomeDir());
    fd_ = open((HomeDir() + "/.server-start.lock").c_str(),
               O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    if (fd_ >= 0) {
      flock(fd_, LOCK_EX);
    }
  }
  StartLock(const StartLock&) = delete;
  StartLock& operator=(const StartLock&) = delete;
  ~StartLock() {
    if (fd_ >= 0) {
      close(fd_);  // and the lock with it
    }
  }

 private:
  int fd_ = -1;
};

int Start(const std::vector<std::string>& args) {
  const std::string socket = SocketPath();
  // `--after=<pid>`: a restarting server (server.restart) runs this, and
  // the server starts once that process is gone, as it was started.
  bool direct = false;
  if (std::optional<std::string> after = FlagValue(args, "--after")) {
    int pid = 0;
    std::from_chars(std::to_address(after->cbegin()),
                    std::to_address(after->cend()), pid);
    WaitFor([&] { return pid <= 0 || !ProcessAlive(pid); }, kStopTimeoutMs);
    direct = true;
  }
#if defined(__APPLE__)
  // On a Mac the server is Airside's: open it (in the menu bar), and it
  // starts the server. Airside itself, and a restart, start it here.
  if (!direct && !FromAirside() && !Answers(socket)) {
    if (AppRunning() || OpenAirside()) {
      if (!WaitFor([&] { return Answers(socket, 1000); }, kStartTimeoutMs)) {
        Complain("Airside didn't start the server (airside server logs)");
        return 1;
      }
      Say("The server is running in Airside (pid " +
          std::to_string(ServerPid()) + ").");
      return 0;
    }
  }
#endif
  StartLock lock;
  if (Answers(socket)) {
    Say("The server is already running (pid " + std::to_string(ServerPid()) +
        ").");
    return 0;
  }
  if (LoginItemInstalled()) {
    if (!StartLoginItem()) {
      return 1;
    }
  } else {
#if defined(__APPLE__)
    // Through LaunchServices, so the server is its own app (macOS asks for
    // camera, location... on behalf of Airside Server.app, not of the terminal).
    const std::string bundle = Dirname(Dirname(Dirname(StableExePath())));
    std::vector<std::string> argv = {"/usr/bin/open", "-n", "-g", "-j"};
    for (const std::string& var : AirsideEnvironment()) {
      argv.push_back("--env");
      argv.push_back(var);
    }
    argv.insert(argv.end(), {"-a", bundle, "--args", "server", "run"});
    if (Run(argv) != 0) {
      Complain("couldn't open " + bundle);
      return 1;
    }
#else
    MakePrivateDirs(HomeDir());
    const pid_t pid = fork();
    if (pid < 0) {
      Complain("fork failed");
      return 1;
    }
    if (pid == 0) {
      setsid();
      const int null_fd = open("/dev/null", O_RDONLY);
      const int log_fd =
          open(LogPath().c_str(), O_WRONLY | O_CREAT | O_APPEND, 0644);
      dup2(null_fd, STDIN_FILENO);
      dup2(log_fd >= 0 ? log_fd : null_fd, STDOUT_FILENO);
      dup2(log_fd >= 0 ? log_fd : null_fd, STDERR_FILENO);
      Exec({ExePath(), "server", "run"});
      _exit(127);
    }
#endif
  }
  if (!WaitFor([&] { return Answers(socket, 1000); }, kStartTimeoutMs)) {
    Complain("the server didn't start (airside server logs)");
    return 1;
  }
  Say("The server is running (pid " + std::to_string(ServerPid()) + ").");
  return 0;
}

int Stop() {
#if defined(__APPLE__)
  // Airside goes with its server (it quits when the server stops on
  // purpose).
  const AppInfo app = FromAirside() ? AppInfo() : ReadAppInfo();
  const bool with_app = app.pid > 0 && ProcessAlive(app.pid);
#else
  const bool with_app = false;
#endif
  if (!Answers(SocketPath())) {
    Say("The server isn't running.");
    return 0;
  }
  if (!QuitServer()) {
    Complain("the server didn't quit (pid " + std::to_string(ServerPid()) +
             ")");
    return 1;
  }
#if defined(__APPLE__)
  if (with_app) {
    WaitFor([&] { return !ProcessAlive(app.pid); }, kStopTimeoutMs);
    Say("Airside and its server stopped; saved profiles' tabs come back "
        "when it starts again.");
    return 0;
  }
#endif
  Say("The server stopped; saved profiles' tabs come back when it starts "
      "again.");
  return 0;
}

int Restart() {
  const std::string socket = SocketPath();
  if (!Answers(socket)) {
    return Start({});
  }
  const Reply reply = Call(socket, "server.restart", Json::Object(), 10000);
  if (!reply.ok()) {
    Complain(reply.status == Reply::Status::kError
                 ? reply.value.FindString("message")
                 : reply.message);
    return 1;
  }
  // Down (its tabs saved), then up again with them.
  WaitFor([&] { return !Answers(socket, 500); }, kStopTimeoutMs);
  if (!WaitFor([&] { return Answers(socket, 1000); }, kStartTimeoutMs)) {
    Complain("the server didn't start again (airside server logs)");
    return 1;
  }
  Say("The server restarted (pid " + std::to_string(ServerPid()) +
      "); saved profiles' tabs are back.");
  return 0;
}

int Status(const std::vector<std::string>& args) {
  const std::string socket = SocketPath();
  const Reply version = Call(socket, "server.version", Json::Object(), 5000);
  const bool running = version.ok();
  Json status = Json::Object();
  status.Set("running", Json::Bool(running));
  if (running) {
    const int pid = ServerPid();
    status.Set("pid", Json::Number(pid));
    status.Set("version", Json::String(version.value.FindString("version")));
    for (const char* key : {"build", "api"}) {
      if (const Json* value = version.value.Find(key)) {
        status.Set(key, *value);
      }
    }
    status.Set("uptime_s", Json::Number(ProcessAgeSeconds(pid)));
    const Reply stats = Call(socket, "server.stats", Json::Object(), 5000);
    if (stats.ok()) {
      for (const char* key : {"profiles", "tabs"}) {
        if (const Json* value = stats.value.Find(key)) {
          status.Set(key, *value);
        }
      }
    }
  }
  status.Set("socket", Json::String(socket));
  status.Set("home", Json::String(HomeDir()));
  status.Set("installed", Json::Bool(LoginItemInstalled()));
#if defined(__APPLE__)
  const AppInfo app = ReadAppInfo();
  const bool app_running = app.pid > 0 && ProcessAlive(app.pid);
  Json airside = Json::Object();
  airside.Set("running", Json::Bool(app_running));
  if (app_running) {
    airside.Set("pid", Json::Number(app.pid));
    airside.Set("path", Json::String(app.path));
  }
  status.Set("app", std::move(airside));
#endif

  if (HasFlag(args, "--json")) {
    Say(status.Write(/*pretty=*/true));
  } else {
    auto line = [](std::string_view key, std::string_view value) {
      std::string text(key);
      text.append(std::max<size_t>(1, 11 - key.size()), ' ');
      text += value;
      Say(text);
    };
    line("running", running ? "yes" : "no");
    if (running) {
      line("pid", status.Find("pid")->text());
      std::string v = status.FindString("version");
      if (const Json* build = status.Find("build")) {
        v += " (build " + build->text();
        if (const Json* api = status.Find("api")) {
          v += ", api " + api->text();
        }
        v += ")";
      } else if (const Json* api = status.Find("api")) {
        v += " (api " + api->text() + ")";
      }
      line("version", v);
      line("uptime", FormatDuration(static_cast<long long>(
                         status.Find("uptime_s")->number())));
      if (const Json* profiles = status.Find("profiles")) {
        const Json* tabs = status.Find("tabs");
        line("profiles", profiles->text() + " (" +
                             (tabs ? tabs->text() : "?") + " tabs)");
      }
    }
    line("socket", socket);
    line("home", HomeDir());
#if defined(__APPLE__)
    line("airside", app_running ? "running (pid " + std::to_string(app.pid) +
                                      "), with the server inside"
                                : "not running");
    if (LoginItemInstalled()) {
      line("at login", "an old LaunchAgent (airside server install removes "
                       "it; Airside's Open at login replaces it)");
    }
#else
    line("at login", LoginItemInstalled() ? "yes (airside server install)"
                                          : "no");
#endif
  }
  return running ? 0 : kExitNotRunning;
}

// Writes the file from `offset` to its end; returns the new offset.
long long CopyFrom(const std::string& path, long long offset) {
  const int fd = open(path.c_str(), O_RDONLY | O_CLOEXEC);
  if (fd < 0) {
    return offset;
  }
  std::string chunk;
  while (true) {
    chunk.resize(65536);
    const ssize_t n =
        pread(fd, chunk.data(), chunk.size(), static_cast<off_t>(offset));
    if (n <= 0) {
      break;
    }
    chunk.resize(static_cast<size_t>(n));
    Out(chunk);
    offset += n;
  }
  close(fd);
  return offset;
}

int Logs(const std::vector<std::string>& given) {
  bool follow = false;
  long long lines = 100;
  for (const std::string& arg : JoinFlagValues(given, {"-n", "--lines"})) {
    if (arg == "-f" || arg == "--follow") {
      follow = true;
    } else if (arg.starts_with("-n=") || arg.starts_with("--lines=")) {
      const std::string n = arg.substr(arg.find('=') + 1);
      if (n == "all") {
        lines = -1;
      } else {
        std::from_chars(std::to_address(n.cbegin()), std::to_address(n.cend()),
                        lines);
      }
    } else {
      Complain("airside server logs [-f] [-n <lines>|all]");
      return kExitUsage;
    }
  }
  const std::string path = LogPath();
  long long size = FileSize(path);
  if (size < 0 && !follow) {
    Complain("no log yet (" + path + ")");
    return 1;
  }
  // The last `lines` lines: from the start of the last 4 MB at most.
  long long offset = 0;
  if (size > 0 && lines >= 0) {
    constexpr long long kWindow = 4 << 20;
    const long long from = std::max(0LL, size - kWindow);
    std::string tail;
    const int fd = open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd >= 0) {
      tail.resize(static_cast<size_t>(size - from));
      const ssize_t n =
          pread(fd, tail.data(), tail.size(), static_cast<off_t>(from));
      tail.resize(n > 0 ? static_cast<size_t>(n) : 0);
      close(fd);
    }
    size_t pos = tail.size();
    if (pos > 0 && tail[pos - 1] == '\n') {
      --pos;
    }
    long long found = 0;
    while (pos > 0 && found < lines) {
      const size_t newline = tail.rfind('\n', pos - 1);
      if (newline == std::string::npos) {
        pos = 0;
        break;
      }
      pos = newline;
      ++found;
    }
    if (lines == 0) {
      pos = tail.size();
    } else if (pos > 0 || (from > 0 && found >= lines)) {
      ++pos;  // after the newline
    }
    offset = from + static_cast<long long>(pos);
  }
  offset = CopyFrom(path, std::max(0LL, offset));
  while (follow) {
    SleepMs(250);
    size = FileSize(path);
    if (size >= 0 && size < offset) {
      offset = 0;  // a new log
    }
    if (size > offset) {
      offset = CopyFrom(path, offset);
    }
  }
  return 0;
}

int Install(const std::vector<std::string>& args) {
  const bool dry_run = HasFlag(args, "--dry-run");
#if defined(__APPLE__)
  // No LaunchAgent: Airside runs the server, and its Settings > General >
  // Open at login opens it at login. An older one goes.
  if (LoginItemInstalled()) {
    UninstallLoginItem(dry_run);
  }
  InstallPathLink(dry_run);
  Say("On a Mac the server runs in Airside: turn on Settings > General > "
      "Open at login to start it at login.");
  if (!dry_run && !Answers(SocketPath())) {
    return Start({});
  }
  return 0;
#else
  if (!InstallLoginItem(dry_run)) {
    return 1;
  }
  InstallPathLink(dry_run);
  if (dry_run) {
    return 0;
  }
  if (!WaitFor([] { return Answers(SocketPath(), 1000); }, kStartTimeoutMs)) {
    Complain("installed, but the server didn't start (airside server logs)");
    return 1;
  }
  Say("Installed: the server starts at login and comes back if it crashes "
      "(pid " +
      std::to_string(ServerPid()) + ").");
  return 0;
#endif
}

int Uninstall(const std::vector<std::string>& args) {
  const bool dry_run = HasFlag(args, "--dry-run");
#if defined(__APPLE__)
  if (LoginItemInstalled()) {
    UninstallLoginItem(dry_run);
  }
  UninstallPathLink(dry_run);
  return 0;
#else
  UninstallLoginItem(dry_run);
  UninstallPathLink(dry_run);
  if (!dry_run) {
    Say("Uninstalled; the server is stopped (airside server start runs it "
        "again).");
  }
  return 0;
#endif
}

int RunServer(const std::vector<std::string>& args) {
  if (Answers(SocketPath())) {
    Complain("the server is already running (pid " +
             std::to_string(ServerPid()) + ")");
    return 1;
  }
  RunEngine(args);
  return 1;
}

}  // namespace

// airside server relay: share links' setup (sharing.configure) and state.
int Relay(const std::vector<std::string>& args) {
  auto value = [&](std::string_view flag) { return FlagValue(args, flag); };
  Json params = Json::Object();
  if (std::optional<std::string> url = value("--url")) {
    params.Set("relay", Json::String(*url));
    params.Set("enabled", Json::Bool(true));
  }
  if (std::optional<std::string> token = value("--token")) {
    params.Set("token", Json::String(*token));
    params.Set("enabled", Json::Bool(true));
  }
  if (std::optional<std::string> hostname = value("--hostname")) {
    params.Set("hostname", Json::String(*hostname));
  }
  if (HasFlag(args, "--staging")) {
    params.Set("acme", Json::String("staging"));
  } else if (HasFlag(args, "--production")) {
    params.Set("acme", Json::String("production"));
  }
  if (HasFlag(args, "--off")) {
    params.Set("enabled", Json::Bool(false));
  } else if (HasFlag(args, "--on")) {
    params.Set("enabled", Json::Bool(true));
  }
  Reply reply = params.keys().empty()
                    ? Call(SocketPath(), "sharing.status", Json::Object(), 10000)
                    : Call(SocketPath(), "sharing.configure", params, 10000);
  if (reply.ok() && HasFlag(args, "--renew")) {
    reply = Call(SocketPath(), "sharing.renew", Json::Object(), 10000);
  }
  if (reply.status == Reply::Status::kNoServer) {
    Complain("the server isn't running (airside server start)");
    return kExitNoServer;
  }
  if (!reply.ok()) {
    Complain(reply.status == Reply::Status::kError
                 ? reply.value.FindString("message")
                 : reply.message);
    return kExitApiError;
  }
  const Json& status = reply.value;
  if (HasFlag(args, "--json")) {
    Out(status.Write(true) + "\n");
    return 0;
  }
  const Json* enabled = status.Find("enabled");
  if (!enabled || !enabled->boolean()) {
    Say("Share links are off.");
    if (!status.FindString("relay").empty()) {
      Say("  relay: " + status.FindString("relay") + " (airside server relay "
          "--on turns them on)");
    } else {
      Say("They're optional, and need a relay of your own "
          "(https://airside.run/docs/sharing).\nSet them up with your "
          "relay's address and a token from `airside relay token` there:\n"
          "  airside server relay --url wss://<name> --token <token>   (a relay behind Cloudflare)\n"
          "  airside server relay --url <host> --token <token>   (direct)");
    }
    return 0;
  }
  const Json* link = status.Find("link");
  const Json* certificate = status.Find("certificate");
  const Json* ready = status.Find("ready");
  Say(std::string("Share links are ") +
      (ready && ready->boolean() ? "ready" : "on, not ready") + ": https://" +
      status.FindString("hostname") + "/s/…");
  std::string link_line = "  relay: " + status.FindString("relay") + ", " +
                          (link ? link->FindString("state") : "?");
  if (link && !link->FindString("message").empty()) {
    link_line += " (" + link->FindString("message") + ")";
  }
  Say(link_line);
  if (certificate) {
    std::string line = "  certificate: " + certificate->FindString("state");
    if (const Json* expires = certificate->Find("expires")) {
      const long long left =
          static_cast<long long>(expires->number()) - static_cast<long long>(time(nullptr));
      line += ", ends in " + FormatDuration(left);
    }
    if (const Json* staging = certificate->Find("staging");
        staging && staging->boolean()) {
      line += " (Let's Encrypt staging: browsers won't trust it)";
    }
    if (!certificate->FindString("error").empty()) {
      line += "\n    " + certificate->FindString("error");
    }
    Say(line);
  }
  if (!status.FindString("why").empty()) {
    Say("  " + status.FindString("why"));
  }
  if (const Json* shares = status.Find("shares")) {
    Say("  links open: " + std::to_string(shares->items().size()) +
        " (airside share ls)");
  }
  return 0;
}

bool StartOnDemand() {
#if defined(__APPLE__)
  // Once per command (its own waiting mustn't start it again).
  static bool tried = false;
  if (tried || FromAirside()) {
    return false;
  }
  tried = true;
  SetServerStarter(nullptr);
  if (AppRunning()) {
    Err("airside: waiting for Airside to start the server…\n");
  } else {
    Err("airside: starting Airside (it runs the server)…\n");
    if (!OpenAirside()) {
      return false;
    }
  }
  return WaitFor([] { return Answers(SocketPath(), 1000); }, kStartTimeoutMs);
#else
  return false;
#endif
}

int ServerCommand(const std::vector<std::string>& args) {
  const std::string command = args.empty() ? "" : args[0];
  const std::vector<std::string> rest(args.begin() + (args.empty() ? 0 : 1),
                                      args.end());
  if (command == "run") {
    return RunServer(rest);
  } else if (command == "start") {
    return Start(rest);
  } else if (command == "stop") {
    return Stop();
  } else if (command == "restart") {
    return Restart();
  } else if (command == "status") {
    return Status(rest);
  } else if (command == "logs") {
    return Logs(rest);
  } else if (command == "install") {
    return Install(rest);
  } else if (command == "uninstall") {
    return Uninstall(rest);
  } else if (command == "relay") {
    return Relay(rest);
  }
  (command.empty() ? Out : Err)(kServerHelp);
  return command.empty() ? 0 : kExitUsage;
}

}  // namespace airside::cli
