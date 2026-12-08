#ifndef AIRSIDE_SERVER_CLIENTS_H_
#define AIRSIDE_SERVER_CLIENTS_H_

#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "base/functional/callback.h"
#include "base/observer_list.h"
#include "base/observer_list_types.h"
#include "base/time/time.h"
#include "base/values.h"
#include "airside/server/request_handler.h"

namespace airside::server {

// Who's connected (docs/api.md, "Clients"), as Rex does it: every
// connection that holds /events open is a client. It says who it is and
// what it can do in /events' query (kind, name, version, host, can,
// label), and gets an id ("c_3") for as long as it stays connected. The
// server asks a client to do something for a person (open a link on their
// machine...) with a client.call_requested event sent to it alone, and the
// client answers with client.reply.
class Clients {
 public:
  using EmitCallback = base::RepeatingCallback<void(base::DictValue event)>;
  // Sends an event to one /events connection.
  using SendCallback =
      base::RepeatingCallback<void(int connection, base::DictValue event)>;

  class Observer : public base::CheckedObserver {
   public:
    // A client connected or went away.
    virtual void OnClientsChanged() = 0;
  };

  // What clients can do ("can"): the ones the server routes to.
  static constexpr char kShowTab[] = "show_tab";
  static constexpr char kOpenUrl[] = "open_url";

  Clients(EmitCallback emit, SendCallback send);
  Clients(const Clients&) = delete;
  Clients& operator=(const Clients&) = delete;
  // Calls still waiting end without an answer.
  ~Clients();

  // /events opened on `connection`, with `query` (what follows "?", maybe
  // empty): its id. client.connected goes to the others.
  std::string Connect(int connection, const std::string& query);
  // It closed: client.disconnected; its calls fail with client_unavailable.
  void Disconnect(int connection);
  // A viewer (/stream) that holds no /events of its own (`airside view`)
  // is a client while it's connected, as it says who it is in its hello:
  // its id. It can't be asked anything. Drop(id) when it goes.
  std::string ConnectViewer(const std::string& kind,
                            const std::string& name,
                            const std::string& version,
                            const std::string& host);
  // Client `id` went (Disconnect for a connection's).
  void Drop(const std::string& id);

  // client.list, client.inspect, client.set_label, client.reply.
  static bool Handles(const std::string& method);
  void Call(const std::string& method,
            const base::DictValue& params,
            ResultCallback callback);

  // [Client], in the order they connected.
  base::ListValue List() const;
  int count() const { return static_cast<int>(clients_.size()); }
  // Whether a connected client can do `what`.
  bool AnyCan(std::string_view what) const;
  // The client to ask for `what`: the latest to connect that can do it.
  std::optional<std::string> Pick(std::string_view what) const;
  // What people call client `id`: its label, else its name ("" if there's
  // no such client).
  std::string NameOf(const std::string& id) const;
  // Where a person is, for other people ("In use on …"): its label, else
  // its name on its host ("airside view on MacBookPro"); "" if there's no
  // such client.
  std::string LabelOf(const std::string& id) const;
  bool Has(const std::string& id) const;
  // A client given by its id or its label (the latest with it).
  std::optional<std::string> Resolve(const std::string& id_or_label) const;
  // Asks client `id` to do `action` (client.call_requested) and waits for
  // its client.reply, at most `timeout`. Errors: not_found (no such
  // client), client_unavailable (it went away first), timeout, or the
  // client's own.
  void Ask(const std::string& id,
           const std::string& action,
           base::DictValue args,
           base::TimeDelta timeout,
           ResultCallback callback);

  // Sends `event` about tab `tab_id` to the clients that asked for `topic`
  // ("network", "console") in /events' query: watch=network,console, and
  // tab=<id> for one tab's only.
  void SendToWatchers(const std::string& topic,
                      const std::string& tab_id,
                      const base::DictValue& event);

  void AddObserver(Observer* observer);
  void RemoveObserver(Observer* observer);

 private:
  struct Client;
  struct PendingCall;

  // Gives it an id; client.connected.
  std::string Add(std::unique_ptr<Client> client);
  Result SetLabel(const base::DictValue& params);
  Result Reply(const base::DictValue& params);
  void OnTimeout(const std::string& call_id);
  base::DictValue ClientJson(const Client& client) const;
  Client* Find(const std::string& id);

  const EmitCallback emit_;
  const SendCallback send_;
  std::vector<std::unique_ptr<Client>> clients_;  // in the order they came
  std::map<std::string, std::unique_ptr<PendingCall>> calls_;  // by call id
  int next_client_ = 1;
  int next_call_ = 1;
  base::ObserverList<Observer> observers_;
};

}  // namespace airside::server

#endif  // AIRSIDE_SERVER_CLIENTS_H_
