#ifndef AIRSIDE_RELAY_CLIENT_H_
#define AIRSIDE_RELAY_CLIENT_H_

#include <stdint.h>

#include <array>
#include <atomic>
#include <functional>
#include <string>
#include <vector>

#include "airside/relay/protocol.h"

namespace airside::relay {

// The Mac's end of the tunnel (protocol.h): connects to the relay, proves
// it has the token, says which hostnames it serves, and hands each stream
// the relay opens to `on_stream` as a socket. Reconnects when the tunnel
// drops, waiting longer each time (1 s, 2 s, 4 s... at most a minute).
// Run() blocks: give it a thread of its own.
class TunnelClient {
 public:
  enum class State {
    kConnecting,
    kConnected,
    kRetrying,  // `message` says why; it tries again
    kRefused,   // the relay said no (token, hostname): it tries again,
                // but rarely
  };
  // A stream: `fd` is a connected socket (the caller owns it); whatever is
  // written to it reaches the browser, and the browser's bytes come out
  // of it. `kind` is a StreamKind; `info` the browser's address.
  using StreamCallback =
      std::function<void(int fd, uint8_t kind, const std::string& info)>;
  using StateCallback =
      std::function<void(State state, const std::string& message)>;

  // `address`: host or host:port ([v6]:port); 443 if none.
  TunnelClient(std::string address,
               Token token,
               std::vector<std::string> hostnames,
               StreamCallback on_stream,
               StateCallback on_state);
  TunnelClient(const TunnelClient&) = delete;
  TunnelClient& operator=(const TunnelClient&) = delete;
  ~TunnelClient();

  // Until Stop().
  void Run();
  // From any thread: Run() returns soon.
  void Stop();

 private:
  // A connected socket, or -1 (`error` says why).
  int Connect(std::string* error);
  // The handshake; the frames' keys and what came after it, or false.
  bool Handshake(int fd,
                 Keys* keys,
                 std::string* rest,
                 std::string* error,
                 bool* refused);
  // Reads a line, waiting at most until `deadline` (NowMs()).
  bool ReadLine(int fd,
                std::string& buffer,
                int64_t deadline,
                std::string* line);
  // Sleeps `ms`, or less if stopped. False if stopped.
  bool Wait(int64_t ms);
  void Serve(int fd, const Keys& keys, std::string rest);

  std::string host_;
  std::string port_;
  const Token token_;
  const std::vector<std::string> hostnames_;
  const StreamCallback on_stream_;
  const StateCallback on_state_;
  std::atomic<bool> stop_{false};
  std::array<int, 2> wake_ = {-1, -1};
};

}  // namespace airside::relay

#endif  // AIRSIDE_RELAY_CLIENT_H_
