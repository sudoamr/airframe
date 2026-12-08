#include "tewaza/server/service.h"

#include <optional>
#include <utility>

#include "base/functional/bind.h"
#include "base/json/json_reader.h"
#include "base/logging.h"
#include "tewaza/server/clients.h"
#include "tewaza/server/downloads.h"
#include "tewaza/server/open_url.h"
#include "tewaza/server/router.h"
#include "tewaza/server/server.h"
#include "tewaza/server/sessions.h"
#include "tewaza/server/tabs.h"

namespace tewaza::server {

Service::Service(tewaza_app_t* app,
                 const base::FilePath& home,
                 std::string safe_storage_password) {
  auto emit =
      base::BindRepeating(&Service::Broadcast, base::Unretained(this));
  clients_ = std::make_unique<Clients>(
      emit, base::BindRepeating(&Service::SendTo, base::Unretained(this)));
  sessions_ = std::make_unique<Sessions>(
      app, home, std::move(safe_storage_password), emit);
  tabs_ = std::make_unique<Tabs>(app, sessions_.get(), clients_.get(), emit);
  sessions_->SetTabHost(tabs_.get());
  downloads_ = std::make_unique<Downloads>(home, sessions_.get(), tabs_.get(),
                                           clients_.get(), emit);
  sessions_->SetOnSessionClosed(base::BindRepeating(
      &Downloads::OnSessionClosed, base::Unretained(downloads_.get())));
  router_ = std::make_unique<Router>(app, sessions_.get(), tabs_.get(),
                                     clients_.get(), downloads_.get(), emit);
  server_ = std::make_unique<Server>(router_.get(), home);
}

Service::~Service() {
  // The socket (and its streams) first, then the tabs, then the sessions
  // (which save). The lib's tabs and profiles close with the app, after.
  server_.reset();
  router_.reset();
  downloads_.reset();
  tabs_.reset();
  sessions_.reset();
  clients_.reset();
}

void Service::OnLibEvent(tewaza_profile_t* profile,
                         tewaza_tab_t* tab,
                         const char* json) {
  std::optional<base::DictValue> event =
      base::JSONReader::ReadDict(json ? json : "", base::JSON_PARSE_RFC);
  if (!event) {
    return;
  }
  const std::string* type = event->FindString("type");
  if (type && type->starts_with("download.")) {
    downloads_->OnLibEvent(profile, tab, *event);
  } else if (tab) {
    tabs_->OnLibEvent(tab, *event);
  } else {
    sessions_->OnLibEvent(profile, *event);
  }
}

bool Service::OpenExternal(tewaza_tab_t* tab, const char* url) {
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
            LOG(WARNING) << "tewaza: " << client << " didn't open a link: "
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
  sessions_->WillQuit();
}

void Service::Broadcast(base::DictValue event) {
  if (server_) {
    server_->Broadcast(event);
  }
}

void Service::SendTo(int connection, base::DictValue event) {
  if (server_) {
    server_->Send(connection, event);
  }
}

}  // namespace tewaza::server
