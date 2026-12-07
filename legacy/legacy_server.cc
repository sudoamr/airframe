#include "tewaza/legacy/legacy_server.h"

#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "base/files/file_path.h"
#include "base/functional/bind.h"
#include "base/json/json_reader.h"
#include "base/task/thread_pool.h"
#include "base/time/time.h"
#include "base/values.h"
#include "tewaza/app/paths.h"
#include "tewaza/browser/app.h"
#include "tewaza/browser/browser_import.h"
#include "tewaza/browser/engine.h"
#include "tewaza/browser/exit_location.h"
#include "tewaza/browser/exit_screen.h"
#include "tewaza/browser/install.h"
#include "tewaza/browser/profile_handle.h"
#include "tewaza/browser/tab.h"
#include "tewaza/browser/tab_stream.h"
#include "tewaza/server/legacy_bridge.h"
#include "tewaza/server/request_handler.h"
#include "tewaza/server/router.h"
#include "tewaza/server/server.h"
#include "tewaza/server/sessions.h"

namespace tewaza {

namespace {

// Exits to try for one whose device runs this machine's OS: about 1 in 25
// of a residential pool are Apple devices (measured on Apify's), so this
// finds one almost always.
constexpr int kExitAttempts = 120;

// TODO(split): /stream on today's TabStream (an Engine tab).
class EngineStream : public server::Stream {
 public:
  explicit EngineStream(std::unique_ptr<TabStream> stream)
      : stream_(std::move(stream)) {}

  void OnMessage(const std::string& message) override {
    stream_->OnMessage(message);
  }

