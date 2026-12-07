#include "tewaza/server/router.h"

#include <utility>

#include "tewaza/server/sessions.h"

namespace tewaza::server {

Router::Router(Sessions* sessions, RequestHandler* rest)
    : sessions_(sessions), rest_(rest) {}

Router::~Router() = default;

void Router::Call(const std::string& method,
                  const base::DictValue& params,
                  ResultCallback callback) {
  if (Sessions::Handles(method)) {
    sessions_->Call(method, params, std::move(callback));
    return;
  }
  rest_->Call(method, params, std::move(callback));
}

base::DictValue Router::State() {
  base::DictValue state = rest_->State();
  state.Set("sessions", sessions_->SessionList());
  state.Set("profiles", sessions_->ProfileList());
  return state;
}

void Router::Thumbnail(const std::string& tab_id,
                       int width,
                       ImageCallback callback) {
  rest_->Thumbnail(tab_id, width, std::move(callback));
}

std::optional<std::vector<uint8_t>> Router::Favicon(const std::string& tab_id) {
  return rest_->Favicon(tab_id);
}

std::unique_ptr<Stream> Router::OpenStream(const std::string& tab_id,
                                           SendCallback send,
                                           base::OnceClosure ended) {
  return rest_->OpenStream(tab_id, std::move(send), std::move(ended));
}

}  // namespace tewaza::server
