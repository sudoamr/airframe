#ifndef TEWAZA_SERVER_SERVICE_H_
#define TEWAZA_SERVER_SERVICE_H_

#include <memory>
#include <string>

#include "base/files/file_path.h"
#include "base/values.h"
#include "tewaza/public/tewaza.h"

namespace tewaza::server {

class Clients;
class Router;
class Server;
class Sessions;
class TabWindowBridge;
class Tabs;

// The tewaza server on the lib (docs/architecture.md): its sessions and
// profiles, its tabs, and the socket API on <home>/server.sock. Made at
// runtime.ready, on the loop's thread; it follows the lib's events, and
// saves and goes at runtime.will_quit (main.cc).
class Service {
 public:
  // `safe_storage_password` is the one the lib was given (main.cc).
  Service(tewaza_app_t* app,
          const base::FilePath& home,
          std::string safe_storage_password);
  Service(const Service&) = delete;
  Service& operator=(const Service&) = delete;
  ~Service();

  // runtime.event.
  void OnLibEvent(tewaza_profile_t* profile,
                  tewaza_tab_t* tab,
                  const char* json);
  // runtime.open_external: a page opens `url` in another app. It goes to
  // the person's machine: a client that can open_url, else this Mac
  // (docs/api.md, "Clients"). False if nothing will open it.
  bool OpenExternal(tewaza_tab_t* tab, const char* url);
  // runtime.will_quit: saves now.
  void WillQuit();

 private:
  void Broadcast(base::DictValue event);
  void SendTo(int connection, base::DictValue event);
  bool OpenUrl(const std::string& url, const std::string& tab_id);

  std::unique_ptr<TabWindowBridge> window_bridge_;  // TODO(step4)
  std::unique_ptr<Clients> clients_;
  std::unique_ptr<Sessions> sessions_;
  std::unique_ptr<Tabs> tabs_;
  std::unique_ptr<Router> router_;
  std::unique_ptr<Server> server_;
};

}  // namespace tewaza::server

#endif  // TEWAZA_SERVER_SERVICE_H_