 private:
  std::unique_ptr<TabStream> stream_;
};

class EngineServer;
EngineServer* g_server = nullptr;

// TODO(split): the server (//tewaza/server) with its sessions and profiles,
// and today's Engine for everything else: tabs, tools, shows, stats and
// /stream. This joins them: the Engine's tabs get their sessions' profiles
// here, and the server's sessions reach the Engine's tabs, the lib's
// install generation, exit lookup and browser import through
// server::LegacyBridge. Goes with the Engine.
class EngineServer : public App::LegacyServer,
                     public server::RequestHandler,
                     public server::LegacyBridge,
                     public Engine::Observer,
                     public Engine::Sessions {
 public:
  EngineServer(tewaza_app_t* app, const base::FilePath& home)
      : sessions_(std::make_unique<server::Sessions>(
            app,
            home,
            this,
            base::BindRepeating(&EngineServer::Broadcast,
                                base::Unretained(this)))),
        engine_(std::make_unique<Engine>(this)),
        router_(std::make_unique<server::Router>(sessions_.get(), this)),
        server_(std::make_unique<server::Server>(router_.get(), home)) {
    engine_->AddObserver(this);
    g_server = this;
  }

  ~EngineServer() override {
    g_server = nullptr;
    engine_->RemoveObserver(this);
    // The server (and its streams), then the Engine's tabs, then the
    // sessions (which save). Profiles close with the app, after.
    server_.reset();
    router_.reset();
    engine_.reset();
    sessions_.reset();
  }

  void WillQuit() { sessions_->WillQuit(); }

  void OnLibEvent(tewaza_profile_t* profile, const char* json) {
    std::optional<base::DictValue> event =
        base::JSONReader::ReadDict(json ? json : "", base::JSON_PARSE_RFC);
    if (event) {
      sessions_->OnLibEvent(profile, *event);
    }
  }

  // server::RequestHandler (what the router doesn't answer itself):
  void Call(const std::string& method,
            const base::DictValue& params,
            server::ResultCallback callback) override {
    engine_->Call(method, params,
                  base::BindOnce(
                      [](server::ResultCallback callback, Engine::Result result) {
                        if (result.has_value()) {
                          std::move(callback).Run(std::move(result).value());
                        } else {
                          std::move(callback).Run(base::unexpected(server::Error{
                              result.error().code, result.error().message}));
                        }
                      },
                      std::move(callback)));
  }

  base::DictValue State() override { return engine_->State(); }

  void Thumbnail(const std::string& tab_id,
                 int width,
                 server::ImageCallback callback) override {
    engine_->CaptureThumbnail(tab_id, width, std::move(callback));
  }

  std::optional<std::vector<uint8_t>> Favicon(
      const std::string& tab_id) override {
    return engine_->Favicon(tab_id);
  }

  std::unique_ptr<server::Stream> OpenStream(const std::string& tab_id,
                                             SendCallback send,
                                             base::OnceClosure ended) override {
    Tab* tab = engine_->GetTab(tab_id);
    if (!tab) {
      return nullptr;
    }
    return std::make_unique<EngineStream>(std::make_unique<TabStream>(
        engine_.get(), tab, std::move(send), std::move(ended)));
  }

  // Engine::Observer:
  void OnEvent(const base::DictValue& event) override {
    Broadcast(event.Clone());
  }

  // Engine::Sessions:
  bool HasSession(const std::string& id) override {
    return sessions_->HasSession(id);
  }
  std::vector<std::string> SessionIds() override {
    return sessions_->SessionIds();
  }
  Profile* ProfileForNewTab(const std::string& session_id,
                            std::string* error) override {
    tewaza_profile_t* handle = sessions_->ProfileForNewTab(session_id, error);
    Profile* profile =
        handle ? ProfileHandle::From(handle)->profile() : nullptr;
    if (handle && !profile) {
      *error = "the session's profile is closing";
    }
    return profile;
  }
  std::string NewId(const std::string& prefix) override {
    return sessions_->NewId(prefix);
  }
  void OnTabsChanged(const std::string& session_id) override {
    sessions_->OnTabsChanged(session_id);
  }
  void OnActive(const std::string& session_id) override {
    sessions_->OnActive(session_id);
  }

  // server::LegacyBridge:
  std::vector<std::string> TabIds(const std::string& session_id) override {
    return engine_ ? engine_->TabIds(session_id) : std::vector<std::string>();
  }
  void CloseSessionTabs(const std::string& session_id) override {
    engine_->CloseSessionTabs(session_id);
  }
  void CloseProfileTabs(tewaza_profile_t* handle) override {
    if (Profile* profile = ProfileHandle::From(handle)->profile()) {
      engine_->CloseProfileTabs(profile);
    }
  }

  std::optional<base::DictValue> NewInstall(const base::DictValue* given,
                                            std::string* error) override {
    Install install = tewaza::NewInstall(std::string(), std::string());
    if (given) {
      std::optional<Install> parsed = Install::FromDict(*given, error);
      if (!parsed) {
        return std::nullopt;
      }
      install.Override(*parsed, *given);
    }
    return install.ToDict();
  }

  void LocateExit(
      tewaza_profile_t* handle,
      base::OnceCallback<void(std::optional<base::DictValue>)> done) override {
    Profile* profile = ProfileHandle::From(handle)->profile();
    if (!profile) {
      std::move(done).Run(std::nullopt);
      return;
    }
    LookUpExitLocation(
        profile,
        base::BindOnce(
            [](base::OnceCallback<void(std::optional<base::DictValue>)> done,
               std::optional<ExitLocation> exit) {
              if (!exit) {
                std::move(done).Run(std::nullopt);
                return;
              }
              // Whether sites see the same OS in its connections as in
              // the browser (fingerprinting services flag os_mismatch
              // otherwise).
              std::move(done).Run(
                  base::DictValue()
                      .Set("ip", exit->ip)
                      .Set("country", exit->country)
                      .Set("timezone", exit->timezone)
                      .Set("os", exit->os)
                      .Set("os_matches", ExitOsMatchesBrowser(exit->os)));
            },
            std::move(done)));
  }

  void ScreenExits(
      const std::string& proxy_template,
      base::OnceCallback<void(std::optional<std::string>)> done) override {
    FindExitMatchingOs(proxy_template, kExitAttempts, std::move(done));
  }

  std::string FillSessionToken(const std::string& proxy_template) override {
    return tewaza::FillSessionToken(proxy_template);
  }

  void ListBrowsers(base::OnceCallback<void(base::Value)> done) override {
    base::ThreadPool::PostTaskAndReplyWithResult(
        FROM_HERE, {base::MayBlock(), base::TaskPriority::USER_VISIBLE},
        base::BindOnce([] { return BrowsersJson(FindBrowsers()); }),
        std::move(done));
  }

  std::optional<std::string> BrowserName(const std::string& id) override {
    const KnownBrowser* known = FindKnownBrowser(id);
    return known ? std::optional<std::string>(known->name) : std::nullopt;
  }

  void ImportBrowserProfile(const std::string& browser,
                            const std::string& browser_profile,
                            const base::FilePath& dest,
                            ImportCallback done) override {
    base::ThreadPool::PostTaskAndReplyWithResult(
        FROM_HERE, {base::MayBlock(), base::TaskPriority::USER_VISIBLE},
        base::BindOnce(&tewaza::ImportBrowserProfile, browser, browser_profile,
                       dest, GetHomeDir()),
        base::BindOnce(
            [](std::string browser, std::string browser_profile,
               ImportCallback done,
               base::expected<ImportResult, std::string> result) {
              if (!result.has_value()) {
                std::move(done).Run(base::unexpected(result.error()));
                return;
              }
              // The browser it came from ran on this Mac, as itself: sites
              // know that account with this machine's hardware, the
              // browser's languages and window, the Mac's appearance.
              Install install;
              install.languages = result->install.accept_languages;
              install.window = result->install.window;
              install.appearance = HostAppearance();
              const KnownBrowser* known = FindKnownBrowser(browser);
              base::DictValue from = base::DictValue()
                  .Set("browser", browser)
                  .Set("browser_name", known ? known->name : browser)
                  .Set("profile", browser_profile)
                  .Set("cookies", result->cookies)
                  .Set("browser_was_running", result->browser_was_running)
                  .Set("stores_skipped", result->stores_skipped)
                  .Set("at",
                       base::Time::Now().InMillisecondsFSinceUnixEpoch());
              std::move(done).Run(base::DictValue()
                                      .Set("install", install.ToDict())
                                      .Set("imported_from", std::move(from)));
            },
            browser, browser_profile, std::move(done)));
  }

 private:
  void Broadcast(base::DictValue event) {
    if (server_) {
      server_->Broadcast(event);
    }
  }

  std::unique_ptr<server::Sessions> sessions_;
  std::unique_ptr<Engine> engine_;
  std::unique_ptr<server::Router> router_;
  std::unique_ptr<server::Server> server_;
};

void OnReady(void* userdata, tewaza_app_t* app) {
  App::From(app)->SetLegacyServer(
      std::make_unique<EngineServer>(app, GetHomeDir()));
}

void OnWillQuit(void* userdata, tewaza_app_t* app) {
  if (g_server) {
    g_server->WillQuit();
  }
}

void OnEvent(void* userdata,
             tewaza_app_t* app,
             tewaza_profile_t* profile,
             tewaza_tab_t* tab,
             const char* json) {
  if (g_server) {
    g_server->OnLibEvent(profile, json);
  }
}

}  // namespace

}  // namespace tewaza

void tewaza_legacy_server_runtime(tewaza_runtime_t* runtime) {
  runtime->ready = tewaza::OnReady;
  runtime->will_quit = tewaza::OnWillQuit;
  runtime->event = tewaza::OnEvent;
}
