#ifndef AIRSIDE_SERVER_ACME_H_
#define AIRSIDE_SERVER_ACME_H_

#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "base/functional/callback.h"
#include "base/memory/weak_ptr.h"
#include "base/time/time.h"
#include "base/timer/timer.h"
#include "base/values.h"
#include "url/gurl.h"

namespace net {
class URLRequestContext;
}

namespace airside::server {

// Let's Encrypt (any ACME CA, RFC 8555) for the share hostname
// (docs/sharing.md): an account, an order, the http-01 challenge answered
// by the server through the relay's port 80, a key and a CSR, and the
// certificate chain. Lives on a thread with an IO loop (shares.cc's), with
// a URLRequestContext of its own: no profile's network, cookies or proxy.
class Acme {
 public:
  inline static constexpr char kProduction[] =
      "https://acme-v02.api.letsencrypt.org/directory";
  inline static constexpr char kStaging[] =
      "https://acme-staging-v02.api.letsencrypt.org/directory";

  struct Result {
    std::string error;  // empty: it worked
    std::string chain_pem;
    std::string key_pem;
    // The account's key (PEM), new if none was given: keep it.
    std::string account_key_pem;
    base::Time expires;
  };
  // The challenge to answer at /.well-known/acme-challenge/<token> (an
  // empty `key_authorization` takes it away). Called on Acme's thread.
  using ChallengeCallback =
      base::RepeatingCallback<void(std::string token,
                                   std::string key_authorization)>;
  using DoneCallback = base::OnceCallback<void(Result)>;

  Acme();
  Acme(const Acme&) = delete;
  Acme& operator=(const Acme&) = delete;
  ~Acme();

  // A certificate for `hostname` from the CA at `directory`, with the
  // account `account_key_pem` (a new one if empty). One at a time.
  void Obtain(std::string directory,
              std::string hostname,
              std::string account_key_pem,
              ChallengeCallback challenge,
              DoneCallback done);

 private:
  class Fetch;
  struct Response {
    int status = 0;
    std::string error;  // a network error, else empty
    std::string body;
    std::string location;
    std::string nonce;
  };
  using ResponseCallback = base::OnceCallback<void(Response)>;

  // GET or HEAD.
  void Get(const std::string& method, const GURL& url, ResponseCallback done);
  // A JWS-signed POST (`payload` null: POST-as-GET), with the account's
  // kid, or its jwk before it has one; a new nonce once if it's refused.
  void Post(const GURL& url,
            std::optional<base::Value> payload,
            ResponseCallback done,
            bool retried = false);
  void OnPosted(GURL url,
                std::optional<base::Value> payload,
                bool retried,
                ResponseCallback done,
                Response response);
  void Start(const GURL& url,
             const std::string& method,
             const std::string& body,
             ResponseCallback done);

  void OnDirectory(Response response);
  void OnNonce(Response response);
  void OnAccount(Response response);
  void OnOrder(Response response);
  void OnAuthorization(Response response);
  void OnChallenge(Response response);
  void PollAuthorization();
  void Finalize();
  void OnFinalized(Response response);
  void PollOrder();
  void OnOrderPolled(Response response);
  void OnCertificate(Response response);
  // Ends with `error` (or success when empty).
  void Finish(std::string error);
  // "can't …: <status> <the CA's detail>".
  std::string Problem(const std::string& what, const Response& response) const;

  std::unique_ptr<net::URLRequestContext> context_;
  std::vector<std::unique_ptr<Fetch>> fetches_;

  // One order's state.
  struct Order;
  std::unique_ptr<Order> order_;
  base::OneShotTimer timer_;     // the next poll
  base::OneShotTimer deadline_;  // the whole order
  base::WeakPtrFactory<Acme> weak_factory_{this};
};

}  // namespace airside::server

#endif  // AIRSIDE_SERVER_ACME_H_
