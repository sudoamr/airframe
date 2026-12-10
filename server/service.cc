#include "airside/server/service.h"

#include <errno.h>
#include <signal.h>

#include <optional>
#include <utility>

#include "base/environment.h"
#include "base/functional/bind.h"
#include "base/json/json_reader.h"
#include "base/logging.h"
#include "base/strings/string_number_conversions.h"
#include "base/time/time.h"
#include "airside/server/clients.h"
#include "airside/server/downloads.h"
#include "airside/server/network_log.h"
#include "airside/server/open_url.h"
#include "airside/server/router.h"
#include "airside/server/profiles.h"
#include "airside/server/server.h"
#include "airside/server/server_main.h"
#include "airside/server/shares.h"
#include "airside/server/tabs.h"

namespace airside::server {

Service::Service(airframe_app_t* app,
                 const base::FilePath& home,
                 std::string safe_storage_password)
    : app_(app) {
  auto emit =
      base::BindRepeating(&Service::Broadcast, base::Unretained(this));
  clients_ = std::make_unique<Clients>(
      emit, base::BindRepeating(&Service::SendTo, base::Unretained(this)));
  profiles_ = std::make_unique<Profiles>(
      app, home, std::move(safe_storage_password), emit);
  tabs_ = std::make_unique<Tabs>(app, profiles_.get(), clients_.get(), emit);
  profiles_->SetTabHost(tabs_.get());
  downloads_ = std::make_unique<Downloads>(home, profiles_.get(), tabs_.get(),
                                           clients_.get(), emit);
  profiles_->SetOnProfileGone(base::BindRepeating(
      [](Downloads* downloads, Boards* boards, const std::string& id) {
        downloads->OnProfileGone(id);
        boards->ProfileGone(id);
      },
      base::Unretained(downloads_.get()), base::Unretained(tabs_->boards())));
  network_log_ = std::make_unique<NetworkLog>(clients_.get(), emit);
  shares_ = std::make_unique<Shares>(home, tabs_.get(), clients_.get(), emit);
  router_ = std::make_unique<Router>(app, profiles_.get(), tabs_.get(),
                                     clients_.get(), downloads_.get(),
                                     network_log_.get(), shares_.get(), emit);
  // Saved tabs come back before the socket opens: the first hello has
  // them.
  tabs_->Restore();
  server_ = std::make_unique<Server>(router_.get(), home);
  shares_->SetServer(server_.get());
  router_->SetRestart(
      base::BindRepeating(&Service::Restart, base::Unretained(this)));
  std::unique_ptr<base::Environment> env = base::Environment::Create();
  if (std::optional<std::string> pid = env->GetVar("AIRSIDE_APP_PID")) {
    base::StringToInt(*pid, &app_pid_);
  }
  if (app_pid_ > 0) {
    app_watch_.Start(FROM_HERE, base::Seconds(1),
                     base::BindRepeating(&Service::CheckApp,
                                         base::Unretained(this)));
  }
}

void Service::Restart() {
  if (!server_) {
    return;
  }
  Broadcast(base::DictValue().Set("type", "server.restarting"));
  server_->SetRestarting();
  RequestRestart();
  // After the reply and the event have gone out.
  airframe_app_post(
      app_, 100,
      [](void* app) { airframe_app_quit(static_cast<airframe_app_t*>(app)); },
      app_.get());
}

void Service::CheckApp() {
  if (kill(app_pid_, 0) == 0 || errno != ESRCH) {
    return;
  }
  LOG(WARNING) << "airside: Airside (pid " << app_pid_
               << ") is gone; the server stops with it";
  app_watch_.Stop();
  airframe_app_quit(app_);
}

Service::~Service() {
  // Share links end first (their browsers hear why), then the socket (and
  // its streams), then the tabs, then the profiles (which save). The lib's
  // tabs and profiles close with the app, after.
  shares_->Shutdown();
  server_.reset();
  router_.reset();
  shares_.reset();
  downloads_.reset();
  network_log_.reset();
  tabs_.reset();
  profiles_.reset();
  clients_.reset();
}

void Service::OnLibEvent(airframe_profile_t* profile,
                         airframe_tab_t* tab,
                         const char* json) {
  std::optional<base::DictValue> event =
      base::JSONReader::ReadDict(json ? json : "", base::JSON_PARSE_RFC);
  if (!event) {
    return;
  }
  const std::string* type = event->FindString("type");
  if (type && tab && NetworkLog::IsLogEvent(*type)) {
    network_log_->OnLibEvent(tabs_->TabId(tab), *event);
  } else if (type && type->starts_with("download.")) {
    downloads_->OnLibEvent(profile, tab, *event);
  } else if (tab) {
    tabs_->OnLibEvent(tab, *event);
  } else {
    profiles_->OnLibEvent(profile, *event);
  }
}

bool Service::OpenExternal(airframe_tab_t* tab, const char* url) {
  return OpenUrl(url ? url : "", tabs_->TabId(tab));
}

bool Service::OpenUrl(const std::string& url, const std::string& tab_id) {
  std::optional<std::string> client = clients_->Pick(Clients::kOpenUrl);
  if (!client) {
    // No one to hand it to: this machine opens it (a Mac), or no one does.
    return OpenUrlHere(url);
  }
  base::DictValue args;
  args.Set("url", url);
  if (!tab_id.empty()) {
    args.Set("tab_id", tab_id);
  }
  // Unretained: the callback is the call's, which clients_ owns.
  clients_->Ask(
      *client, Clients::kOpenUrl, std::move(args), base::Seconds(10),
      base::BindOnce(
          [](Service* self, std::string url, std::string tab_id,
             std::string client, Result result) {
            if (result.has_value()) {
              return;
            }
            LOG(WARNING) << "airside: " << client << " didn't open a link: "
                         << result.error().code << ": "
                         << result.error().message;
            // It went away before it answered: the next one, or here.
            if (result.error().code == "client_unavailable") {
              self->OpenUrl(url, tab_id);
            }
          },
          base::Unretained(this), url, tab_id, *client));
  return true;
}

void Service::WillQuit() {
  tabs_->WillQuit();
  profiles_->WillQuit();
}

void Service::Broadcast(base::DictValue event) {
  // A tab's log goes with it.
  if (const std::string* type = event.FindString("type");
      type && *type == "tab.closed" && network_log_) {
    if (const std::string* id = event.FindString("id")) {
      network_log_->Forget(*id);
    }
  }
  if (server_) {
    server_->Broadcast(event);
  }
  // A tab that closed or a show that ended ends its links.
  if (shares_) {
    shares_->OnEvent(event);
  }
}

void Service::SendTo(int connection, base::DictValue event) {
  if (server_) {
    server_->Send(connection, event);
  }
}

}  // namespace airside::server
