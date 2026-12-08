#ifndef AIRSIDE_BROWSER_PROFILE_FETCH_H_
#define AIRSIDE_BROWSER_PROFILE_FETCH_H_

#include <memory>
#include <optional>
#include <string>
#include <string_view>

#include "base/functional/callback.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/scoped_refptr.h"
#include "base/time/time.h"
#include "mojo/public/cpp/bindings/remote.h"
#include "services/network/public/mojom/network_context.mojom.h"
#include "services/network/public/mojom/url_loader_factory.mojom.h"

namespace network {
struct ResourceRequest;
class SharedURLLoaderFactory;
class SimpleURLLoader;
}  // namespace network

namespace airframe {

class Profile;
class ProxyRelay;

// airframe_profile_fetch: one HTTP request through a profile's network, as its
// sites see it (through its proxy), over fresh connections (a transient
// partition) and without its cookies. With a "proxy" of its own, through a
// relay and an in-memory network context of its own instead (as the
// server tries exits: server/exits.cc).
class ProfileFetch {
 public:
  // ok and {"status", "headers", "body"}, or not ok and an error JSON.
  using Done = base::OnceCallback<void(bool ok, std::string json)>;

  // Null if `request` (the C API's JSON) is wrong; `error` says why.
  static std::unique_ptr<ProfileFetch> Create(Profile* profile,
                                              std::string_view request,
                                              std::string* error);
  ProfileFetch(const ProfileFetch&) = delete;
  ProfileFetch& operator=(const ProfileFetch&) = delete;
  ~ProfileFetch();

  // `done` comes once, unless this goes first. It may delete this.
  void Start(Done done);

 private:
  ProfileFetch();

  void OnBody(std::optional<std::string> body);

  raw_ptr<Profile> profile_;
  std::unique_ptr<network::ResourceRequest> request_;
  std::optional<std::string> body_;
  std::string content_type_;
  base::TimeDelta timeout_;
  std::unique_ptr<ProxyRelay> relay_;  // a "proxy" of its own
  mojo::Remote<network::mojom::NetworkContext> context_;
  mojo::Remote<network::mojom::URLLoaderFactory> own_factory_;
  scoped_refptr<network::SharedURLLoaderFactory> profile_factory_;
  std::unique_ptr<network::SimpleURLLoader> loader_;
  Done done_;
};

}  // namespace airframe

#endif  // AIRSIDE_BROWSER_PROFILE_FETCH_H_
