#ifndef AIRSIDE_SERVER_SERVICE_H_
#define AIRSIDE_SERVER_SERVICE_H_

#include <memory>
#include <string>

#include "base/files/file_path.h"
#include "base/memory/raw_ptr.h"
#include "base/timer/timer.h"
#include "base/values.h"
#include "airside/public/airframe.h"

namespace airside::server {

class Clients;
class Downloads;
class NetworkLog;
class Router;
class Profiles;
class Server;
class Shares;
class Tabs;

// The airside server on the lib (docs/architecture.md): its profiles and
// their tabs, and the socket API on <home>/server.sock. Made at
// runtime.ready, on the loop's thread; it follows the lib's events, and
// saves and goes at runtime.will_quit (main.cc).
class Service {
 public:
  // `safe_storage_password` is the one the lib was given (main.cc).
  Service(airframe_app_t* app,
          const base::FilePath& home,
          std::string safe_storage_password);
  Service(const Service&) = delete;
  Service& operator=(const Service&) = delete;
  ~Service();

  // runtime.event.
  void OnLibEvent(airframe_profile_t* profile,
                  airframe_tab_t* tab,
                  const char* json);
  // runtime.open_external: a page opens `url` in another app. It goes to
  // the person's machine: a client that can open_url, else this Mac
  // (docs/api.md, "Clients"). False if nothing will open it.
  bool OpenExternal(airframe_tab_t* tab, const char* url);
  // runtime.will_quit: saves now.
  void WillQuit();

 private:
  // server.restart: says so (server.restarting), then quits; the server
  // starts again once the lib is done (server_main.h).
  void Restart();
  // Started by Airside (AIRSIDE_APP_PID): the server stops when it goes,
  // as Quit Airside stops it.
  void CheckApp();
  void Broadcast(base::DictValue event);
  void SendTo(int connection, base::DictValue event);
  bool OpenUrl(const std::string& url, const std::string& tab_id);

  std::unique_ptr<Clients> clients_;
  std::unique_ptr<Profiles> profiles_;
  std::unique_ptr<Tabs> tabs_;
  std::unique_ptr<Downloads> downloads_;
  std::unique_ptr<NetworkLog> network_log_;
  std::unique_ptr<Shares> shares_;
  std::unique_ptr<Router> router_;
  std::unique_ptr<Server> server_;
  const raw_ptr<airframe_app_t> app_;
  int app_pid_ = 0;
  base::RepeatingTimer app_watch_;
};

}  // namespace airside::server

#endif  // AIRSIDE_SERVER_SERVICE_H_
