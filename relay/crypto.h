#ifndef AIRSIDE_RELAY_CRYPTO_H_
#define AIRSIDE_RELAY_CRYPTO_H_

// SHA-256, HMAC-SHA256, random bytes and text encodings for the relay
// protocol (protocol.h). Plain C++ and POSIX: the relay is a mode of the
// airside command, which must not link //base or BoringSSL (cli/main.cc),
// and the server uses the same code for its end of the tunnel.

#include <stdint.h>

#include <array>
#include <initializer_list>
#include <optional>
#include <string>
#include <string_view>

namespace airside::relay {

using Digest = std::array<uint8_t, 32>;

class Sha256 {
 public:
  Sha256();
  void Update(std::string_view data);
  Digest Finish();

 private:
  void Block();

  std::array<uint32_t, 8> h_;
  std::array<uint8_t, 64> block_ = {};
  size_t used_ = 0;
  uint64_t length_ = 0;
};

// HMAC-SHA256 of the parts, one after the other.
Digest Hmac(std::string_view key, std::initializer_list<std::string_view> parts);

std::string_view AsText(const Digest& digest);

// `size` bytes from the system's random source (getentropy). Aborts if
// there's none: nothing here works without it.
std::string RandomBytes(size_t size);

std::string Hex(std::string_view bytes);
std::optional<std::string> FromHex(std::string_view hex);
// RFC 4648 base64url, without padding.
std::string Base64Url(std::string_view bytes);
std::optional<std::string> FromBase64Url(std::string_view text);

// Compares without leaking where they differ.
bool SameBytes(std::string_view a, std::string_view b);

}  // namespace airside::relay

#endif  // AIRSIDE_RELAY_CRYPTO_H_
