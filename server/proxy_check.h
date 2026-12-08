#ifndef AIRSIDE_SERVER_PROXY_CHECK_H_
#define AIRSIDE_SERVER_PROXY_CHECK_H_

#include <stdint.h>

#include <string>

#include "airside/server/proxy_url.h"

namespace airside::server {

// Connects to `proxy` and logs in as the lib's relay does (SOCKS5
// username/password, or HTTP CONNECT with Proxy-Authorization), then asks
// it for a connection to `host`:`port` (a name: the proxy resolves it).
// Blocking (up to about 20 s): run it where blocking is allowed. "" if that
// worked, else why not, for people ("the proxy refused the username or
// password").
std::string CheckProxyLogin(const ProxyUrl& proxy,
                            const std::string& host,
                            uint16_t port);

}  // namespace airside::server

#endif  // AIRSIDE_SERVER_PROXY_CHECK_H_
