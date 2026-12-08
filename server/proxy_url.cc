#include "airside/server/proxy_url.h"

#include "base/strings/escape.h"
#include "base/strings/strcat.h"
#include "base/strings/string_number_conversions.h"
#include "url/gurl.h"

namespace airside::server {

// static
std::optional<ProxyUrl> ProxyUrl::Parse(const std::string& url) {
  const size_t sep = url.find("://");
  if (sep == std::string::npos) {
    return std::nullopt;
  }
  const std::string scheme = url.substr(0, sep);
  ProxyUrl proxy;
  if (scheme == "socks5" || scheme == "socks5h" || scheme == "socks") {
    proxy.socks = true;
  } else if (scheme != "http") {
    return std::nullopt;
  }
  // GURL doesn't know socks5://; read it as http:// to split the parts.
  const GURL parsed("http://" + url.substr(sep + 3));
  if (!parsed.is_valid() || parsed.host().empty() || !parsed.has_port()) {
    return std::nullopt;
  }
  int port = 0;
  if (!base::StringToInt(parsed.port(), &port) || port <= 0 || port > 65535) {
    return std::nullopt;
  }
  proxy.host = parsed.host();
  proxy.port = static_cast<uint16_t>(port);
  proxy.username = base::UnescapeBinaryURLComponent(parsed.username());
  proxy.password = base::UnescapeBinaryURLComponent(parsed.password());
  return proxy;
}

std::string ProxyUrl::ToUrl(bool with_password) const {
  std::string url = socks ? "socks5://" : "http://";
  if (!username.empty()) {
    base::StrAppend(&url, {base::EscapeQueryParamValue(username, false)});
    if (with_password && !password.empty()) {
      base::StrAppend(&url,
                      {":", base::EscapeQueryParamValue(password, false)});
    }
    url += "@";
  }
  base::StrAppend(&url, {host, ":", base::NumberToString(port)});
  return url;
}

}  // namespace airside::server
