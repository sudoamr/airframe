#include "airside/server/clients.h"

#include <algorithm>
#include <utility>

#include "base/containers/adapters.h"
#include "base/functional/bind.h"
#include "base/strings/string_number_conversions.h"
#include "base/strings/string_split.h"
#include "base/timer/timer.h"
#include "net/base/url_util.h"
#include "url/gurl.h"

namespace airside::server {

namespace {

// What a client may tell about itself is kept short.
constexpr size_t kMaxText = 256;
constexpr size_t kMaxCan = 32;

std::string Short(std::string_view text) {
  return std::string(text.substr(0, kMaxText));
}

}  // namespace

struct Clients::Client {
  std::string id;
  // Its /events connection; -1 for a viewer that is a client of its own.
  int connection = -1;
  std::string kind;
  std::string name;
  std::string version;
  std::string host;
  std::vector<std::string> can;
  std::optional<std::string> label;
  double connected = 0;
  // What else it wants (watch=network,console), and of which tab only.
  std::vector<std::string> watch;
  std::string tab;
};

struct Clients::PendingCall {
  std::string client_id;
  ResultCallback callback;
  base::OneShotTimer timer;
};

Clients::Clients(EmitCallback emit, SendCallback send)
    : emit_(std::move(emit)), send_(std::move(send)) {}

Clients::~Clients() = default;

std::string Clients::Connect(int connection, const std::string& query) {
  auto client = std::make_unique<Client>();
  client->connection = connection;
  const GURL url("http://localhost/events?" + query);
  for (net::QueryIterator it(url); !it.IsAtEnd(); it.Advance()) {
    const std::string_view key = it.GetKey();
    const std::string value = Short(it.GetUnescapedValue());
    if (key == "kind") {
      client->kind = value;
    } else if (key == "name") {
      client->name = value;
    } else if (key == "version") {
      client->version = value;
    } else if (key == "host") {
      client->host = value;
    } else if (key == "label") {
      if (!value.empty()) {
        client->label = value;
      }
    } else if (key == "watch") {
      client->watch = base::SplitString(value, ",", base::TRIM_WHITESPACE,
                                        base::SPLIT_WANT_NONEMPTY);
    } else if (key == "tab") {
      client->tab = value;
    } else if (key == "can") {
      // can=show_tab,open_url (or can= given more than once).
      for (std::string& what :
           base::SplitString(value, ",", base::TRIM_WHITESPACE,
                             base::SPLIT_WANT_NONEMPTY)) {
        if (client->can.size() < kMaxCan &&
            !std::ranges::contains(client->can, what)) {
          client->can.push_back(std::move(what));
        }
      }
    }
  }
  return Add(std::move(client));
}

std::string Clients::ConnectViewer(const std::string& kind,
                                   const std::string& name,
                                   const std::string& version,
                                   const std::string& host) {
  auto client = std::make_unique<Client>();
  client->kind = Short(kind);
  client->name = Short(name);
  client->version = Short(version);
  client->host = Short(host);
  return Add(std::move(client));
}

std::string Clients::Add(std::unique_ptr<Client> client) {
  client->id = "c_" + base::NumberToString(next_client_++);
  client->connected = base::Time::Now().InSecondsFSinceUnixEpoch();
  const std::string id = client->id;
  base::DictValue json = ClientJson(*client);
  clients_.push_back(std::move(client));
  emit_.Run(base::DictValue()
                .Set("type", "client.connected")
                .Set("client", std::move(json)));
  for (Observer& observer : observers_) {
    observer.OnClientsChanged();
  }
  return id;
}

void Clients::Disconnect(int connection) {
  auto it = std::ranges::find_if(clients_, [&](const auto& client) {
    return client->connection == connection && client->connection >= 0;
  });
  if (it != clients_.end()) {
    Drop((*it)->id);
  }
}

void Clients::Drop(const std::string& client_id) {
  const std::string id = client_id;  // it may be the client's own, erased next
  auto it = std::ranges::find_if(
      clients_, [&](const auto& client) { return client->id == id; });
  if (it == clients_.end()) {
    return;
  }
  clients_.erase(it);
  emit_.Run(
      base::DictValue().Set("type", "client.disconnected").Set("id", id));
  // Gone from the list first, so a caller that asks someone else instead
  // won't pick it again.
  std::vector<ResultCallback> failed;
  for (auto call = calls_.begin(); call != calls_.end();) {
    if (call->second->client_id == id) {
      failed.push_back(std::move(call->second->callback));
      call = calls_.erase(call);
    } else {
      ++call;
    }
  }
  for (Observer& observer : observers_) {
    observer.OnClientsChanged();
  }
  for (ResultCallback& callback : failed) {
    std::move(callback).Run(base::unexpected(
        Error{"client_unavailable", "the client " + id + " disconnected"}));
  }
}

void Clients::SendToWatchers(const std::string& topic,
                             const std::string& tab_id,
                             const base::DictValue& event) {
  for (const auto& client : clients_) {
    if (std::ranges::contains(client->watch, topic) &&
        (client->tab.empty() || client->tab == tab_id)) {
      send_.Run(client->connection, event.Clone());
    }
  }
}

bool Clients::Handles(const std::string& method) {
  return method.starts_with("client.");
}

void Clients::Call(const std::string& method,
                   const base::DictValue& params,
                   ResultCallback callback) {
  Result result =
      base::unexpected(Error{"unsupported", "unknown method " + method});
  if (method == "client.list") {
    result = base::Value(List());
  } else if (method == "client.inspect") {
    const std::string* id = params.FindString("id");
    Client* client = id ? Find(*id) : nullptr;
    result = client ? Result(base::Value(ClientJson(*client)))
                    : base::unexpected(NotFound("client"));
  } else if (method == "client.set_label") {
    result = SetLabel(params);
  } else if (method == "client.reply") {
    result = Reply(params);
  }
  std::move(callback).Run(std::move(result));
}

base::ListValue Clients::List() const {
  base::ListValue list;
  for (const auto& client : clients_) {
    list.Append(ClientJson(*client));
  }
  return list;
}

bool Clients::AnyCan(std::string_view what) const {
  return Pick(what).has_value();
}

std::optional<std::string> Clients::Pick(std::string_view what) const {
  for (const auto& client : base::Reversed(clients_)) {
    if (std::ranges::contains(client->can, what)) {
      return client->id;
    }
  }
  return std::nullopt;
}

void Clients::Ask(const std::string& id,
                  const std::string& action,
                  base::DictValue args,
                  base::TimeDelta timeout,
                  ResultCallback callback) {
  Client* client = Find(id);
  if (!client) {
    std::move(callback).Run(base::unexpected(NotFound("client")));
    return;
  }
  const std::string call_id = "call_" + base::NumberToString(next_call_++);
  auto call = std::make_unique<PendingCall>();
  call->client_id = id;
  call->callback = std::move(callback);
  // Unretained: the timer is the call's, which this owns.
  call->timer.Start(FROM_HERE, timeout,
                    base::BindOnce(&Clients::OnTimeout, base::Unretained(this),
                                   call_id));
  calls_.emplace(call_id, std::move(call));
  send_.Run(client->connection, base::DictValue()
                                    .Set("type", "client.call_requested")
                                    .Set("call_id", call_id)
                                    .Set("action", action)
                                    .Set("args", std::move(args)));
}

void Clients::AddObserver(Observer* observer) {
  observers_.AddObserver(observer);
}

void Clients::RemoveObserver(Observer* observer) {
  observers_.RemoveObserver(observer);
}

Result Clients::SetLabel(const base::DictValue& params) {
  const std::string* id = params.FindString("id");
  Client* client = id ? Find(*id) : nullptr;
  if (!client) {
    return base::unexpected(NotFound("client"));
  }
  const base::Value* label = params.Find("label");
  if (label && !label->is_string() && !label->is_none()) {
    return base::unexpected(BadRequest("label: a string or null"));
  }
  // "" or null removes it.
  if (label && label->is_string() && !label->GetString().empty()) {
    client->label = Short(label->GetString());
  } else {
    client->label.reset();
  }
  base::DictValue json = ClientJson(*client);
  emit_.Run(base::DictValue()
                .Set("type", "client.updated")
                .Set("client", json.Clone()));
  for (Observer& observer : observers_) {
    observer.OnClientsChanged();  // what people call it (Tab.owner)
  }
  return base::Value(std::move(json));
}

Result Clients::Reply(const base::DictValue& params) {
  const std::string* call_id = params.FindString("call_id");
  if (!call_id) {
    return base::unexpected(BadRequest("call_id is required"));
  }
  const base::Value* result = params.Find("result");
  const base::DictValue* error = params.FindDict("error");
  if ((result != nullptr) == (error != nullptr)) {
    return base::unexpected(BadRequest("give one of result and error"));
  }
  auto it = calls_.find(*call_id);
  if (it == calls_.end()) {
    return base::unexpected(NotFound("call"));
  }
  ResultCallback callback = std::move(it->second->callback);
  calls_.erase(it);
  if (error) {
    const std::string* code = error->FindString("code");
    const std::string* message = error->FindString("message");
    std::move(callback).Run(base::unexpected(
        Error{code && !code->empty() ? *code : "internal",
              message ? Short(*message) : std::string()}));
  } else {
    std::move(callback).Run(result->Clone());
  }
  return base::Value(base::DictValue());
}

void Clients::OnTimeout(const std::string& call_id) {
  auto it = calls_.find(call_id);
  if (it == calls_.end()) {
    return;
  }
  ResultCallback callback = std::move(it->second->callback);
  const std::string client_id = it->second->client_id;
  calls_.erase(it);
  std::move(callback).Run(base::unexpected(
      Error{"timeout", "the client " + client_id + " didn't answer"}));
}

base::DictValue Clients::ClientJson(const Client& client) const {
  base::ListValue can;
  for (const std::string& what : client.can) {
    can.Append(what);
  }
  base::DictValue d;
  d.Set("id", client.id);
  d.Set("kind", client.kind);
  d.Set("name", client.name);
  d.Set("version", client.version);
  d.Set("host", client.host);
  d.Set("can", std::move(can));
  if (client.label) {
    d.Set("label", *client.label);
  } else {
    d.Set("label", base::Value());
  }
  d.Set("connected", client.connected);
  return d;
}

std::string Clients::NameOf(const std::string& id) const {
  for (const auto& client : clients_) {
    if (client->id == id) {
      return client->label.value_or(client->name);
    }
  }
  return std::string();
}

std::string Clients::LabelOf(const std::string& id) const {
  for (const auto& client : clients_) {
    if (client->id != id) {
      continue;
    }
    if (client->label) {
      return *client->label;
    }
    const std::string name = client->name.empty() ? id : client->name;
    return client->host.empty() ? name : name + " on " + client->host;
  }
  return std::string();
}

bool Clients::Has(const std::string& id) const {
  return std::ranges::any_of(
      clients_, [&](const auto& client) { return client->id == id; });
}

std::optional<std::string> Clients::Resolve(const std::string& id_or_label) const {
  if (Has(id_or_label)) {
    return id_or_label;
  }
  // The latest to connect with that label.
  for (const auto& client : base::Reversed(clients_)) {
    if (client->label == id_or_label) {
      return client->id;
    }
  }
  return std::nullopt;
}

Clients::Client* Clients::Find(const std::string& id) {
  auto it = std::ranges::find_if(
      clients_, [&](const auto& client) { return client->id == id; });
  return it == clients_.end() ? nullptr : it->get();
}

}  // namespace airside::server
