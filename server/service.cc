#include "tewaza/server/service.h"

#include <optional>
#include <utility>

#include "base/functional/bind.h"
#include "base/json/json_reader.h"
#include "tewaza/server/router.h"
#include "tewaza/server/server.h"
#include "tewaza/server/sessions.h"
#include "tewaza/server/tab_window_bridge.h"
#include "tewaza/server/tabs.h"

namespace tewaza::server {

Service::Service(tewaza_app_t* app,
                 const base::FilePath& home,
                 std::string safe_storage_password)
    : window_bridge_(NewTabWindowBridge()) {
  auto emit =
      base::BindRepeating(&Service::Broadcast, base::Unretained(this));
  sessions_ = std::make_unique<Sessions>(
      app, home, std::move(safe_storage_password), emit);
  tabs_ =
      std::make_unique<Tabs>(app, sessions_.get(), window_bridge_.get(), emit);
  sessions_->SetTabHost(tabs_.get());
  router_ =
      std::make_unique<Router>(app, sessions_.get(), tabs_.get(), emit);
  server_ = std::make_unique<Server>(router_.get(), home);
}

Service::~Service() {
  // The socket (and its streams) first, then the tabs, then the sessions
  // (which save). The lib's tabs and profiles close with the app, after.
  server_.reset();
  router_.reset();
  tabs_.reset();
  sessions_.reset();
  window_bridge_.reset();
}

void Service::OnLibEvent(tewaza_profile_t* profile,
                         tewaza_tab_t* tab,
                         const char* json) {
  std::optional<base::DictValue> event =
      base::JSONReader::ReadDict(json ? json : "", base::JSON_PARSE_RFC);
  if (!event) {
    return;
  }
  if (tab) {
    tabs_->OnLibEvent(tab, *event);
  } else {
    sessions_->OnLibEvent(profile, *event);
  }
}

void Service::WillQuit() {
  sessions_->WillQuit();
}

void Service::Broadcast(base::DictValue event) {
  if (server_) {
    server_->Broadcast(event);
  }
}

}  // namespace tewaza::server
