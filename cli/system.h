#ifndef AIRSIDE_CLI_SYSTEM_H_
#define AIRSIDE_CLI_SYSTEM_H_

// Files, processes and paths for the airside command, on POSIX alone (it
// must not link //base: cli/main.cc).

#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace airside::cli {

// The environment variable, or "" if unset.
std::string Env(const char* name);

// The person's home folder ($HOME).
std::string UserHome();

// The server's home: AIRSIDE_HOME, else ~/Library/Application Support/Airside
// (Mac) or ~/.config/airside (Linux), as the server works it out
// (server/server_main.cc).
std::string HomeDir();

// <home>/server.sock.
std::string SocketPath();

// This executable, symlinks resolved.
std::string ExePath();
// This executable as it was started (on a Mac, maybe a symlink to it).
std::string StartedExePath();
// The path that keeps running this program across updates: Airside installs
// the server as <dir>/Versions/<version>/Airside Server.app (Linux:
// <dir>/Versions/<version>/airside/airside), with <dir>/Versions/Current a
// symlink to the one in use; when this is that one, the path through
// Current. Otherwise ExePath().
std::string StableExePath();

std::string Dirname(std::string_view path);
std::string Basename(std::string_view path);
// "" if it can't be resolved.
std::string Realpath(const std::string& path);
// A symlink's target, or "" if it isn't one.
std::string ReadLink(const std::string& path);

bool Exists(const std::string& path);
bool IsSymlink(const std::string& path);
bool IsSocket(const std::string& path);
bool IsExecutable(const std::string& path);
bool MakeDirs(const std::string& path);
// The same, with the last folder only for this user (0700), as the server's
// home is: it holds the socket, profiles and secrets.
bool MakePrivateDirs(const std::string& path);
std::optional<std::string> ReadFile(const std::string& path);
// Through a temporary file and a rename.
bool WriteFile(const std::string& path, std::string_view contents);
// In place, so it works for /dev/stdout too.
bool OverwriteFile(const std::string& path, std::string_view contents);
bool RemoveFile(const std::string& path);
// Removes the files in `dir` whose names start with `prefix`.
void RemoveFilesStartingWith(const std::string& dir, std::string_view prefix);
long long FileSize(const std::string& path);  // -1 if it's not there

// Runs `argv` (argv[0] a path) and waits; its exit code, or -1 if it didn't
// start. `quiet`: its stdout and stderr go to /dev/null.
int Run(const std::vector<std::string>& argv, bool quiet = false);
// The same, with its stdout in `out`; `quiet`: its stderr to /dev/null.
int RunCapture(const std::vector<std::string>& argv,
               std::string* out,
               bool quiet = true);
// Starts `argv` without waiting; its pid, or -1.
int StartProcess(const std::vector<std::string>& argv);
// Waits for `pid`; its exit code (128 + the signal that killed it), or -1.
int WaitProcess(int pid);
// `name` in $PATH, or "" if it isn't there.
std::string FindInPath(std::string_view name);
// Replaces this process with `argv`; returns only if that failed.
void Exec(const std::vector<std::string>& argv);

// Writes to stdout / stderr (unbuffered).
void Out(std::string_view text);
void Err(std::string_view text);

bool IsTty(int fd);
void SleepMs(int ms);
bool ProcessAlive(int pid);
// How long `pid` has run, in seconds, or -1 if unknown.
long long ProcessAgeSeconds(int pid);
// The agent this command runs for: its process, the first above this one
// that isn't a shell (bash, zsh, env...), as "<name>:<pid>:<start>"; the
// server puts its tabs on one board. $AIRSIDE_SESSION if set; "" if none.
std::string AgentSession();

// "2h 13m", "45s".
std::string FormatDuration(long long seconds);

}  // namespace airside::cli

#endif  // AIRSIDE_CLI_SYSTEM_H_
