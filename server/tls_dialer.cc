#include "airside/server/tls_dialer.h"

#include <sys/socket.h>
#include <unistd.h>

#include <array>
#include <optional>
#include <utility>

#include "base/functional/bind.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/scoped_refptr.h"
#include "base/task/sequenced_task_runner.h"
#include "base/timer/timer.h"
#include "net/base/address_list.h"
#include "net/base/host_port_pair.h"
#include "net/base/io_buffer.h"
#include "net/base/net_errors.h"
#include "net/base/network_anonymization_key.h"
#include "net/base/network_handle.h"
#include "net/base/sockaddr_storage.h"
#include "net/dns/host_resolver.h"
#include "net/log/net_log_with_source.h"
#include "net/proxy_resolution/proxy_config_service_fixed.h"
#include "net/socket/client_socket_factory.h"
#include "net/socket/socket_posix.h"
#include "net/socket/ssl_client_socket.h"
#include "net/socket/stream_socket.h"
#include "net/socket/transport_client_socket.h"
#include "net/ssl/ssl_config.h"
#include "net/traffic_annotation/network_traffic_annotation.h"
#include "net/url_request/url_request_context.h"
#include "net/url_request/url_request_context_builder.h"
#include "url/scheme_host_port.h"

namespace airside::server {

namespace {

constexpr base::TimeDelta kTimeout = base::Seconds(20);
constexpr int kBufferSize = 64 * 1024;

constexpr net::NetworkTrafficAnnotationTag kAnnotation =
    net::DefineNetworkTrafficAnnotation("airside_relay_tunnel", R"(
      semantics {
        sender: "airside share links"
        description:
          "The tunnel from the server to the person's relay, as a "
          "WebSocket over TLS, which brings the browsers that open share "
          "links to this server."
        trigger: "Sharing is set up (Airside > Settings > Sharing)."
        data: "The relay protocol's frames: share links' encrypted bytes."
        destination: OTHER
        destination_other: "The person's relay."
      }
      policy {
        cookies_allowed: NO
        setting: "Airside > Settings > Sharing."
        policy_exception_justification: "Not a browser feature."
      })");

}  // namespace

// One connection: resolve, connect, TLS, then bytes both ways between it
// and the local end of a socket pair. Removes itself (through its dialer)
// when either end ends.
class TlsDialer::Pipe {
 public:
  Pipe(TlsDialer* dialer, std::string host, int port, Done done)
      : dialer_(dialer),
        host_(std::move(host)),
        port_(port),
        done_(std::move(done)) {}
  ~Pipe() {
    if (done_) {
      std::move(done_).Run(base::ScopedFD(), "stopped");
    }
  }

  void Start() {
    timeout_.Start(FROM_HERE, kTimeout,
                   base::BindOnce(&Pipe::Fail, weak_factory_.GetWeakPtr(),
                                  "no answer from " + host_));
    resolve_ = dialer_->context_->host_resolver()->CreateRequest(
        url::SchemeHostPort("https", host_, static_cast<uint16_t>(port_)),
        net::NetworkAnonymizationKey(), net::handles::kInvalidNetworkHandle,
        net::NetLogWithSource(), std::nullopt);
    const int result = resolve_->Start(
        base::BindOnce(&Pipe::OnResolved, weak_factory_.GetWeakPtr()));
    if (result != net::ERR_IO_PENDING) {
      OnResolved(result);
    }
  }

 private:
  void OnResolved(int result) {
    if (result != net::OK || resolve_->GetAddressResults().empty()) {
      Fail("can't find " + host_ + ": " + net::ErrorToShortString(result));
      return;
    }
    const net::AddressList addresses = resolve_->GetAddressResults();
    resolve_.reset();
    tcp_ = net::ClientSocketFactory::GetDefaultFactory()
               ->CreateTransportClientSocket(
                   addresses, net::handles::kInvalidNetworkHandle, nullptr,
                   nullptr, nullptr, net::NetLogSource());
    const int connect = tcp_->Connect(
        base::BindOnce(&Pipe::OnTcpConnected, weak_factory_.GetWeakPtr()));
    if (connect != net::ERR_IO_PENDING) {
      OnTcpConnected(connect);
    }
  }

  void OnTcpConnected(int result) {
    if (result != net::OK) {
      Fail("can't connect to " + host_ + ":" + std::to_string(port_) + ": " +
           net::ErrorToShortString(result));
      return;
    }
    // TLS over the connected socket.
    tls_ = net::ClientSocketFactory::GetDefaultFactory()->CreateSSLClientSocket(
        dialer_->ssl_context_.get(), std::move(tcp_),
        net::HostPortPair(host_, static_cast<uint16_t>(port_)),
        net::SSLConfig());
    const int handshake = tls_->Connect(
        base::BindOnce(&Pipe::OnConnected, weak_factory_.GetWeakPtr()));
    if (handshake != net::ERR_IO_PENDING) {
      OnConnected(handshake);
    }
  }

