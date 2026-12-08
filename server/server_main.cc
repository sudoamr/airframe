#include "airside/server/server_main.h"

#include <memory>
#include <optional>
#include <string>
#include <tuple>
#include <utility>

#include "base/environment.h"
#include "base/files/file_path.h"
#include "base/files/file_util.h"
#include "build/build_config.h"
#include "airside/server/safe_storage.h"
#include "airside/server/service.h"

#if BUILDFLAG(IS_LINUX)
#include "base/nix/xdg_util.h"
#endif

namespace airside::server {

namespace {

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
  return code;
}
