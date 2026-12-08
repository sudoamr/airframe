#include "airside/browser/proxy/proxy_spec.h"

#include "base/strings/escape.h"
#include "base/strings/strcat.h"
#include "base/strings/string_number_conversions.h"
#include "url/gurl.h"

namespace airframe {

// static
std::optional<ProxySpec> ProxySpec::Parse(const std::string& url) {
  // GURL doesn't know socks5://; read it as http:// to split the parts.
  std::string scheme_part;
  std::string rest;
  const size_t sep = url.find("://");
  if (sep == std::string::npos) {
    return std::nullopt;
  }
  scheme_part = url.substr(0, sep);
  rest = url.substr(sep + 3);
  ProxySpec spec;
  if (scheme_part == "socks5" || scheme_part == "socks5h" || scheme_part == "socks") {
    spec.scheme = Scheme::kSocks5;
  } else if (scheme_part == "http") {
    spec.scheme = Scheme::kHttp;
  } else {
    return std::nullopt;
  }
  const GURL parsed("http://" + rest);
  if (!parsed.is_valid() || parsed.host().empty() || !parsed.has_port()) {
    return std::nullopt;
  }
  int port = 0;
  if (!base::StringToInt(parsed.port(), &port) || port <= 0 || port > 65535) {
    return std::nullopt;
  }
  spec.host = parsed.host();
  spec.port = static_cast<uint16_t>(port);
  spec.username = base::UnescapeBinaryURLComponent(parsed.username());
  spec.password = base::UnescapeBinaryURLComponent(parsed.password());
  return spec;
}

std::string ProxySpec::ToUrl(bool with_password) const {
  std::string url = scheme == Scheme::kSocks5 ? "socks5://" : "http://";
  if (!username.empty()) {
    base::StrAppend(&url, {base::EscapeQueryParamValue(username, false)});
    if (with_password && !password.empty()) {
      base::StrAppend(&url, {":", base::EscapeQueryParamValue(password, false)});
    }
    url += "@";
  }
  base::StrAppend(&url, {host, ":", base::NumberToString(port)});
  return url;
}

}  // namespace airframe