  void OnConnected(int result) {
    if (result != net::OK) {
      Fail("TLS with " + host_ + " failed: " +
           net::ErrorToShortString(result));
      return;
    }
    std::array<int, 2> pair = {-1, -1};
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, pair.data()) != 0) {
      Fail("socketpair failed");
      return;
    }
    local_ = std::make_unique<net::SocketPosix>();
    if (local_->AdoptConnectedSocket(pair[0], net::SockaddrStorage()) !=
        net::OK) {
      close(pair[1]);
      Fail("can't use a socket pair");
      return;
    }
    timeout_.Stop();
    std::move(done_).Run(base::ScopedFD(pair[1]), std::string());
    from_remote_ = base::MakeRefCounted<net::IOBufferWithSize>(kBufferSize);
    from_local_ = base::MakeRefCounted<net::IOBufferWithSize>(kBufferSize);
    PumpRemote();
    if (!ended_) {
      PumpLocal();
    }
  }

  void Fail(std::string error) {
    if (done_) {
      std::move(done_).Run(base::ScopedFD(), std::move(error));
    }
    End();
  }

  // Gone at the next turn of the loop (its callers may still be running).
  void End() {
    if (ended_) {
      return;
    }
    ended_ = true;
    base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
        FROM_HERE, base::BindOnce(&TlsDialer::Remove,
                                  dialer_->weak_factory_.GetWeakPtr(), this));
  }

  // The relay → the local socket.
  void PumpRemote() {
    while (!ended_) {
      if (to_local_) {
        const int result = local_->Write(
            to_local_.get(), to_local_->BytesRemaining(),
            base::BindOnce(&Pipe::OnLocalWritten, weak_factory_.GetWeakPtr()),
            kAnnotation);
        if (result == net::ERR_IO_PENDING || !LocalWritten(result)) {
          return;
        }
        continue;
      }
      const int result = tls_->Read(
          from_remote_.get(), kBufferSize,
          base::BindOnce(&Pipe::OnRemoteRead, weak_factory_.GetWeakPtr()));
      if (result == net::ERR_IO_PENDING || !RemoteRead(result)) {
        return;
      }
    }
  }
  void OnRemoteRead(int result) {
    if (RemoteRead(result)) {
      PumpRemote();
    }
  }
  bool RemoteRead(int result) {
    if (result <= 0) {
      End();
      return false;
    }
    to_local_ =
        base::MakeRefCounted<net::DrainableIOBuffer>(from_remote_, result);
    return true;
  }
  void OnLocalWritten(int result) {
    if (LocalWritten(result)) {
      PumpRemote();
    }
  }
  bool LocalWritten(int result) {
    if (result < 0) {
      End();
      return false;
    }
    to_local_->DidConsume(result);
    if (to_local_->BytesRemaining() == 0) {
      to_local_.reset();
    }
    return true;
  }

  // The local socket → the relay.
  void PumpLocal() {
    while (!ended_) {
      if (to_remote_) {
        const int result = tls_->Write(
            to_remote_.get(), to_remote_->BytesRemaining(),
            base::BindOnce(&Pipe::OnRemoteWritten, weak_factory_.GetWeakPtr()),
            kAnnotation);
        if (result == net::ERR_IO_PENDING || !RemoteWritten(result)) {
          return;
        }
        continue;
      }
      const int result = local_->Read(
          from_local_.get(), kBufferSize,
          base::BindOnce(&Pipe::OnLocalRead, weak_factory_.GetWeakPtr()));
      if (result == net::ERR_IO_PENDING || !LocalRead(result)) {
        return;
      }
    }
  }
  void OnLocalRead(int result) {
    if (LocalRead(result)) {
      PumpLocal();
    }
  }
  bool LocalRead(int result) {
    if (result <= 0) {
      End();
      return false;
    }
    to_remote_ =
        base::MakeRefCounted<net::DrainableIOBuffer>(from_local_, result);
    return true;
  }
  void OnRemoteWritten(int result) {
    if (RemoteWritten(result)) {
      PumpLocal();
    }
  }
  bool RemoteWritten(int result) {
    if (result < 0) {
      End();
      return false;
    }
    to_remote_->DidConsume(result);
    if (to_remote_->BytesRemaining() == 0) {
      to_remote_.reset();
    }
    return true;
  }

  const raw_ptr<TlsDialer> dialer_;
  const std::string host_;
  const int port_;
  Done done_;
  bool ended_ = false;
  base::OneShotTimer timeout_;
  std::unique_ptr<net::HostResolver::ResolveHostRequest> resolve_;
  std::unique_ptr<net::TransportClientSocket> tcp_;
  std::unique_ptr<net::StreamSocket> tls_;
  std::unique_ptr<net::SocketPosix> local_;
  scoped_refptr<net::IOBufferWithSize> from_remote_;
  scoped_refptr<net::IOBufferWithSize> from_local_;
  scoped_refptr<net::DrainableIOBuffer> to_local_;
  scoped_refptr<net::DrainableIOBuffer> to_remote_;
  base::WeakPtrFactory<Pipe> weak_factory_{this};
};

TlsDialer::TlsDialer() {
  net::URLRequestContextBuilder builder;
  builder.set_user_agent("Airside (relay tunnel)");
  builder.DisableHttpCache();
  builder.set_proxy_config_service(
      std::make_unique<net::ProxyConfigServiceFixed>(
          net::ProxyConfigWithAnnotation::CreateDirect()));
  context_ = builder.Build();
  ssl_context_ = std::make_unique<net::SSLClientContext>(
      context_->ssl_config_service(), context_->cert_verifier(),
      context_->transport_security_state(), nullptr, nullptr);
}

TlsDialer::~TlsDialer() {
  // The sockets point at the contexts: they go first.
  pipes_.clear();
}

void TlsDialer::Dial(std::string host, int port, Done done) {
  auto pipe =
      std::make_unique<Pipe>(this, std::move(host), port, std::move(done));
  Pipe* raw = pipe.get();
  pipes_[raw] = std::move(pipe);
  raw->Start();
}

void TlsDialer::Remove(Pipe* pipe) {
  pipes_.erase(pipe);
}

}  // namespace airside::server
