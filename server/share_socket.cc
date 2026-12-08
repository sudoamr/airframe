#include "airside/server/share_socket.h"

#include <utility>

#include "base/functional/bind.h"
#include "base/logging.h"
#include "net/base/net_errors.h"
#include "net/base/sockaddr_storage.h"
#include "net/cert/x509_certificate.h"
#include "net/socket/socket_posix.h"
#include "net/socket/ssl_server_socket.h"
#include "net/socket/stream_socket.h"
#include "net/socket/unix_domain_client_socket_posix.h"
#include "net/ssl/ssl_server_config.h"
#include "third_party/boringssl/src/include/openssl/bio.h"
#include "third_party/boringssl/src/include/openssl/evp.h"
#include "third_party/boringssl/src/include/openssl/pem.h"

namespace airside::server {

namespace {

// Connections shaking hands at once, at most; more are closed.
constexpr size_t kMaxHandshaking = 64;
// A handshake that takes longer is dropped.
constexpr base::TimeDelta kHandshakeTimeout = base::Seconds(20);

}  // namespace

struct ShareServerSocket::Incoming {
  std::unique_ptr<net::StreamSocket> raw;
  std::unique_ptr<net::SSLServerSocket> tls;
  std::string peer;
  base::OneShotTimer timeout;
};

ShareServerSocket::ShareServerSocket(bool tls) : tls_(tls) {}

ShareServerSocket::~ShareServerSocket() {
  // Sockets still shaking hands point at the contexts: they go first.
  handshaking_.clear();
  ready_.clear();
}

void ShareServerSocket::Add(base::ScopedFD fd, std::string peer) {
  auto socket = std::make_unique<net::SocketPosix>();
  if (socket->AdoptConnectedSocket(fd.release(), net::SockaddrStorage()) !=
      net::OK) {
    return;
  }
  auto incoming = std::make_unique<Incoming>();
  incoming->raw =
      std::make_unique<net::UnixDomainClientSocket>(std::move(socket));
  incoming->peer = std::move(peer);
  if (!tls_) {
    ready_.push_back(std::move(incoming));
    Deliver();
    return;
  }
  if (!context_ || handshaking_.size() >= kMaxHandshaking) {
    return;  // closes it
  }
  const int id = next_id_++;
  incoming->tls = context_->CreateSSLServerSocket(std::move(incoming->raw));
  incoming->timeout.Start(
      FROM_HERE, kHandshakeTimeout,
      base::BindOnce(&ShareServerSocket::OnHandshake,
                     weak_factory_.GetWeakPtr(), id, net::ERR_TIMED_OUT));
  net::SSLServerSocket* tls = incoming->tls.get();
  handshaking_[id] = std::move(incoming);
  const int result = tls->Handshake(base::BindOnce(
      &ShareServerSocket::OnHandshake, weak_factory_.GetWeakPtr(), id));
  if (result != net::ERR_IO_PENDING) {
    OnHandshake(id, result);
  }
}

bool ShareServerSocket::SetCertificate(const std::string& chain_pem,
                                       const std::string& key_pem) {
  net::CertificateList chain =
      net::X509Certificate::CreateCertificateListFromBytes(
          base::as_byte_span(chain_pem),
          net::X509Certificate::FORMAT_PEM_CERT_SEQUENCE);
  bssl::UniquePtr<BIO> bio(BIO_new_mem_buf(key_pem.data(), key_pem.size()));
  bssl::UniquePtr<EVP_PKEY> key(
      PEM_read_bio_PrivateKey(bio.get(), nullptr, nullptr, nullptr));
  if (chain.empty() || !key) {
    return false;
  }
  std::vector<bssl::UniquePtr<CRYPTO_BUFFER>> intermediates;
  for (size_t i = 1; i < chain.size(); ++i) {
    intermediates.push_back(bssl::UpRef(chain[i]->cert_buffer()));
  }
  scoped_refptr<net::X509Certificate> certificate =
      net::X509Certificate::CreateFromBuffer(
          bssl::UpRef(chain[0]->cert_buffer()), std::move(intermediates));
  if (!certificate) {
    return false;
  }
  net::SSLServerConfig config;
  // net::HttpServer speaks HTTP/1.1 only.
  config.alpn_protos = {net::NextProto::kProtoHTTP11};
  std::unique_ptr<net::SSLServerContext> context =
      net::CreateSSLServerContext(certificate.get(), key.get(), config);
  if (!context) {
    return false;
  }
  if (context_) {
    old_contexts_.push_back(std::move(context_));
  }
  context_ = std::move(context);
  return true;
}

std::string ShareServerSocket::TakeAcceptedPeer() {
  return std::exchange(accepted_peer_, std::string());
}

int ShareServerSocket::Listen(const net::IPEndPoint& address,
                              int backlog,
                              std::optional<bool> ipv6_only) {
  return net::ERR_NOT_IMPLEMENTED;
}

int ShareServerSocket::GetLocalAddress(net::IPEndPoint* address) const {
  return net::ERR_NOT_IMPLEMENTED;
}

int ShareServerSocket::Accept(std::unique_ptr<net::StreamSocket>* socket,
                              net::CompletionOnceCallback callback) {
  if (ready_.empty()) {
    accept_out_ = socket;
    accept_callback_ = std::move(callback);
    return net::ERR_IO_PENDING;
  }
  std::unique_ptr<Incoming> incoming = std::move(ready_.front());
  ready_.pop_front();
  *socket = incoming->tls ? std::move(incoming->tls) : std::move(incoming->raw);
  accepted_peer_ = incoming->peer;
  return net::OK;
}

void ShareServerSocket::OnHandshake(int id, int result) {
  auto it = handshaking_.find(id);
  if (it == handshaking_.end()) {
    return;
  }
  std::unique_ptr<Incoming> incoming = std::move(it->second);
  handshaking_.erase(it);
  incoming->timeout.Stop();
  if (result != net::OK) {
    VLOG(1) << "airside: share: TLS with " << incoming->peer
            << " failed: " << net::ErrorToString(result);
    return;
  }
  ready_.push_back(std::move(incoming));
  Deliver();
}

void ShareServerSocket::Deliver() {
  if (!accept_callback_ || ready_.empty()) {
    return;
  }
  std::unique_ptr<Incoming> incoming = std::move(ready_.front());
  ready_.pop_front();
  *accept_out_ =
      incoming->tls ? std::move(incoming->tls) : std::move(incoming->raw);
  accept_out_ = nullptr;
  accepted_peer_ = incoming->peer;
  std::move(accept_callback_).Run(net::OK);
}

}  // namespace airside::server
