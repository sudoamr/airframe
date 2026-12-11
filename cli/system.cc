#include "airside/cli/system.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pwd.h>
#include <signal.h>
#include <spawn.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <iterator>
#include <memory>
#include <span>
#include <string_view>
#include <vector>

#if defined(__APPLE__)
#include <crt_externs.h>
#include <mach-o/dyld.h>
#include <sys/sysctl.h>
#endif

namespace airside::cli {

namespace {

char** Environment() {
#if defined(__APPLE__)
  return *_NSGetEnviron();
#else
  return environ;
#endif
}

// argv for exec/spawn: pointers into `args`, then NULL.
std::vector<char*> Argv(const std::vector<std::string>& args) {
  std::vector<char*> argv;
  for (const std::string& arg : args) {
    argv.push_back(const_cast<char*>(arg.c_str()));
  }
  argv.push_back(nullptr);
  return argv;
}

bool WriteAll(int fd, std::string_view text) {
  while (!text.empty()) {
    const ssize_t n = write(fd, text.data(), text.size());
    if (n < 0 && errno == EINTR) {
      continue;
    }
    if (n <= 0) {
      return false;
    }
    text.remove_prefix(static_cast<size_t>(n));
  }
  return true;
}

struct FreeDeleter {
  void operator()(char* p) const { free(p); }
};

// `out_fd` >= 0: its stdout goes there. `quiet`: its stderr (and its
// stdout, without `out_fd`) go to /dev/null.
int Spawn(const std::vector<std::string>& args, int out_fd, bool quiet) {
  posix_spawn_file_actions_t actions;
  posix_spawn_file_actions_init(&actions);
  if (out_fd >= 0) {
    posix_spawn_file_actions_adddup2(&actions, out_fd, STDOUT_FILENO);
  } else if (quiet) {
    posix_spawn_file_actions_addopen(&actions, STDOUT_FILENO, "/dev/null",
                                     O_WRONLY, 0);
  }
  if (quiet) {
    posix_spawn_file_actions_addopen(&actions, STDERR_FILENO, "/dev/null",
                                     O_WRONLY, 0);
  }
  std::vector<char*> argv = Argv(args);
  pid_t pid = 0;
  const int error = posix_spawn(&pid, argv[0], &actions, nullptr, argv.data(),
                                Environment());
  posix_spawn_file_actions_destroy(&actions);
  return error == 0 ? pid : -1;
}

}  // namespace

int WaitProcess(int pid) {
  int status = 0;
  while (waitpid(pid, &status, 0) < 0) {
    if (errno != EINTR) {
      return -1;
    }
  }
  return WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
}

std::string Env(const char* name) {
  const char* value = getenv(name);
  return value ? std::string(value) : std::string();
}

std::string UserHome() {
  std::string home = Env("HOME");
  if (home.empty()) {
    if (const passwd* pw = getpwuid(getuid()); pw && pw->pw_dir) {
      home = pw->pw_dir;
    }
  }
  return home;
}

std::string HomeDir() {
  if (std::string home = Env("AIRSIDE_HOME"); !home.empty()) {
    return home;
  }
#if defined(__APPLE__)
  return UserHome() + "/Library/Application Support/Airside";
#else
  std::string config = Env("XDG_CONFIG_HOME");
  if (config.empty() || config[0] != '/') {
    config = UserHome() + "/.config";
  }
  return config + "/airside";
#endif
}

std::string SocketPath() {
  return HomeDir() + "/server.sock";
}

std::string StartedExePath() {
#if defined(__APPLE__)
  uint32_t size = 0;
  _NSGetExecutablePath(nullptr, &size);
  std::vector<char> buffer(size + 1, '\0');
  if (_NSGetExecutablePath(buffer.data(), &size) != 0) {
    return std::string();
  }
  return std::string(buffer.data());
#else
  return ReadLink("/proc/self/exe");
#endif
}

std::string ExePath() {
  const std::string started = StartedExePath();
  const std::string real = Realpath(started);
  return real.empty() ? started : real;
}

std::string StableExePath() {
  const std::string exe = ExePath();
#if defined(__APPLE__)
  // <dir>/Versions/<version>/<App>.app/Contents/MacOS/airside
  const std::string version = Dirname(Dirname(Dirname(Dirname(exe))));
#else
  // <dir>/Versions/<version>/airside/airside (install/install.sh)
  const std::string version = Dirname(Dirname(exe));
#endif
  const std::string versions = Dirname(version);
  if (Basename(versions) != "Versions" || Basename(version) == "Current") {
    return exe;
  }
  const std::string current = versions + "/Current";
  if (Realpath(current) != Realpath(version)) {
    return exe;
  }
  return current + exe.substr(version.size());
}

std::string Dirname(std::string_view path) {
  const size_t slash = path.rfind('/');
  if (slash == std::string_view::npos) {
    return ".";
  }
  return slash == 0 ? "/" : std::string(path.substr(0, slash));
}

std::string Basename(std::string_view path) {
  const size_t slash = path.rfind('/');
  return std::string(slash == std::string_view::npos ? path
                                                     : path.substr(slash + 1));
}

std::string Realpath(const std::string& path) {
  std::unique_ptr<char, FreeDeleter> real(realpath(path.c_str(), nullptr));
  return real ? std::string(real.get()) : std::string();
}

std::string ReadLink(const std::string& path) {
  std::array<char, 4096> buffer;
  const ssize_t n = readlink(path.c_str(), buffer.data(), buffer.size());
  if (n <= 0 || static_cast<size_t>(n) >= buffer.size()) {
    return std::string();
  }
  return std::string(buffer.data(), static_cast<size_t>(n));
}

bool Exists(const std::string& path) {
  struct stat st;
  return lstat(path.c_str(), &st) == 0;
}

bool IsSymlink(const std::string& path) {
  struct stat st;
  return lstat(path.c_str(), &st) == 0 && S_ISLNK(st.st_mode);
}

bool IsSocket(const std::string& path) {
  struct stat st;
  return stat(path.c_str(), &st) == 0 && S_ISSOCK(st.st_mode);
}

bool IsExecutable(const std::string& path) {
  struct stat st;
  return stat(path.c_str(), &st) == 0 && S_ISREG(st.st_mode) &&
         access(path.c_str(), X_OK) == 0;
}

bool MakeDirs(const std::string& path) {
  if (path.empty() || path == "/") {
    return true;
  }
  struct stat st;
  if (stat(path.c_str(), &st) == 0) {
    return S_ISDIR(st.st_mode);
  }
  if (!MakeDirs(Dirname(path))) {
    return false;
  }
  return mkdir(path.c_str(), 0755) == 0 || errno == EEXIST;
}

bool MakePrivateDirs(const std::string& path) {
  struct stat st;
  if (stat(path.c_str(), &st) == 0) {
    return S_ISDIR(st.st_mode);
  }
  return MakeDirs(Dirname(path)) &&
         (mkdir(path.c_str(), 0700) == 0 || errno == EEXIST);
}

std::optional<std::string> ReadFile(const std::string& path) {
  const int fd = open(path.c_str(), O_RDONLY | O_CLOEXEC);
  if (fd < 0) {
    return std::nullopt;
  }
  std::string contents;
  std::array<char, 65536> buffer;
  while (true) {
    const ssize_t n = read(fd, buffer.data(), buffer.size());
    if (n < 0 && errno == EINTR) {
      continue;
    }
    if (n <= 0) {
      break;
    }
    contents.append(buffer.data(), static_cast<size_t>(n));
  }
  close(fd);
  return contents;
}

bool WriteFile(const std::string& path, std::string_view contents) {
  const std::string temp = path + ".tmp";
  const int fd =
      open(temp.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
  if (fd < 0) {
    return false;
  }
  bool ok = true;
  while (!contents.empty()) {
    const ssize_t n = write(fd, contents.data(), contents.size());
    if (n < 0 && errno == EINTR) {
      continue;
    }
    if (n <= 0) {
      ok = false;
      break;
    }
    contents.remove_prefix(static_cast<size_t>(n));
  }
  ok = close(fd) == 0 && ok;
  if (!ok || rename(temp.c_str(), path.c_str()) != 0) {
    unlink(temp.c_str());
    return false;
  }
  return true;
}

bool OverwriteFile(const std::string& path, std::string_view contents) {
  const int fd = open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC,
                      0644);
  if (fd < 0) {
    return false;
  }
  const bool ok = WriteAll(fd, contents);
  return close(fd) == 0 && ok;
}

bool RemoveFile(const std::string& path) {
  return unlink(path.c_str()) == 0 || errno == ENOENT;
}

void RemoveFilesStartingWith(const std::string& dir, std::string_view prefix) {
  DIR* folder = opendir(dir.c_str());
  if (!folder) {
    return;
  }
  std::vector<std::string> names;
  while (const dirent* entry = readdir(folder)) {
#pragma clang unsafe_buffer_usage begin
    std::string name(entry->d_name);
#pragma clang unsafe_buffer_usage end
    if (name.starts_with(prefix)) {
      names.push_back(std::move(name));
    }
  }
  closedir(folder);
  for (const std::string& name : names) {
    RemoveFile(dir + "/" + name);
  }
}

long long FileSize(const std::string& path) {
  struct stat st;
  return stat(path.c_str(), &st) == 0 ? static_cast<long long>(st.st_size)
                                      : -1;
}

int StartProcess(const std::vector<std::string>& argv) {
  return Spawn(argv, -1, /*quiet=*/false);
}

int Run(const std::vector<std::string>& argv, bool quiet) {
  const int pid = Spawn(argv, -1, quiet);
  return pid < 0 ? -1 : WaitProcess(pid);
}

int RunCapture(const std::vector<std::string>& argv,
               std::string* out,
               bool quiet) {
  std::array<int, 2> fds;
  if (pipe(fds.data()) != 0) {
    return -1;
  }
  const int pid = Spawn(argv, fds[1], quiet);
  close(fds[1]);
  std::array<char, 4096> buffer;
  while (true) {
    const ssize_t n = read(fds[0], buffer.data(), buffer.size());
    if (n < 0 && errno == EINTR) {
      continue;
    }
    if (n <= 0) {
      break;
    }
    out->append(buffer.data(), static_cast<size_t>(n));
  }
  close(fds[0]);
  return pid < 0 ? -1 : WaitProcess(pid);
}

std::string FindInPath(std::string_view name) {
  const std::string path = Env("PATH");
  size_t start = 0;
  while (start <= path.size()) {
    size_t end = path.find(':', start);
    if (end == std::string::npos) {
      end = path.size();
    }
    const std::string dir =
        end > start ? path.substr(start, end - start) : std::string(".");
    const std::string candidate = dir + "/" + std::string(name);
    if (IsExecutable(candidate)) {
      return candidate;
    }
    start = end + 1;
  }
  return std::string();
}

void Exec(const std::vector<std::string>& argv) {
  std::vector<char*> args = Argv(argv);
  execv(args[0], args.data());
}

void Out(std::string_view text) {
  WriteAll(STDOUT_FILENO, text);
}

void Err(std::string_view text) {
  WriteAll(STDERR_FILENO, text);
}

bool IsTty(int fd) {
  return isatty(fd) != 0;
}

void SleepMs(int ms) {
  poll(nullptr, 0, ms);
}

bool ProcessAlive(int pid) {
  return pid > 0 && (kill(pid, 0) == 0 || errno == EPERM);
}

long long ProcessAgeSeconds(int pid) {
#if defined(__APPLE__)
  std::array<int, 4> mib = {CTL_KERN, KERN_PROC, KERN_PROC_PID, pid};
  kinfo_proc info = {};
  size_t size = sizeof(info);
  if (sysctl(mib.data(), mib.size(), &info, &size, nullptr, 0) != 0 ||
      size == 0) {
    return -1;
  }
  timeval now;
  gettimeofday(&now, nullptr);
  return now.tv_sec - info.kp_proc.p_starttime.tv_sec;
#else
  // /proc/<pid>/stat's 22nd field: the start, in clock ticks after boot.
  std::optional<std::string> stat =
      ReadFile("/proc/" + std::to_string(pid) + "/stat");
  std::optional<std::string> uptime = ReadFile("/proc/uptime");
  if (!stat || !uptime) {
    return -1;
  }
  const size_t paren = stat->rfind(')');
  if (paren == std::string::npos) {
    return -1;
  }
  // Fields from the 3rd on follow ") ".
  size_t pos = paren + 2;
  for (int field = 3; field < 22; ++field) {
    pos = stat->find(' ', pos);
    if (pos == std::string::npos) {
      return -1;
    }
    ++pos;
  }
  const std::string start = stat->substr(pos, stat->find(' ', pos) - pos);
  const std::string up = uptime->substr(0, uptime->find('.'));
  long long start_ticks = 0;
  long long up_seconds = 0;
  std::from_chars(std::to_address(start.cbegin()),
                  std::to_address(start.cend()), start_ticks);
  std::from_chars(std::to_address(up.cbegin()), std::to_address(up.cend()),
                  up_seconds);
  const long hz = sysconf(_SC_CLK_TCK);
  return up_seconds - start_ticks / (hz > 0 ? hz : 100);
#endif
}

std::string AgentSession() {
  if (std::string given = Env("AIRSIDE_SESSION"); !given.empty()) {
    return given;
  }
  // What sits between an agent and this command.
  static constexpr std::string_view kBetween[] = {
      "sh",    "bash",    "zsh",  "dash", "fish",  "ksh",   "tcsh",
      "csh",   "env",     "sudo", "nohup", "xargs", "time",  "timeout",
      "script", "login", "airside"};
  int pid = getppid();
  for (int hops = 0; hops < 16 && pid > 1; ++hops) {
    std::string name;
    std::string start;
    int parent = 0;
#if defined(__APPLE__)
    std::array<int, 4> mib = {CTL_KERN, KERN_PROC, KERN_PROC_PID, pid};
    kinfo_proc info = {};
    size_t size = sizeof(info);
    if (sysctl(mib.data(), mib.size(), &info, &size, nullptr, 0) != 0 ||
        size == 0) {
      return std::string();
    }
    const std::span<const char> comm(info.kp_proc.p_comm);
    name.assign(comm.begin(), std::ranges::find(comm, '\0'));
    start = std::to_string(info.kp_proc.p_starttime.tv_sec) + "." +
            std::to_string(info.kp_proc.p_starttime.tv_usec);
    parent = info.kp_eproc.e_ppid;
#else
    // /proc/<pid>/stat: "<pid> (<name>) <state> <ppid> ...", the start is
    // its 22nd field.
    const std::optional<std::string> stat =
        ReadFile("/proc/" + std::to_string(pid) + "/stat");
    const size_t open = stat ? stat->find('(') : std::string::npos;
    const size_t close = stat ? stat->rfind(')') : std::string::npos;
    if (open == std::string::npos || close == std::string::npos ||
        close < open) {
      return std::string();
    }
    name = stat->substr(open + 1, close - open - 1);
    std::vector<std::string> fields;  // from the 3rd on
    size_t pos = close + 2;
    while (pos < stat->size() && fields.size() < 20) {
      const size_t end = std::min(stat->find(' ', pos), stat->size());
      fields.push_back(stat->substr(pos, end - pos));
      pos = end + 1;
    }
    if (fields.size() < 20) {
      return std::string();
    }
    std::from_chars(std::to_address(fields[1].cbegin()),
                    std::to_address(fields[1].cend()), parent);
    start = fields[19];
#endif
    if (name.starts_with('-')) {
      name.erase(0, 1);  // a login shell
    }
    if (std::ranges::find(kBetween, std::string_view(name)) ==
        std::end(kBetween)) {
      return name + ":" + std::to_string(pid) + ":" + start;
    }
    pid = parent;
  }
  return std::string();
}

std::string FormatDuration(long long seconds) {
  if (seconds < 0) {
    return "?";
  }
  const long long days = seconds / 86400;
  const long long hours = seconds % 86400 / 3600;
  const long long minutes = seconds % 3600 / 60;
  if (days > 0) {
    return std::to_string(days) + "d " + std::to_string(hours) + "h";
  }
  if (hours > 0) {
    return std::to_string(hours) + "h " + std::to_string(minutes) + "m";
  }
  if (minutes > 0) {
    return std::to_string(minutes) + "m " + std::to_string(seconds % 60) + "s";
  }
  return std::to_string(seconds) + "s";
}

}  // namespace airside::cli
