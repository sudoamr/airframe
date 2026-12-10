#ifndef AIRSIDE_RELAY_CLIENT_H_
#define AIRSIDE_RELAY_CLIENT_H_

#include <stdint.h>

#include <array>
#include <atomic>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "airside/relay/protocol.h"
#include "airside/relay/websocket.h"

namespace airside::relay {

// The Mac's end of the tunnel (protocol.h): connects to the relay, proves
// it has the token, says which hostnames it serves, and hands each stream
// the relay opens to `on_stream` as a socket. Reconnects when the tunnel
// drops, waiting longer each time (1 s, 2 s, 4 s... at most a minute).
// Run() blocks: give it a thread of its own.
//
// The relay's address is host[:port] (the tunnel as text lines on its
// HTTPS port), or wss://host[:port][/path] (a WebSocket, as through
// Cloudflare: websocket.h; the path is /.tunnel if none), or ws://… (the
// same without TLS, to try a relay out).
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
  // For wss://: a TLS connection to host:port, as a connected socket that
  // carries the plain bytes (the caller does TLS: relay/ has none), or -1
  // with `error` set. It may block (for a while, or until Stop()).
  using TlsConnector = std::function<
      int(const std::string& host, const std::string& port, std::string* error)>;

  TunnelClient(std::string address,
               Token token,
               std::vector<std::string> hostnames,
               StreamCallback on_stream,
               StateCallback on_state,
               TlsConnector tls_connector = nullptr);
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
  // For a WebSocket tunnel: asks for it; what came after the answer, in
  // messages, goes onto `buffer`.
  bool Upgrade(int fd, std::string& buffer, std::string* error);
  // The handshake; the frames' keys and what came after it, or false.
  // `buffer` has what came already.
  bool Handshake(int fd,
                 std::string buffer,
                 Keys* keys,
                 std::string* rest,
                 std::string* error,
                 bool* refused);
  // Reads a line, waiting at most until `deadline` (NowMs()).
  bool ReadLine(int fd,
                std::string& buffer,
                int64_t deadline,
                std::string* line);
  // Reads what's there (decoded, for a WebSocket) onto `buffer`; false if
  // the connection ended.
  bool Read(int fd, std::string& buffer);
  // Sends a handshake line (in a message, for a WebSocket).
  bool Say(int fd, const std::string& text);
  // Sleeps `ms`, or less if stopped. False if stopped.
  bool Wait(int64_t ms);
  void Serve(int fd, const Keys& keys, std::string rest);

  std::string host_;
  std::string port_;
  // A WebSocket tunnel: its scheme ("wss", "ws") and path.
  std::string scheme_;
  std::string path_;
  // This connection's WebSocket, if it is one.
  std::unique_ptr<WebSocketCodec> websocket_;
  const Token token_;
  const std::vector<std::string> hostnames_;
  const StreamCallback on_stream_;
  const StateCallback on_state_;
  const TlsConnector tls_connector_;
  std::atomic<bool> stop_{false};
  std::array<int, 2> wake_ = {-1, -1};
};

}  // namespace airside::relay

#endif  // AIRSIDE_RELAY_CLIENT_H_
