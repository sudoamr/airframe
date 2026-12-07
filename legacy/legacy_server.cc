#include "tewaza/legacy/legacy_server.h"

#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "base/files/file_path.h"
#include "base/functional/bind.h"
#include "base/task/sequenced_task_runner.h"
#include "base/task/thread_pool.h"
#include "base/time/time.h"
#include "base/values.h"
#include "tewaza/app/paths.h"
#include "tewaza/browser/app.h"
#include "tewaza/browser/browser_import.h"
#include "tewaza/browser/exit_location.h"
#include "tewaza/browser/exit_screen.h"
#include "tewaza/browser/install.h"
#include "tewaza/browser/profile_handle.h"
#include "tewaza/browser/tab.h"
#include "tewaza/browser/tab_handle.h"
#include "tewaza/server/legacy_bridge.h"
#include "tewaza/server/service.h"

namespace tewaza {

namespace {

// Exits to try for one whose device runs this machine's OS: about 1 in 25
// of a residential pool are Apple devices (measured on Apify's), so this
// finds one almost always.
constexpr int kExitAttempts = 120;

class LegacyServer;
LegacyServer* g_server = nullptr;

// Watches a tab's window for the server (LegacyBridge::WatchTabWindow).
class WindowWatch : public server::LegacyBridge::WindowWatch,
                    public Tab::Viewer {
 public:
  WindowWatch(Tab* tab, base::RepeatingClosure changed)
      : tab_(tab->GetWeakPtr()),
        changed_(std::move(changed)),
        open_(tab->window_open()) {
    tab->AddViewer(this);
  }
  ~WindowWatch() override {
    if (tab_) {
      tab_->RemoveViewer(this);
    }
  }

  // Tab::Viewer:
  void OnTabChanged() override {
    if (!tab_ || tab_->window_open() == open_) {
      return;
    }
    open_ = tab_->window_open();
    // Not from inside the window's own call.
    base::SequencedTaskRunner::GetCurrentDefault()->PostTask(FROM_HERE,
                                                             changed_);
  }

 private:
  base::WeakPtr<Tab> tab_;
  base::RepeatingClosure changed_;
  bool open_;
};

// TODO(split): the server (//tewaza/server, server::Service) and what it
// still asks of old code inside the lib (server::LegacyBridge): install
// generation, exit lookup and browser import (task 12), and the lib's tab
// window (until Desktop's viewer shows tabs).
class LegacyServer : public App::LegacyServer, public server::LegacyBridge {
 public:
  LegacyServer(tewaza_app_t* app, const base::FilePath& home)
      : service_(std::make_unique<server::Service>(app, home, this)) {
    g_server = this;
  }

  ~LegacyServer() override {
    g_server = nullptr;
    service_.reset();
  }

  server::Service* service() { return service_.get(); }

  // server::LegacyBridge, the tab window:
  void SetTabWindowOpen(tewaza_tab_t* handle, bool open) override {
    if (Tab* tab = TabOf(handle)) {
      open ? tab->OpenWindow() : tab->CloseWindow();
    }
  }

  bool TabWindowOpen(tewaza_tab_t* handle) override {
    Tab* tab = TabOf(handle);
    return tab && tab->window_open();
  }

  std::unique_ptr<server::LegacyBridge::WindowWatch> WatchTabWindow(
      tewaza_tab_t* handle,
      base::RepeatingClosure changed) override {
    Tab* tab = TabOf(handle);
    if (!tab) {
      return nullptr;
    }
    return std::make_unique<tewaza::WindowWatch>(tab, std::move(changed));
  }

  void SetTabActivity(tewaza_tab_t* handle, const std::string& text) override {
    if (Tab* tab = TabOf(handle)) {
      tab->SetActivity(text);
    }
  }

  void SetTabRequest(tewaza_tab_t* handle,
                     const std::string& message,
                     base::OnceClosure done) override {
    Tab* tab = TabOf(handle);
    if (!tab) {
      return;
    }
    if (message.empty()) {
      tab->ClearRequest();
      return;
    }
    tab->SetRequest(
        message,
        base::BindOnce(
            [](base::OnceClosure done) {
              // Not from inside the window's own call.
              base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
                  FROM_HERE, std::move(done));
            },
            std::move(done)));
  }

  // server::LegacyBridge, installs, exits, import:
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
  static Tab* TabOf(tewaza_tab_t* handle) {
    return handle ? TabHandle::From(handle)->tab() : nullptr;
  }

  std::unique_ptr<server::Service> service_;
};

void OnReady(void* userdata, tewaza_app_t* app) {
  App::From(app)->SetLegacyServer(
      std::make_unique<LegacyServer>(app, GetHomeDir()));
}

void OnWillQuit(void* userdata, tewaza_app_t* app) {
  if (g_server) {
    g_server->service()->WillQuit();
  }
}

void OnEvent(void* userdata,
             tewaza_app_t* app,
             tewaza_profile_t* profile,
             tewaza_tab_t* tab,
             const char* json) {
  if (g_server) {
    g_server->service()->OnLibEvent(profile, tab, json);
  }
}

}  // namespace

}  // namespace tewaza

void tewaza_legacy_server_runtime(tewaza_runtime_t* runtime) {
  runtime->ready = tewaza::OnReady;
  runtime->will_quit = tewaza::OnWillQuit;
  runtime->event = tewaza::OnEvent;
}
