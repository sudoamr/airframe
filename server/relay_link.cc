#include "airside/server/relay_link.h"

#include <utility>

#include "base/functional/bind.h"
#include "base/task/bind_post_task.h"
#include "base/task/sequenced_task_runner.h"
#include "airside/relay/client.h"

namespace airside::server {

RelayLink::RelayLink(std::string address,
                     relay::Token token,
                     std::vector<std::string> hostnames,
                     StreamCallback on_stream,
                     StateCallback on_state)
    : thread_("airside-relay-link") {
  // Called on the link's thread: the state goes back to ours.
  auto state = base::BindPostTaskToCurrentDefault(std::move(on_state));
  client_ = std::make_unique<relay::TunnelClient>(
      std::move(address), std::move(token), std::move(hostnames),
      [on_stream](int fd, uint8_t kind, const std::string& info) {
        on_stream.Run(base::ScopedFD(fd), kind == relay::kHttps, info);
      },
      [state](relay::TunnelClient::State s, const std::string& message) {
        State mapped = State::kConnecting;
        switch (s) {
          case relay::TunnelClient::State::kConnecting:
            mapped = State::kConnecting;
            break;
          case relay::TunnelClient::State::kConnected:
            mapped = State::kConnected;
            break;
          case relay::TunnelClient::State::kRetrying:
            mapped = State::kRetrying;
            break;
          case relay::TunnelClient::State::kRefused:
            mapped = State::kRefused;
            break;
        }
        state.Run(mapped, message);
      });
  thread_.Start();
  // It runs (blocking in poll()) until the destructor stops it.
  thread_.task_runner()->PostTask(
      FROM_HERE, base::BindOnce(&relay::TunnelClient::Run,
                                base::Unretained(client_.get())));
}

RelayLink::~RelayLink() {
  client_->Stop();
  thread_.Stop();
  client_.reset();
}

}  // namespace airside::server
