#include "airside/server/relay_link.h"

#include <array>
#include <utility>

#include "base/functional/bind.h"
#include "base/memory/ref_counted.h"
#include "base/strings/string_number_conversions.h"
#include "base/task/bind_post_task.h"
#include "base/task/sequenced_task_runner.h"
#include "airside/relay/client.h"
#include "airside/server/tls_dialer.h"

namespace airside::server {

namespace {

// A connection the tunnel's thread waits for.
struct Dialing : base::RefCountedThreadSafe<Dialing> {
  base::WaitableEvent done;
  base::ScopedFD fd;
  std::string error;

 private:
  friend class base::RefCountedThreadSafe<Dialing>;
  ~Dialing() = default;
};

}  // namespace

RelayLink::RelayLink(std::string address,
                     relay::Token token,
                     std::vector<std::string> hostnames,
                     StreamCallback on_stream,
                     StateCallback on_state)
    : stopping_(base::WaitableEvent::ResetPolicy::MANUAL),
      dialer_thread_("airside-relay-tls"),
      thread_("airside-relay-link") {
  relay::TunnelClient::TlsConnector tls;
  if (address.starts_with("wss://")) {
    dialer_thread_.StartWithOptions(
        base::Thread::Options(base::MessagePumpType::IO, 0));
    dialer_ = base::SequenceBound<TlsDialer>(dialer_thread_.task_runner());
    // `this` outlives the tunnel's thread (the destructor stops it first).
    tls = [this](const std::string& host, const std::string& port,
                 std::string* error) { return ConnectTls(host, port, error); };
  }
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
      },
      std::move(tls));
  thread_.Start();
  // It runs (blocking in poll()) until the destructor stops it.
  thread_.task_runner()->PostTask(
      FROM_HERE, base::BindOnce(&relay::TunnelClient::Run,
                                base::Unretained(client_.get())));
}

RelayLink::~RelayLink() {
  stopping_.Signal();
  client_->Stop();
  thread_.Stop();
  client_.reset();
  // Its connections close with it, on its thread.
  dialer_.Reset();
  dialer_thread_.Stop();
}

int RelayLink::ConnectTls(const std::string& host,
                          const std::string& port,
                          std::string* error) {
  int number = 0;
  if (!base::StringToInt(port, &number) || number <= 0 || number > 65535) {
    *error = "bad port " + port;
    return -1;
  }
  auto dialing = base::MakeRefCounted<Dialing>();
  dialer_.AsyncCall(&TlsDialer::Dial)
      .WithArgs(host, number,
                base::BindOnce(
                    [](scoped_refptr<Dialing> dialing, base::ScopedFD fd,
                       std::string error) {
                      dialing->fd = std::move(fd);
                      dialing->error = std::move(error);
                      dialing->done.Signal();
                    },
                    dialing));
  // The dialer answers within 20 s; the link going ends the wait sooner.
  // (The tunnel's thread blocks anyway: in poll().)
  std::array<base::WaitableEvent*, 2> events = {&dialing->done, &stopping_};
  if (base::WaitableEvent::WaitMany(events) != 0) {
    *error = "stopped";
    return -1;
  }
  if (!dialing->fd.is_valid()) {
    *error = "the relay: " + dialing->error;
    return -1;
  }
  return dialing->fd.release();
}

}  // namespace airside::server
