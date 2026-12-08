#ifndef AIRSIDE_BROWSER_PROXY_PROXY_SPEC_H_
#define AIRSIDE_BROWSER_PROXY_PROXY_SPEC_H_

#include <cstdint>
#include <optional>
#include <string>

namespace airframe {

// An upstream proxy, as a person configures one: "socks5://user:pass@host:1080"
// or "http://user:pass@host:8080". SOCKS5 can carry WebRTC's UDP too (UDP
// ASSOCIATE), so a page's WebRTC sees the proxy's address like its HTTP does.
struct ProxySpec {
  enum class Scheme { kHttp, kSocks5 };

  static std::optional<ProxySpec> Parse(const std::string& url);

  // The URL; the password only when `with_password`.
  std::string ToUrl(bool with_password) const;
  bool CarriesUdp() const { return scheme == Scheme::kSocks5; }
  bool operator==(const ProxySpec&) const = default;

  Scheme scheme = Scheme::kSocks5;
  std::string host;
  uint16_t port = 0;
  std::string username;
  std::string password;
};

}  // namespace airframe

#endif  // AIRSIDE_BROWSER_PROXY_PROXY_SPEC_H_
