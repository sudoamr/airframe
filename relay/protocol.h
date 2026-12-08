#ifndef AIRSIDE_RELAY_PROTOCOL_H_
#define AIRSIDE_RELAY_PROTOCOL_H_

// The relay protocol (docs/sharing.md, "The tunnel"), version 1.
//
// A Mac's server keeps one TCP connection to the relay, on the relay's
// HTTPS port. It starts with text lines instead of a TLS ClientHello:
//
//   mac   → relay   AIRSIDE-RELAY 1 <token id> <mac nonce, hex>\n
//   relay → mac     OK <relay nonce, hex> <relay proof, hex>\n  (or ERR <why>\n)
//   mac   → relay   <mac proof, hex> <hostnames, comma-separated>\n
//   relay → mac     OK\n                                      (or ERR <why>\n)
//
// The proofs are HMACs of both nonces with the token's secret (and the
// hostnames, for the Mac's), so the secret never crosses the wire and
// each side knows the other has it. Then frames, each direction with its
// own key (an HMAC of the nonces) and a counter, so no frame can be
// forged, changed, replayed or dropped:
//
//   u8 type, u8 0, u16 0, u32 stream, u32 length (big-endian), payload,
//   16 bytes: HMAC-SHA256(key, u64 counter, header, payload), cut.
//
// The relay opens a stream for each connection a browser makes to one of
// the Mac's hostnames, and the bytes go both ways as they are: TLS for
// HTTPS, so the relay can't read them. Each stream's sender may have at
// most kWindow bytes the receiver hasn't credited back (kWindowUpdate).

#include <stdint.h>

#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace airside::relay {

inline constexpr char kGreeting[] = "AIRSIDE-RELAY";
inline constexpr int kVersion = 1;

enum FrameType : uint8_t {
  kOpen = 1,          // relay → mac: u8 kind (StreamKind), then the
                      // browser's address ("ip:port")
  kData = 2,          // bytes
  kWindowUpdate = 3,  // u32: more bytes the sender may send
  kFin = 4,           // no more bytes from this side
  kReset = 5,         // the stream is gone
  kPing = 6,          // u64, answered with kPong
  kPong = 7,
};

enum StreamKind : uint8_t {
  kHttps = 0,  // a TLS connection to port 443
  kHttp = 1,   // plain HTTP to port 80 (ACME's http-01, redirects)
};

inline constexpr size_t kHeaderSize = 12;
inline constexpr size_t kMacSize = 16;
inline constexpr size_t kMaxPayload = 16 * 1024;
inline constexpr uint32_t kWindow = 256 * 1024;
// A handshake line, at most.
inline constexpr size_t kMaxLine = 2048;

// A relay token, as the person pastes it: "ar1.<id>.<secret>".
struct Token {
  std::string id;      // 12 hex digits, public (logs, status)
  std::string secret;  // 32 bytes
};
Token NewToken();
std::string FormatToken(const Token& token);
std::optional<Token> ParseToken(std::string_view text);

// The handshake's proofs and the frames' keys.
std::string RelayProof(const std::string& secret,
                       std::string_view mac_nonce,
                       std::string_view relay_nonce);
std::string MacProof(const std::string& secret,
                     std::string_view mac_nonce,
                     std::string_view relay_nonce,
                     std::string_view hostnames);
struct Keys {
  std::string mac_to_relay;
  std::string relay_to_mac;
};
Keys SessionKeys(const std::string& secret,
                 std::string_view mac_nonce,
                 std::string_view relay_nonce);

// Splits "a b c" at spaces.
std::vector<std::string> Words(std::string_view line);
// A hostname as kept: lowercase, no trailing dot; "" if it isn't one.
std::string NormalizeHost(std::string_view host);

struct Frame {
  uint8_t type = 0;
  uint32_t stream = 0;
  std::string payload;
};

// One direction's frames: each with the next counter.
class FrameCoder {
 public:
  explicit FrameCoder(std::string key);
  void Encode(uint8_t type,
              uint32_t stream,
              std::string_view payload,
              std::string& out);
  enum class Result { kFrame, kNeedMore, kBad };
  // Takes one frame from the front of `in`.
  Result Decode(std::string& in, Frame& frame);

 private:
  std::string Tag(std::string_view header, std::string_view payload);

  const std::string key_;
  uint64_t counter_ = 0;
};

void AppendU32(std::string& out, uint32_t value);
uint32_t ReadU32(std::string_view bytes, size_t at);

}  // namespace airside::relay

#endif  // AIRSIDE_RELAY_PROTOCOL_H_
