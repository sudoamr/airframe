// airside relay run|install|uninstall|status|token (cli/relay.h,
// docs/sharing.md): the relay on a public machine, its systemd unit, and
// the tokens that let a Mac connect to it.

#include <fcntl.h>
#include <pwd.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <cstdio>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "airside/cli/commands.h"
#include "airside/cli/json.h"
#include "airside/cli/relay.h"
#include "airside/cli/system.h"
#include "airside/relay/crypto.h"
#include "airside/relay/protocol.h"

namespace airside::cli {

const char kRelayHelp[] =
    "  airside relay run [--https <addr>] [--http <addr>]\n"
    "                                       the relay, in the foreground "
    "(443 and 80;\n"
    "                                       <addr>: 443, 1.2.3.4:443, "
    "[2001:db8::1]:443;\n"
    "                                       Macs' tunnels come on 443, or "
    "on 80 as\n"
    "                                       WebSockets at /.tunnel, as "
    "through Cloudflare)\n"
    "  airside relay install [--https <addr>] [--http <addr>] [--dry-run]\n"
    "                                       run it as a system service "
    "(Linux, as root)\n"
    "  airside relay uninstall [--dry-run]  undo install (tokens stay)\n"
    "  airside relay status [--json]        running?, its Macs, their "
    "traffic\n"
    "  airside relay token [--host <name>]... [--name <text>]\n"
    "                                       a new token for a Mac (paste "
    "it in Airside)\n"
    "  airside relay token ls | rm <id>     the tokens; remove one\n";

namespace {

#if !defined(__APPLE__)
constexpr char kRelayUnit[] = "airside-relay.service";
constexpr char kRelayUser[] = "airside-relay";
#endif
constexpr char kSystemHome[] = "/var/lib/airside-relay";

void Say(std::string_view text) {
  Out(std::string(text) + "\n");
}

int Complain(std::string_view text, int code = 1) {
  Err("airside: " + std::string(text) + "\n");
  return code;
}

double WallTime() {
  timespec now = {};
  clock_gettime(CLOCK_REALTIME, &now);
  return static_cast<double>(now.tv_sec);
}

// Owner-only, through a temporary file and a rename, owned like the
// folder it's in (root writes it for the service's user).
bool WritePrivate(const std::string& path, const std::string& contents) {
  const std::string temp = path + ".tmp";
  const int fd = open(temp.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
  if (fd < 0) {
    return false;
  }
  bool ok = write(fd, contents.data(), contents.size()) ==
            static_cast<ssize_t>(contents.size());
  ok = fsync(fd) == 0 && ok;
  close(fd);
  struct stat dir = {};
  if (ok && geteuid() == 0 && stat(Dirname(path).c_str(), &dir) == 0) {
    ok = chown(temp.c_str(), dir.st_uid, dir.st_gid) == 0;
  }
  if (!ok || rename(temp.c_str(), path.c_str()) != 0) {
    unlink(temp.c_str());
    return false;
  }
  return true;
}

// --listen flags: every value of `flag`, else `fallback`.
std::vector<std::string> Values(const std::vector<std::string>& args,
                                std::string_view flag,
                                std::vector<std::string> fallback,
                                bool* bad) {
  std::vector<std::string> values;
  for (size_t i = 0; i < args.size(); ++i) {
    if (args[i] == flag) {
      if (i + 1 >= args.size()) {
        *bad = true;
        return fallback;
      }
      values.push_back(args[++i]);
    } else if (args[i].starts_with(std::string(flag) + "=")) {
      values.push_back(args[i].substr(flag.size() + 1));
    }
  }
  return values.empty() ? fallback : values;
}

bool HasFlag(const std::vector<std::string>& args, std::string_view flag) {
  return std::ranges::find(args, flag) != args.end();
}

RelayOptions Options(const std::vector<std::string>& args, bool* bad) {
  RelayOptions options;
  options.https = Values(args, "--https", options.https, bad);
  options.http = Values(args, "--http", options.http, bad);
  return options;
}

int Token(const std::vector<std::string>& args) {
  const std::string path = RelayHome() + "/relay.json";
  Json config = ReadRelayConfig();
  if (!config.Find("tokens") || !config.Find("tokens")->is_array()) {
    config.Set("tokens", Json::Array());
  }
  Json* tokens = config.Find("tokens");
  if (args.size() >= 1 && args[0] == "ls") {
    if (tokens->items().empty()) {
      Say("No tokens. Make one: airside relay token");
      return 0;
    }
    for (const Json& entry : tokens->items()) {
      std::string hosts;
      if (const Json* list = entry.Find("hosts")) {
        for (const Json& host : list->items()) {
          hosts += (hosts.empty() ? "" : ", ") + host.text();
        }
      }
      Say(entry.FindString("id") + "  " +
          (entry.FindString("name").empty() ? "-" : entry.FindString("name")) +
          "  " + (hosts.empty() ? "any hostname" : hosts));
    }
    return 0;
  }
  if (args.size() >= 1 && args[0] == "rm") {
    if (args.size() != 2) {
      return Complain("usage: airside relay token rm <id>", kExitUsage);
    }
    Json kept = Json::Array();
    bool found = false;
    for (const Json& entry : tokens->items()) {
      if (entry.FindString("id") == args[1]) {
        found = true;
      } else {
        kept.Append(entry);
      }
    }
    if (!found) {
      return Complain("no token " + args[1], kExitApiError);
    }
    config.Set("tokens", std::move(kept));
    if (!WritePrivate(path, config.Write(true) + "\n")) {
      return Complain("can't write " + path);
    }
    Say("Removed " + args[1] +
        ". A Mac connected with it stays connected until it reconnects.");
    return 0;
  }
  bool bad = false;
  const std::vector<std::string> hosts = Values(args, "--host", {}, &bad);
  const std::vector<std::string> names = Values(args, "--name", {}, &bad);
  if (bad) {
    return Complain("usage: airside relay token [--host <name>]... "
                    "[--name <text>]",
                    kExitUsage);
  }
  Json host_list = Json::Array();
  for (const std::string& host : hosts) {
    const std::string normal = relay::NormalizeHost(host);
    if (normal.empty()) {
      return Complain("bad hostname " + host, kExitUsage);
    }
    host_list.Append(Json::String(normal));
  }
  const relay::Token token = relay::NewToken();
  Json entry = Json::Object();
  entry.Set("id", Json::String(token.id));
  entry.Set("secret", Json::String(relay::Base64Url(token.secret)));
  entry.Set("hosts", std::move(host_list));
  entry.Set("name", Json::String(names.empty() ? "" : names.back()));
  entry.Set("created",
            Json::Number(static_cast<long long>(WallTime())));
  tokens->Append(std::move(entry));
  if (!MakeDirs(RelayHome()) ||
      !WritePrivate(path, config.Write(true) + "\n")) {
    return Complain("can't write " + path);
  }
  if (IsTty(STDOUT_FILENO)) {
    Say("A token for a Mac (keep it secret; `airside relay token rm " +
        token.id + "` ends it):\n");
    Say("  " + relay::FormatToken(token) + "\n");
    Say("Paste it in Airside > Settings > Sharing, or on the Mac:\n"
        "  airside server relay --url <this machine's name or address> "
        "--token <token>");
  } else {
    Say(relay::FormatToken(token));
  }
  return 0;
}

int Status(const std::vector<std::string>& args) {
  const bool json = HasFlag(args, "--json");
  std::optional<std::string> text = ReadFile(RelayHome() + "/status.json");
  std::optional<Json> status = text ? Json::Parse(*text) : std::nullopt;
  const Json* pid = status ? status->Find("pid") : nullptr;
  const bool running = pid && ProcessAlive(static_cast<int>(pid->number()));
  if (json) {
    Json out = status && running ? *status : Json::Object();
    out.Set("running", Json::Bool(running));
    out.Set("home", Json::String(RelayHome()));
    Out(out.Write(true) + "\n");
    return running ? 0 : kExitNotRunning;
  }
  if (!running) {
    Say("The relay isn't running (home " + RelayHome() + ").");
    return kExitNotRunning;
  }
  const long long started =
      static_cast<long long>(status->Find("started")->number());
  Say("The relay is running (pid " + std::to_string(static_cast<int>(pid->number())) +
      ", up " + FormatDuration(static_cast<long long>(WallTime()) - started) +
      ").");
  if (const Json* listen = status->Find("listen")) {
    for (const Json& spec : listen->items()) {
      Say("  listening: " + spec.text());
    }
  }
  const Json* tunnels = status->Find("tunnels");
  if (!tunnels || tunnels->items().empty()) {
    Say("No Mac is connected.");
  } else {
    for (const Json& tunnel : tunnels->items()) {
      std::string hosts;
      for (const Json& host : tunnel.Find("hosts")->items()) {
        hosts += (hosts.empty() ? "" : ", ") + host.text();
      }
      const double in = tunnel.Find("bytes_in")->number();
      const double out = tunnel.Find("bytes_out")->number();
      Say("  " + hosts + ": a Mac at " + tunnel.FindString("peer") +
          " (token " + tunnel.FindString("token") + "), " +
          tunnel.Find("streams")->text() + " open, " +
          tunnel.Find("connections")->text() + " in all, " +
          std::to_string(static_cast<long long>((in + out) / 1024)) +
          " KB");
    }
  }
  return 0;
}

#if !defined(__APPLE__)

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

std::string UnitPath() {
  return std::string("/etc/systemd/system/") + kRelayUnit;
}

bool Do(const std::vector<std::string>& argv, bool dry_run) {
  std::string line;
  for (const std::string& arg : argv) {
    line += (line.empty() ? "" : " ") + arg;
  }
  if (dry_run) {
    Say("would run: " + line);
    return true;
  }
  const int code = Run(argv);
  if (code != 0) {
    Complain(line + " failed (" + std::to_string(code) + ")");
  }
  return code == 0;
}

int Install(const std::vector<std::string>& args) {
  const bool dry_run = HasFlag(args, "--dry-run");
  bool bad = false;
  const RelayOptions options = Options(args, &bad);
  if (bad) {
    return Complain("usage: airside relay install [--https <addr>] "
                    "[--http <addr>] [--dry-run]",
                    kExitUsage);
  }
  if (geteuid() != 0 && !dry_run) {
    return Complain("run it as root (it installs a system service)");
  }
  // Through Versions/Current when installed by install.sh, so the unit
  // outlives the version it was made with (updates keep only a few).
  const std::string exe = StableExePath();
  if (exe.starts_with("/tmp/")) {
    return Complain("put airside where it stays (e.g. /usr/local/bin) "
                    "first: the service runs " + exe);
  }
  std::string command = SystemdQuote(exe) + " relay run";
  for (const std::string& spec : options.https) {
    command += " --https " + spec;
  }
  for (const std::string& spec : options.http) {
    command += " --http " + spec;
  }
  const std::string unit =
      std::string(
          "[Unit]\n"
          "Description=Airside relay (https://airside.run/docs/sharing)\n"
          "After=network-online.target\n"
          "Wants=network-online.target\n"
          "\n"
          "[Service]\n"
          "ExecStart=") +
      command +
      "\n"
      "Environment=AIRSIDE_RELAY_HOME=" + kSystemHome + "\n" +
      "User=" + kRelayUser + "\n" +
      "# Ports 443 and 80, and nothing else a root process could do.\n"
      "AmbientCapabilities=CAP_NET_BIND_SERVICE\n"
      "CapabilityBoundingSet=CAP_NET_BIND_SERVICE\n"
      "NoNewPrivileges=yes\n"
      "ProtectSystem=strict\n"
      "ProtectHome=yes\n"
      "PrivateTmp=yes\n"
      "ReadWritePaths=" + kSystemHome + "\n" +
      "Restart=always\n"
      "RestartSec=2\n"
      "LimitNOFILE=65536\n"
      "MemoryMax=128M\n"
      "\n"
      "[Install]\n"
      "WantedBy=multi-user.target\n";
  if (getpwnam(kRelayUser) == nullptr &&
      !Do({"/usr/sbin/useradd", "--system", "--no-create-home", "--home-dir",
           kSystemHome, "--shell", "/usr/sbin/nologin", kRelayUser},
          dry_run)) {
    return 1;
  }
  if (dry_run) {
    Say(std::string("would make ") + kSystemHome + " (0700, " + kRelayUser +
        ")\nwould write " + UnitPath() + ":");
    Out(unit);
  } else {
    const passwd* user = getpwnam(kRelayUser);
    if (!MakeDirs(kSystemHome) || !user ||
        chown(kSystemHome, user->pw_uid, user->pw_gid) != 0 ||
        chmod(kSystemHome, 0700) != 0) {
      return Complain(std::string("can't make ") + kSystemHome);
    }
    // Tokens made before, as root, become the service's.
    const std::string config = std::string(kSystemHome) + "/relay.json";
    if (Exists(config)) {
      chown(config.c_str(), user->pw_uid, user->pw_gid);
    }
    if (!WriteFile(UnitPath(), unit)) {
      return Complain("can't write " + UnitPath());
    }
  }
  if (!Do({"/usr/bin/env", "systemctl", "daemon-reload"}, dry_run) ||
      !Do({"/usr/bin/env", "systemctl", "enable", "--now", kRelayUnit},
          dry_run) ||
      !Do({"/usr/bin/env", "systemctl", "restart", kRelayUnit}, dry_run)) {
    return 1;
  }
  if (!dry_run) {
    Say("The relay runs (" + std::string(kRelayUnit) +
        "). Make a token for a Mac: airside relay token");
  }
  return 0;
}

int Uninstall(const std::vector<std::string>& args) {
  const bool dry_run = HasFlag(args, "--dry-run");
  if (geteuid() != 0 && !dry_run) {
    return Complain("run it as root");
  }
  Do({"/usr/bin/env", "systemctl", "disable", "--now", kRelayUnit}, dry_run);
  if (dry_run) {
    Say("would remove " + UnitPath());
  } else {
    RemoveFile(UnitPath());
  }
  Do({"/usr/bin/env", "systemctl", "daemon-reload"}, dry_run);
  if (!dry_run) {
    Say(std::string("The relay is gone. Its tokens stay in ") + kSystemHome +
        " (delete the folder to forget them), and so does the user " +
        kRelayUser + ".");
  }
  return 0;
}

#endif  // !defined(__APPLE__)

}  // namespace

std::string RelayHome() {
  if (std::string home = Env("AIRSIDE_RELAY_HOME"); !home.empty()) {
    return home;
  }
  if (geteuid() == 0) {
    return kSystemHome;
  }
#if defined(__APPLE__)
  return UserHome() + "/Library/Application Support/Airside Relay";
#else
  std::string config = Env("XDG_CONFIG_HOME");
  if (config.empty() || config[0] != '/') {
    config = UserHome() + "/.config";
  }
  return config + "/airside-relay";
#endif
}

Json ReadRelayConfig() {
  std::optional<std::string> text = ReadFile(RelayHome() + "/relay.json");
  std::optional<Json> config = text ? Json::Parse(*text) : std::nullopt;
  return config && config->is_object() ? *config : Json::Object();
}

int RelayCommand(const std::vector<std::string>& args) {
  const std::string sub = args.empty() ? "help" : args[0];
  const std::vector<std::string> rest(args.begin() + (args.empty() ? 0 : 1),
                                      args.end());
  if (sub == "run") {
    bool bad = false;
    const RelayOptions options = Options(rest, &bad);
    if (bad) {
      return Complain("usage: airside relay run [--https <addr>] "
                      "[--http <addr>]",
                      kExitUsage);
    }
    return RunRelay(options);
  }
  if (sub == "token") {
    return Token(rest);
  }
  if (sub == "status") {
    return Status(rest);
  }
#if !defined(__APPLE__)
  if (sub == "install") {
    return Install(rest);
  }
  if (sub == "uninstall") {
    return Uninstall(rest);
  }
#else
  if (sub == "install" || sub == "uninstall") {
    return Complain("the relay installs on Linux (run it here with `airside "
                    "relay run`)");
  }
#endif
  if (sub == "help" || sub == "-h" || sub == "--help") {
    Out(kRelayHelp);
    return 0;
  }
  Err(std::string("usage:\n") + kRelayHelp);
  return kExitUsage;
}

}  // namespace airside::cli
