#ifndef AIRSIDE_SERVER_NETWORK_LOG_H_
#define AIRSIDE_SERVER_NETWORK_LOG_H_

#include <deque>
#include <map>
#include <string>

#include "base/functional/callback.h"
#include "base/memory/raw_ptr.h"
#include "base/values.h"
#include "airside/server/request_handler.h"

namespace airside::server {

class Clients;

// Each tab's network log and console (docs/api.md, "Network"), from the
// lib's network.* and console.message events: ring buffers the server
// keeps per tab (network.log, console.log), and the events themselves for
// the clients that watch them (/events?watch=network,console). A held
// request's network.paused and network.resumed go to every client. The
// log goes with its tab.
class NetworkLog {
 public:
  using EmitCallback = base::RepeatingCallback<void(base::DictValue event)>;

  NetworkLog(Clients* clients, EmitCallback emit);
  NetworkLog(const NetworkLog&) = delete;
  NetworkLog& operator=(const NetworkLog&) = delete;
  ~NetworkLog();

  // network.log, console.log.
  static bool Handles(const std::string& method);
  Result Call(const std::string& method, const base::DictValue& params);

  // Whether it's one of the lib's events kept here.
  static bool IsLogEvent(const std::string& type);
  void OnLibEvent(const std::string& tab_id, const base::DictValue& event);
  // The tab closed.
  void Forget(const std::string& tab_id);

  // network.fetch with `like`: the logged request's method and headers
  // (the lib adds its body). not_found if the tab has no such request.
  Result PrepareFetch(const base::DictValue& params) const;

 private:
  struct TabLog {
    std::deque<base::DictValue> requests;
    std::deque<base::DictValue> console;
  };

  base::DictValue* Find(TabLog& log, const std::string& id);
  const base::DictValue* Find(const TabLog& log, const std::string& id) const;

  const raw_ptr<Clients> clients_;
  const EmitCallback emit_;
  std::map<std::string, TabLog> tabs_;  // by tab id
};

}  // namespace airside::server

#endif  // AIRSIDE_SERVER_NETWORK_LOG_H_
