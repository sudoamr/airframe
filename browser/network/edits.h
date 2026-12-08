#ifndef AIRSIDE_BROWSER_NETWORK_EDITS_H_
#define AIRSIDE_BROWSER_NETWORK_EDITS_H_

#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "base/memory/scoped_refptr.h"
#include "base/types/expected.h"
#include "base/values.h"
#include "url/gurl.h"

namespace net {
class HttpRequestHeaders;
class HttpResponseHeaders;
}  // namespace net

namespace re2 {
class RE2;
}  // namespace re2

namespace airframe {

// Which requests a rule or a breakpoint is for: its URL, given as
//   /regex/       RE2, searched anywhere in the URL
//   a glob        with * (any run) or ? (one character), anywhere in it
//   plain text    a part of the URL (api/me)
class UrlPattern {
 public:
  UrlPattern();
  UrlPattern(const UrlPattern&);
  UrlPattern& operator=(const UrlPattern&);
  ~UrlPattern();

  static base::expected<UrlPattern, std::string> Parse(std::string text);
  bool Matches(const GURL& url) const;
  const std::string& text() const { return text_; }

 private:
  std::string text_;
  std::shared_ptr<const re2::RE2> re_;  // null: a part of the URL
};

// What a rule, a continue or a fetch changes (public/airframe.h,
// "Network"). The same edits everywhere: `set`, `replace`, `headers` and
// `body` edit the response unless `request`.
struct Edits {
  Edits();
  Edits(const Edits&);
  Edits& operator=(const Edits&);
  Edits(Edits&&);
  Edits& operator=(Edits&&);
  ~Edits();

  // Reads them from a tool's args (unknown keys are ignored).
  static base::expected<Edits, std::string> FromArgs(const base::DictValue& args);
  // As FromArgs takes them.
  void AddTo(base::DictValue& dict) const;

  bool empty() const;
  // A mock: the request isn't sent; status and body are the response.
  bool mock() const { return !request && status && body; }
  // The request fails (blocked, or a net error) without being sent.
  bool fails() const { return block || fail.has_value(); }
  // net::ERR_BLOCKED_BY_CLIENT for a block.
  int net_error() const;
  // What it changes in the request that leaves (url, method, body;
  // headers go below the loader, in RequestHeaders).
  bool edits_request_body() const {
    return request && (!set.empty() || !replace.empty() || body);
  }
  bool edits_request_headers() const { return request && !headers.empty(); }
  // What it changes in the response the page gets.
  bool edits_response_head() const {
    return !request && (status || !headers.empty());
  }
  bool edits_response_body() const {
    return !request && (!set.empty() || !replace.empty() || body);
  }

  // Merges `later` in: its values win, lists add up.
  void Merge(const Edits& later);

  // The edits applied to a body (JSON paths, then replacements; or the new
  // body). Unchanged if they don't fit (not JSON...).
  std::string EditBody(std::string body) const;
  void EditRequestHeaders(net::HttpRequestHeaders& headers) const;
  // A copy of `headers` with the status and headers changed.
  scoped_refptr<net::HttpResponseHeaders> EditResponseHeaders(
      const net::HttpResponseHeaders& headers) const;

  bool request = false;
  // JSON path -> the JSON text to put there.
  std::vector<std::pair<std::string, std::string>> set;
  // old -> new, every occurrence.
  std::vector<std::pair<std::string, std::string>> replace;
  // name -> value; nullopt removes it.
  std::vector<std::pair<std::string, std::optional<std::string>>> headers;
  std::optional<int> status;
  std::optional<std::string> body;
  bool block = false;
  std::optional<int> fail;  // a net error
  std::string throttle;     // a preset: ThrottlePreset
  std::optional<GURL> url;  // the request's, before it's sent
  std::optional<std::string> method;
};

// A response from scratch (a mock): its headers.
scoped_refptr<net::HttpResponseHeaders> MockHeaders(
    int status,
    const std::vector<std::pair<std::string, std::optional<std::string>>>&
        headers,
    std::string_view body);

// Chrome's net error for a name: "ERR_CONNECTION_REFUSED",
// "net::ERR_CONNECTION_REFUSED", "connection_refused". nullopt if none.
std::optional<int> NetErrorFromName(std::string_view name);

// DevTools' network presets: offline, slow-3g (3G), fast-3g (Slow 4G),
// slow-4g, fast-4g.
struct ThrottlePreset {
  bool offline = false;
  double latency_ms = 0;
  double download_bytes_per_s = 0;
  double upload_bytes_per_s = 0;
};
std::optional<ThrottlePreset> ThrottlePresetNamed(std::string_view name);

// A JSON body with the value at `path` set to `json` (a JSON text), only
// that span of it changed; nullopt if the body isn't JSON or the path isn't
// in it. Paths: a.b[0].c (or a.b.0.c), ..name (every key so named), * (every
// child).
std::optional<std::string> SetJsonPath(std::string_view body,
                                       std::string_view path,
                                       std::string_view json);

}  // namespace airframe

#endif  // AIRSIDE_BROWSER_NETWORK_EDITS_H_
