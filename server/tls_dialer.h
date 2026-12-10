#ifndef AIRSIDE_SERVER_TLS_DIALER_H_
#define AIRSIDE_SERVER_TLS_DIALER_H_

#include <map>
#include <memory>
#include <string>

#include "base/files/scoped_file.h"
#include "base/functional/callback.h"
#include "base/memory/weak_ptr.h"

namespace net {
class SSLClientContext;
class URLRequestContext;
}  // namespace net

namespace airside::server {

// TLS connections for code that speaks over a plain socket and has no TLS
// of its own (the relay tunnel, relay/client.h, to wss://): Chromium's net
// connects to host:port and checks the certificate as the browser would,
// and the bytes inside come out of one end of a socket pair. Its own
// URLRequestContext (no profile's network, cookies or proxy). Lives on a
// thread with an IO loop.
class TlsDialer {
 public:
  // The socket (the caller owns it), or an invalid one and why.
  using Done = base::OnceCallback<void(base::ScopedFD fd, std::string error)>;

  TlsDialer();
  TlsDialer(const TlsDialer&) = delete;
  TlsDialer& operator=(const TlsDialer&) = delete;
  // Closes every connection.
  ~TlsDialer();

  // Within 20 s, `done` runs (on this thread). The connection lasts until
  // either end closes.
  void Dial(std::string host, int port, Done done);

 private:
  class Pipe;

  void Remove(Pipe* pipe);

  std::unique_ptr<net::URLRequestContext> context_;
  std::unique_ptr<net::SSLClientContext> ssl_context_;
  std::map<Pipe*, std::unique_ptr<Pipe>> pipes_;
  base::WeakPtrFactory<TlsDialer> weak_factory_{this};
};

}  // namespace airside::server

#endif  // AIRSIDE_SERVER_TLS_DIALER_H_
