#ifndef AIRSIDE_SERVER_PROXY_URL_H_
#define AIRSIDE_SERVER_PROXY_URL_H_

#include <stdint.h>

#include <optional>
#include <string>

namespace airside::server {

// A proxy as the API takes it: socks5://user:pass@host:port (also
// socks5h://, socks://) or http://user:pass@host:port. The lib reads the
// same forms (airframe_profile_set_proxy).
struct ProxyUrl {
  bool socks = false;
  std::string host;
  uint16_t port = 0;
  std::string username;
  std::string password;

  // nullopt if it isn't one of the forms above.
  static std::optional<ProxyUrl> Parse(const std::string& url);
  // socks5://... or http://...; without the password for showing it.
  std::string ToUrl(bool with_password) const;
};

}  // namespace airside::server

#endif  // AIRSIDE_SERVER_PROXY_URL_H_
