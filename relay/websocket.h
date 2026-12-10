#ifndef AIRSIDE_RELAY_WEBSOCKET_H_
#define AIRSIDE_RELAY_WEBSOCKET_H_

// The tunnel as a WebSocket (RFC 6455), for a relay behind a proxy that
// passes only HTTP, such as Cloudflare (docs/sharing.md): the Mac asks for
// wss://<name>/.tunnel, the proxy hands the relay a plain WebSocket on its
// port 80, and the tunnel's bytes (protocol.h, unchanged) go in binary
// messages. Plain C++, as the rest of relay/.

#include <stdint.h>

#include <optional>
#include <string>
#include <string_view>

namespace airside::relay {

// The path the relay takes tunnels on.
inline constexpr char kTunnelPath[] = "/.tunnel";
// A message's payload, at most (the tunnel's frames are far smaller).
inline constexpr size_t kMaxMessage = 1024 * 1024;

// A header's value in an HTTP head (the lines before the blank one),
// trimmed; nullopt if it isn't there. The name is matched in any case.
std::optional<std::string> HttpHeader(std::string_view head,
                                      std::string_view name);

// A new Sec-WebSocket-Key, and the Sec-WebSocket-Accept that answers one.
std::string NewWebSocketKey();
std::string WebSocketAccept(std::string_view key);

// The client's upgrade request for wss://<host><path>.
std::string WebSocketRequest(std::string_view host,
                             std::string_view path,
                             std::string_view key);

// One side's framing. The client masks what it sends, as the RFC says it
// must; the server doesn't.
class WebSocketCodec {
 public:
  explicit WebSocketCodec(bool client);

  // `payload` as one binary message, onto `out`.
  void Encode(std::string_view payload, std::string& out);

  enum class Result { kOk, kClosed, kBad };
  // Takes `input` (any amount, frames may span calls): the messages' bytes
  // go onto `data`, the answers to pings (and to a close) onto `reply`.
  // kClosed once the other side closed; kBad if it isn't WebSocket.
  Result Decode(std::string_view input, std::string& data, std::string& reply);

 private:
  void Frame(uint8_t opcode, std::string_view payload, std::string& out);
  uint32_t NextMask();

  const bool client_;
  uint64_t mask_state_ = 0;
  // Bytes of a frame not complete yet.
  std::string buffer_;
};

}  // namespace airside::relay

#endif  // AIRSIDE_RELAY_WEBSOCKET_H_
