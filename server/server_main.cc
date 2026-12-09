#include "airside/server/server_main.h"

#include <memory>
#include <optional>
#include <string>
#include <tuple>
#include <utility>

#include "base/environment.h"
#include "base/files/file_path.h"
#include "base/files/file_util.h"
#include "base/logging.h"
#include "build/build_config.h"
#include "airside/server/safe_storage.h"
#include "airside/server/service.h"

#if BUILDFLAG(IS_LINUX)
#include "base/nix/xdg_util.h"
#endif

#include <spawn.h>
#include <unistd.h>

extern char** environ;

namespace airside::server {

namespace {

bool g_restart = false;

#if BUILDFLAG(IS_MAC)
// `exe` through Versions/Current when it is a version there
// (<home>/Server/Versions/<v>/Airside Server.app/Contents/MacOS/airside):
// a restart runs the installed version, which Airside moves Current to
// when it's updated.
std::string ThroughCurrent(const std::string& exe) {
  std::string path = exe;
  const size_t versions = path.rfind("/Versions/");
  if (versions == std::string::npos) {
    return exe;
  }
  const size_t start = versions + 10;
  const size_t end = path.find('/', start);
  if (end == std::string::npos) {
    return exe;
  }
  path.replace(start, end - start, "Current");
  return access(path.c_str(), X_OK) == 0 ? path : exe;
}
#endif

// After server.restart: the server again, once this one has quit.
void Relaunch(int argc, const char** argv) {
#if BUILDFLAG(IS_MAC)
  // `airside server start --after=<pid>` (this binary, through Current):
  // it waits for this process to go, then starts the server as `server
  // start` does, through LaunchServices (its own app for macOS's
  // permissions), with this one's AIRSIDE_* environment.
  const std::string exe = ThroughCurrent(argv[0]);
  const std::string after = "--after=" + std::to_string(getpid());
  const char* args[] = {exe.c_str(), "server", "start", after.c_str(),
                        nullptr};
  posix_spawnattr_t attr;
  posix_spawnattr_init(&attr);
  // Its own session, and none of this process's files but stdio.
  posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETSID |
                                      POSIX_SPAWN_CLOEXEC_DEFAULT);
  posix_spawn_file_actions_t files;
  posix_spawn_file_actions_init(&files);
  for (int fd = 0; fd <= 2; ++fd) {
    posix_spawn_file_actions_addinherit_np(&files, fd);
  }
  pid_t pid = 0;
  // SAFETY: a NULL-terminated argv, as posix_spawn takes.
  if (posix_spawn(&pid, exe.c_str(), &files, &attr,
                  const_cast<char* const*>(args), environ) != 0) {
    LOG(ERROR) << "airside: can't start the server again";
  }
  posix_spawn_file_actions_destroy(&files);
  posix_spawnattr_destroy(&attr);
#else
  // The same program again in this process (systemd keeps its unit).
  execv("/proc/self/exe", const_cast<char* const*>(argv));
  LOG(ERROR) << "airside: can't start the server again";
#endif
}

// What the runtime's callbacks share, for as long as airframe_main runs.
struct Main {
  base::FilePath home;
  std::string safe_storage_password;
  std::unique_ptr<Service> service;
};

// AIRSIDE_HOME, else ~/Library/Application Support/Airside (Mac) or
// ~/.config/airside (Linux): where the lib would put it by itself.
base::FilePath ServerHome() {
  std::unique_ptr<base::Environment> env = base::Environment::Create();
  if (std::optional<std::string> home = env->GetVar("AIRSIDE_HOME");
      home && !home->empty()) {
    return base::FilePath(*home);
  }
#if BUILDFLAG(IS_MAC)
  return base::GetHomeDir()
      .Append("Library")
      .Append("Application Support")
      .Append("Airside");
#else
  return base::nix::GetXDGDirectory(env.get(), base::nix::kXdgConfigHomeEnvVar,
                                    base::nix::kDotConfigDir)
      .Append("airside");
#endif
}

void OnReady(void* userdata, airframe_app_t* app) {
  Main* main = static_cast<Main*>(userdata);
  main->service = std::make_unique<Service>(app, main->home,
                                            main->safe_storage_password);
}

void OnWillQuit(void* userdata, airframe_app_t* app) {
  // Saved, then gone while the loop still runs: its socket and streams
  // close before the lib's tabs and profiles do.
  Main* main = static_cast<Main*>(userdata);
  if (main->service) {
    main->service->WillQuit();
    main->service.reset();
  }
}

void OnEvent(void* userdata,
             airframe_app_t* app,
             airframe_profile_t* profile,
             airframe_tab_t* tab,
             const char* json) {
  Main* main = static_cast<Main*>(userdata);
  if (main->service) {
    main->service->OnLibEvent(profile, tab, json);
  }
}

bool OnOpenExternal(void* userdata, airframe_tab_t* tab, const char* url) {
  Main* main = static_cast<Main*>(userdata);
  return main->service && main->service->OpenExternal(tab, url);
}

}  // namespace

void RequestRestart() {
  g_restart = true;
}

}  // namespace airside::server

int airside_server_main(int argc, const char** argv) {
  using airside::server::Main;
  Main main;
  main.home = airside::server::ServerHome();
  // Before the lib starts (it encrypts cookies with it from the first
  // profile on): a small file read, before any thread exists. Nothing here
  // may read a base::Feature: ContentMain makes the FeatureList, and a
  // feature read before that crashes the server when ContentMain starts.
  main.safe_storage_password = airside::server::SafeStoragePassword(main.home);
  const std::string home = main.home.value();
  airframe_config_t config = {};
  config.home = home.c_str();
  config.safe_storage_password = main.safe_storage_password.c_str();
  airframe_runtime_t runtime = {};
  runtime.userdata = &main;
  runtime.ready = airside::server::OnReady;
  runtime.will_quit = airside::server::OnWillQuit;
  runtime.event = airside::server::OnEvent;
  runtime.open_external = airside::server::OnOpenExternal;
  const int code = airframe_main(argc, argv, &config, &runtime);
  // Gone at will_quit; if the loop ended without it, the app it was on is
  // gone too: never touch it.
  std::ignore = main.service.release();
  if (airside::server::g_restart) {
    airside::server::Relaunch(argc, argv);
  }
  return code;
}
