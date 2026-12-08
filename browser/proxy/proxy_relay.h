#ifndef AIRSIDE_BROWSER_PROXY_PROXY_RELAY_H_
#define AIRSIDE_BROWSER_PROXY_PROXY_RELAY_H_

#include <cstdint>
#include <memory>

#include "airside/browser/proxy/proxy_spec.h"

namespace airframe {

// A local SOCKS5 server (127.0.0.1, no password) in front of a profile's real
// proxy. Chromium can't log in to SOCKS5 proxies and never sends WebRTC's UDP
// to a proxy; the relay does both:
//  - CONNECT: to the upstream proxy, logged in (SOCKS5 username/password, or
//    HTTP CONNECT with Proxy-Authorization). Hostnames are passed on, never
//    resolved here, so DNS happens at the proxy as in a SOCKS5h setup.
//  - UDP ASSOCIATE (WebRTC, see the network service patch): passed on to the
//    upstream SOCKS5 proxy's UDP relay, so STUN sees the proxy's address.
// One thread runs every relay (poll()).
class ProxyRelay {
 public:
  // Starts listening now; nullopt-like nullptr if it can't.
  static std::unique_ptr<ProxyRelay> Start(const ProxySpec& upstream);

  ProxyRelay(const ProxyRelay&) = delete;
  ProxyRelay& operator=(const ProxyRelay&) = delete;
  ~ProxyRelay();

  uint16_t port() const { return port_; }
  // New connections go to `upstream` from now on.
  void SetUpstream(const ProxySpec& upstream);

 private:
  ProxyRelay(int id, uint16_t port);

  const int id_;
  const uint16_t port_;
};

}  // namespace airframe

#endif  // AIRSIDE_BROWSER_PROXY_PROXY_RELAY_H_
