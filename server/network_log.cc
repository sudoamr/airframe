#include "airside/server/network_log.h"

#include <utility>

#include "base/strings/string_util.h"
#include "airside/server/clients.h"

namespace airside::server {

namespace {

// Per tab: the last requests and console messages, and a WebSocket's last
// messages.
constexpr size_t kMaxRequests = 1000;
constexpr size_t kMaxConsole = 1000;
constexpr size_t kMaxSocketMessages = 200;

}  // namespace

NetworkLog::NetworkLog(Clients* clients, EmitCallback emit)
    : clients_(clients), emit_(std::move(emit)) {}

NetworkLog::~NetworkLog() = default;

// static
bool NetworkLog::Handles(const std::string& method) {
  return method == "network.log" || method == "console.log";
}

// static
bool NetworkLog::IsLogEvent(const std::string& type) {
  return type.starts_with("network.") || type == "console.message";
}

base::DictValue* NetworkLog::Find(TabLog& log, const std::string& id) {
  for (auto it = log.requests.rbegin(); it != log.requests.rend(); ++it) {
    if (const std::string* rid = it->FindString("id"); rid && *rid == id) {
      return &*it;
    }
  }
  return nullptr;
}

const base::DictValue* NetworkLog::Find(const TabLog& log,
                                        const std::string& id) const {
  for (auto it = log.requests.rbegin(); it != log.requests.rend(); ++it) {
    if (const std::string* rid = it->FindString("id"); rid && *rid == id) {
      return &*it;
    }
  }
  return nullptr;
}

void NetworkLog::OnLibEvent(const std::string& tab_id,
                            const base::DictValue& event) {
  if (tab_id.empty()) {
    return;
  }
  const std::string* type = event.FindString("type");
  if (!type) {
    return;
  }
  base::DictValue out = event.Clone();
  out.Set("tab", tab_id);
  if (*type == "console.message") {
    TabLog& log = tabs_[tab_id];
    base::DictValue message = event.Clone();
    message.Remove("type");
    log.console.push_back(std::move(message));
    if (log.console.size() > kMaxConsole) {
      log.console.pop_front();
    }
    clients_->SendToWatchers("console", tab_id, out);
    return;
  }
  TabLog& log = tabs_[tab_id];
  const std::string* id = event.FindString("id");
  if (*type == "network.request") {
    if (const base::DictValue* request = event.FindDict("request")) {
      base::DictValue record = request->Clone();
      record.Set("state", "pending");
      log.requests.push_back(std::move(record));
      if (log.requests.size() > kMaxRequests) {
        log.requests.pop_front();
      }
    }
  } else if (base::DictValue* record = id ? Find(log, *id) : nullptr) {
    if (*type == "network.sent") {
      if (const base::DictValue* headers = event.FindDict("headers")) {
        record->Set("sent_headers", headers->Clone());
      }
    } else if (*type == "network.redirect") {
      base::DictValue hop;
      if (const std::string* url = record->FindString("url")) {
        hop.Set("url", *url);
      }
      if (std::optional<int> status = event.FindInt("status")) {
        hop.Set("status", *status);
      }
      if (const base::DictValue* headers = event.FindDict("headers")) {
        hop.Set("headers", headers->Clone());
      }
      base::ListValue* redirects = record->EnsureList("redirects");
      redirects->Append(std::move(hop));
      if (const std::string* url = event.FindString("url")) {
        record->Set("url", *url);
      }
      record->Remove("sent_headers");
    } else if (*type == "network.response") {
      for (const auto [key, value] : event) {
        if (key == "type" || key == "id") {
          continue;
        }
        record->Set(key == "headers" ? "response_headers" : key, value.Clone());
      }
    } else if (*type == "network.done" || *type == "network.failed") {
      for (const auto [key, value] : event) {
        if (key == "type" || key == "id" ||
            (key == "error" && value.is_string() && value.GetString().empty())) {
          continue;
        }
        record->Set(key, value.Clone());
      }
      record->Set("state", *type == "network.done" ? "done" : "failed");
    } else if (*type == "network.paused") {
      record->Set("state", "paused");
      if (const std::string* stage = event.FindString("stage")) {
        record->Set("paused", *stage);
      }
    } else if (*type == "network.resumed") {
      if (const std::string* state = record->FindString("state");
          state && *state == "paused") {
        record->Set("state", "pending");
      }
      record->Remove("paused");
      if (const std::string* by = event.FindString("by")) {
        record->Set("resumed_by", *by);
      }
    } else if (*type == "network.ws") {
      base::DictValue message = event.Clone();
      message.Remove("type");
      message.Remove("id");
      base::ListValue* messages = record->EnsureList("messages");
      messages->Append(std::move(message));
      if (messages->size() > kMaxSocketMessages) {
        messages->erase(messages->begin());
      }
    }
  }
  if (*type == "network.paused" || *type == "network.resumed") {
    // Anyone may show it (a tab waiting on a breakpoint).
    emit_.Run(std::move(out));
    return;
  }
  clients_->SendToWatchers("network", tab_id, out);
}

void NetworkLog::Forget(const std::string& tab_id) {
  tabs_.erase(tab_id);
}

Result NetworkLog::Call(const std::string& method,
                        const base::DictValue& params) {
  const std::string* tab = params.FindString("tab");
  if (!tab) {
    return base::unexpected(Error{"bad_request", "tab is required"});
  }
  auto it = tabs_.find(*tab);
  base::ListValue list;
  if (it == tabs_.end()) {
    return base::Value(std::move(list));
  }
  const std::string* filter = params.FindString("filter");
  const std::string* type = params.FindString("type");
  const int limit = params.FindInt("limit").value_or(0);
  const std::string* id = params.FindString("id");
  const auto& items =
      method == "console.log" ? it->second.console : it->second.requests;
  for (const base::DictValue& item : items) {
    if (const std::string* item_id = item.FindString("id");
        id && (!item_id || *item_id != *id)) {
      continue;
    }
    if (filter && !filter->empty()) {
      const std::string* url = item.FindString("url");
      const std::string* text = item.FindString("text");
      if (!(url && url->find(*filter) != std::string::npos) &&
          !(text && text->find(*filter) != std::string::npos)) {
        continue;
      }
    }
    if (type && !type->empty()) {
      const std::string* t = item.FindString(method == "console.log" ? "level"
                                                                      : "type");
      if (!t || *t != *type) {
        continue;
      }
    }
    list.Append(item.Clone());
  }
  if (limit > 0 && list.size() > static_cast<size_t>(limit)) {
    list.erase(list.begin(), list.end() - limit);
  }
  return base::Value(std::move(list));
}

Result NetworkLog::PrepareFetch(const base::DictValue& params) const {
  base::DictValue out = params.Clone();
  const std::string* like = params.FindString("like");
  if (!like) {
    return base::Value(std::move(out));
  }
  const std::string* tab = params.FindString("tab");
  auto it = tab ? tabs_.find(*tab) : tabs_.end();
  const base::DictValue* record =
      it == tabs_.end() ? nullptr : Find(it->second, *like);
  if (!record) {
    return base::unexpected(
        Error{"not_found", "no request " + *like + " in this tab's log"});
  }
  if (!params.Find("method")) {
    if (const std::string* method = record->FindString("method")) {
      out.Set("method", *method);
    }
  }
  if (!params.Find("request_headers")) {
    const base::DictValue* headers = record->FindDict("sent_headers");
    if (!headers) {
      headers = record->FindDict("headers");
    }
    if (headers) {
      out.Set("request_headers", headers->Clone());
    }
  }
  return base::Value(std::move(out));
}

}  // namespace airside::server
