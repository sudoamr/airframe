#ifndef AIRSIDE_BROWSER_NETWORK_NETWORK_FETCH_H_
#define AIRSIDE_BROWSER_NETWORK_NETWORK_FETCH_H_

#include <memory>
#include <optional>
#include <string>

#include "base/functional/callback.h"
#include "base/memory/weak_ptr.h"
#include "base/time/time.h"
#include "base/types/expected.h"
#include "base/values.h"
#include "airside/browser/network/edits.h"

namespace network {
class SimpleURLLoader;
}  // namespace network

namespace airframe {

class TabNetwork;

// network.fetch: one request through the tab's profile's own network (its
// cookies, proxy, Chrome's TLS), from the browser, so the page sees
// nothing. Logged in the tab that asked, as any of its requests.
class NetworkFetch {
 public:
  using Done =
      base::OnceCallback<void(base::expected<base::Value, std::string>)>;

  // `args`: {url, method?, headers?: {name: value}, body?, body_base64?,
  // timeout_ms?, ...edits}. Error "bad_request: ..." if they're wrong.
  static base::expected<std::unique_ptr<NetworkFetch>, std::string> Create(
      TabNetwork* network,
      const base::DictValue& args);
  NetworkFetch(const NetworkFetch&) = delete;
  NetworkFetch& operator=(const NetworkFetch&) = delete;
  ~NetworkFetch();

  // `done` gets {"id", "status", "headers", "body" | "body_base64",
  // "size"}; it may delete this.
  void Start(Done done);

 private:
  NetworkFetch();
  void OnBody(std::optional<std::string> body);
  void Finish(base::expected<base::Value, std::string> result);

  base::WeakPtr<TabNetwork> network_;
  std::string id_;
  GURL url_;
  std::string method_;
  std::vector<std::pair<std::string, std::string>> headers_;
  std::optional<std::string> body_;
  Edits edits_;
  base::TimeDelta timeout_;
  base::TimeTicks start_;
  std::unique_ptr<network::SimpleURLLoader> loader_;
  Done done_;
};

}  // namespace airframe

#endif  // AIRSIDE_BROWSER_NETWORK_NETWORK_FETCH_H_
