#ifndef AIRSIDE_SERVER_SHARE_SOCKET_H_
#define AIRSIDE_SERVER_SHARE_SOCKET_H_

#include <deque>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "base/files/scoped_file.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/weak_ptr.h"
#include "base/timer/timer.h"
#include "net/base/completion_once_callback.h"
#include "net/socket/server_socket.h"

namespace net {
class SSLServerContext;
class SSLServerSocket;
class StreamSocket;
}  // namespace net

namespace airside::server {

// The connections the relay brings (docs/sharing.md), as net::HttpServer
// takes them: each one a socket the relay link made (server/relay_link.h),
// with TLS done here with the share hostname's certificate (`tls`), or as
// it is (plain HTTP on the relay's port 80, for ACME's challenges). On the
// server's IO thread.
class ShareServerSocket : public net::ServerSocket {
 public:
  explicit ShareServerSocket(bool tls);
  ShareServerSocket(const ShareServerSocket&) = delete;
  ShareServerSocket& operator=(const ShareServerSocket&) = delete;
  ~ShareServerSocket() override;

  // A browser's connection, `peer` its address. Without a certificate a
  // TLS one is closed.
  void Add(base::ScopedFD fd, std::string peer);
  // The hostname's chain and key (PEM). False if they don't parse.
  bool SetCertificate(const std::string& chain_pem, const std::string& key_pem);
  // The address of the connection Accept() gave last.
  std::string TakeAcceptedPeer();

  // net::ServerSocket:
  int Listen(const net::IPEndPoint& address,
             int backlog,
             std::optional<bool> ipv6_only) override;
  int GetLocalAddress(net::IPEndPoint* address) const override;
  int Accept(std::unique_ptr<net::StreamSocket>* socket,
             net::CompletionOnceCallback callback) override;

 private:
  struct Incoming;

  void OnHandshake(int id, int result);
  void Deliver();

  const bool tls_;
  std::unique_ptr<net::SSLServerContext> context_;
  // Sockets made with an older one point at it.
  std::vector<std::unique_ptr<net::SSLServerContext>> old_contexts_;
  std::map<int, std::unique_ptr<Incoming>> handshaking_;
  std::deque<std::unique_ptr<Incoming>> ready_;
  int next_id_ = 1;
  std::string accepted_peer_;
  raw_ptr<std::unique_ptr<net::StreamSocket>> accept_out_ = nullptr;
  net::CompletionOnceCallback accept_callback_;
  base::WeakPtrFactory<ShareServerSocket> weak_factory_{this};
};

}  // namespace airside::server

#endif  // AIRSIDE_SERVER_SHARE_SOCKET_H_
