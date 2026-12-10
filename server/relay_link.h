#ifndef AIRSIDE_SERVER_RELAY_LINK_H_
#define AIRSIDE_SERVER_RELAY_LINK_H_

#include <memory>
#include <string>
#include <vector>

#include "base/files/scoped_file.h"
#include "base/functional/callback.h"
#include "base/synchronization/waitable_event.h"
#include "base/threading/sequence_bound.h"
#include "base/threading/thread.h"
#include "airside/relay/protocol.h"

namespace airside::relay {
class TunnelClient;
}

namespace airside::server {

class TlsDialer;

// The server's tunnel to the person's relay (docs/sharing.md): the relay
// protocol's client (relay/client.h), on a thread of its own, reconnecting
// by itself. Each browser connection the relay brings comes out as a
// socket. A wss:// relay (through Cloudflare) gets its TLS from a
// TlsDialer, on a thread of its own too.
class RelayLink {
 public:
  enum class State { kConnecting, kConnected, kRetrying, kRefused };
  // On the thread that made the link.
  using StateCallback =
      base::RepeatingCallback<void(State state, std::string message)>;
  // Any thread (bind it to a task runner): a browser's connection, HTTPS
  // (else plain HTTP), from `peer`.
  using StreamCallback = base::RepeatingCallback<
      void(base::ScopedFD fd, bool https, std::string peer)>;

  RelayLink(std::string address,
            relay::Token token,
            std::vector<std::string> hostnames,
            StreamCallback on_stream,
            StateCallback on_state);
  RelayLink(const RelayLink&) = delete;
  RelayLink& operator=(const RelayLink&) = delete;
  // Disconnects (and waits for its threads).
  ~RelayLink();

 private:
  // On the tunnel's thread: a TLS connection through the dialer, waiting
  // for it (or for the link to go).
  int ConnectTls(const std::string& host,
                 const std::string& port,
                 std::string* error);

  // Set when the link goes: a connection being made stops waiting.
  base::WaitableEvent stopping_;
  base::Thread dialer_thread_;
  base::SequenceBound<TlsDialer> dialer_;
  std::unique_ptr<relay::TunnelClient> client_;
  base::Thread thread_;
};

}  // namespace airside::server

#endif  // AIRSIDE_SERVER_RELAY_LINK_H_
