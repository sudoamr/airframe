#ifndef TEWAZA_SERVER_ROUTER_H_
#define TEWAZA_SERVER_ROUTER_H_

#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "base/memory/raw_ptr.h"
#include "tewaza/server/request_handler.h"

namespace tewaza::server {

class Sessions;

// Answers the server's requests: sessions and profiles here (sessions.h),
// everything else by `rest`. TODO(split): `rest` is the Engine (tabs,
// tools, shows, stats, /stream) through the legacy adapter until those
// move here too.
class Router : public RequestHandler {
 public:
  Router(Sessions* sessions, RequestHandler* rest);
  Router(const Router&) = delete;
  Router& operator=(const Router&) = delete;
  ~Router() override;

  // RequestHandler:
  void Call(const std::string& method,
            const base::DictValue& params,
            ResultCallback callback) override;
  base::DictValue State() override;
  void Thumbnail(const std::string& tab_id,
                 int width,
                 ImageCallback callback) override;
  std::optional<std::vector<uint8_t>> Favicon(
      const std::string& tab_id) override;
  std::unique_ptr<Stream> OpenStream(const std::string& tab_id,
                                     SendCallback send,
                                     base::OnceClosure ended) override;

 private:
  const raw_ptr<Sessions> sessions_;
  const raw_ptr<RequestHandler> rest_;
};

}  // namespace tewaza::server

#endif  // TEWAZA_SERVER_ROUTER_H_
