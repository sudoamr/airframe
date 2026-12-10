#ifndef AIRSIDE_SERVER_ROUTER_H_
#define AIRSIDE_SERVER_ROUTER_H_

#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "base/functional/callback.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/weak_ptr.h"
#include "base/timer/timer.h"
#include "base/values.h"
#include "airside/public/airframe.h"
#include "airside/server/request_handler.h"

namespace airside::server {

class Clients;
class Downloads;
class NetworkLog;
class Profiles;
class Shares;
class Tabs;

// Answers the server's requests: server.* here, profiles in Profiles
// (profiles.h), tabs, tools and shows in Tabs (tabs.h), downloads in
// Downloads (downloads.h), clients in Clients (clients.h). While a client
// holds /events open, it sends stats every 5 s and tab.thumb every 2 s
// (docs/api.md, "Rules").
class Router : public RequestHandler {
 public:
  using EmitCallback = base::RepeatingCallback<void(base::DictValue event)>;

  Router(airframe_app_t* app,
         Profiles* profiles,
         Tabs* tabs,
         Clients* clients,
         Downloads* downloads,
         NetworkLog* network_log,
         Shares* shares,
         EmitCallback emit);
  Router(const Router&) = delete;
  Router& operator=(const Router&) = delete;
  ~Router() override;

  // server.restart: what restarts the server (Service).
  void SetRestart(base::RepeatingClosure restart) {
    restart_ = std::move(restart);
  }

  // RequestHandler:
  void Call(const std::string& method,
            const base::DictValue& params,
            ResultCallback callback) override;
  base::DictValue OpenEvents(int connection,
                             const std::string& query) override;
  void CloseEvents(int connection) override;
  void TakeShot(const std::string& tab_id,
                const ShotOptions& options,
                ShotCallback callback) override;
  void Thumbnail(const std::string& tab_id,
                 int width,
                 ImageCallback callback) override;
  std::optional<std::vector<uint8_t>> Favicon(
      const std::string& tab_id) override;
  void PageShot(const std::string& node_id, ImageCallback callback) override;
  std::optional<DownloadFile> Download(const std::string& id) override;
  std::unique_ptr<Stream> OpenStream(const std::string& tab_id,
                                     SendCallback send,
                                     base::OnceClosure ended) override;
  ShareAccess OpenShare(const std::string& token,
                        const std::string& cookie,
                        bool page,
                        const std::string& peer) override;
  std::unique_ptr<Stream> OpenShareStream(const std::string& token,
                                          const std::string& cookie,
                                          const std::string& peer,
                                          SendCallback send,
                                          base::OnceClosure ended) override;

 private:
  // server.methods: every method, the lib's tools among them.
  base::Value Methods() const;
  base::DictValue Stats() const;
  base::DictValue Version() const;
  // The hello's state: everything.
  base::DictValue State() const;
  // The timers run while there are clients.
  void UpdateTimers();
  void EmitStats();

  const raw_ptr<airframe_app_t> app_;
  const raw_ptr<Profiles> profiles_;
  const raw_ptr<Tabs> tabs_;
  const raw_ptr<Clients> clients_;
  const raw_ptr<Downloads> downloads_;
  const raw_ptr<NetworkLog> network_log_;
  const raw_ptr<Shares> shares_;
  const EmitCallback emit_;
  base::RepeatingClosure restart_;
  base::RepeatingTimer stats_timer_;
  base::RepeatingTimer thumb_timer_;
  base::WeakPtrFactory<Router> weak_factory_{this};
};

}  // namespace airside::server

#endif  // AIRSIDE_SERVER_ROUTER_H_
