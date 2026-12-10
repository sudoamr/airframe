#ifndef AIRSIDE_BROWSER_NETWORK_PROXY_H_
#define AIRSIDE_BROWSER_NETWORK_PROXY_H_

#include <map>
#include <memory>
#include <string>
#include <vector>

#include "base/memory/raw_ptr.h"
#include "base/memory/weak_ptr.h"
#include "content/public/browser/content_browser_client.h"
#include "content/public/browser/frame_tree_node_id.h"
#include "mojo/public/cpp/bindings/pending_receiver.h"
#include "mojo/public/cpp/bindings/pending_remote.h"
#include "mojo/public/cpp/bindings/receiver.h"
#include "mojo/public/cpp/bindings/receiver_set.h"
#include "mojo/public/cpp/bindings/remote.h"
#include "net/base/ip_endpoint.h"
#include "services/network/public/mojom/network_context.mojom.h"
#include "services/network/public/mojom/url_loader_factory.mojom.h"
#include "url/origin.h"

namespace content {
class BrowserContext;
class RenderFrameHost;
}  // namespace content

namespace network {
class URLLoaderFactoryBuilder;
}  // namespace network

namespace airframe {

class ProxyLoader;
class TabNetwork;

// A request or WebSocket of a profile's that may have a connection out on
// its route. When the profile's proxy changes (Profile::SetProxy), each one
// still on the network drops it, as when a network goes away (Chrome's
// ERR_NETWORK_CHANGED; a WebSocket closes with 1006), so nothing goes on
// over the old route.
class RouteUser {
 public:
  explicit RouteUser(content::BrowserContext* context);
  RouteUser(const RouteUser&) = delete;
  RouteUser& operator=(const RouteUser&) = delete;
  virtual ~RouteUser();

  // Every one of `context`'s drops its connection now.
  static void DropAll(content::BrowserContext* context);

 protected:
  // Drops its connection, if it has one out.
  virtual void DropRoute() = 0;

 private:
  const raw_ptr<content::BrowserContext> context_;
};

// Whose requests a factory carries: a frame's (and its dedicated workers'),
// or a shared or service worker's, found by its process and origin.
struct ProxyTarget {
  ProxyTarget();
  ProxyTarget(const ProxyTarget&);
  ProxyTarget& operator=(const ProxyTarget&);
  ~ProxyTarget();

  content::FrameTreeNodeId frame;  // valid for frames and dedicated workers
  bool main_frame = false;
  std::string worker;  // "", "dedicated", "shared" or "service"
  raw_ptr<content::BrowserContext> context = nullptr;
  int process_id = -1;
  url::Origin initiator;

  // The tabs its requests are for: one for a frame; for a shared or
  // service worker, the tabs it serves (several: none of them can tell
  // whose a request is).
  std::vector<base::WeakPtr<TabNetwork>> Tabs() const;
};

// Network debugging sits between a tab's pages and the network service, as
// Chrome's webRequest does for extensions (a URLLoaderFactory proxy from
// ContentBrowserClient::WillCreateURLLoaderFactory, and its header client
// for what the network stack adds below: cookies, the headers as sent and
// received). The page sees nothing but the outcome: requests that no rule
// or breakpoint touches go to the network unchanged, through the HTTP cache,
// CORS and Chrome's TLS as before.
class ProxyFactory : public network::mojom::URLLoaderFactory,
                     public network::mojom::TrustedURLLoaderHeaderClient {
 public:
  // From BrowserClient::WillCreateURLLoaderFactory: proxies the factory
  // if it is a page's or a worker's (not downloads, DevTools...).
  static void MaybeProxy(
      content::BrowserContext* context,
      content::RenderFrameHost* frame,
      int render_process_id,
      content::ContentBrowserClient::URLLoaderFactoryType type,
      const url::Origin& request_initiator,
      network::URLLoaderFactoryBuilder& factory_builder,
      mojo::PendingRemote<network::mojom::TrustedURLLoaderHeaderClient>*
          header_client,
      bool is_for_network_service);
  // `context` is going (Profile's destructor): its factories close now, with
  // their loaders. A factory lives as long as its pipes, and a renderer can
  // still be sending on them (a worker's requests) after its profile is
  // gone; a factory must never look up a profile that's gone.
  static void CloseAll(content::BrowserContext* context);

  ProxyFactory(const ProxyFactory&) = delete;
  ProxyFactory& operator=(const ProxyFactory&) = delete;
  ~ProxyFactory() override;

  const ProxyTarget& target() const { return target_; }
  network::mojom::URLLoaderFactory* network_factory() {
    return network_factory_.get();
  }
  bool has_header_client() const { return header_receiver_.is_bound(); }
  // A loader that will get its header client by this id.
  void ExpectHeaderClient(int32_t request_id, ProxyLoader* loader);
  // The loader is done; it goes (soon).
  void LoaderDone(ProxyLoader* loader);

  // network::mojom::URLLoaderFactory:
  void CreateLoaderAndStart(
      mojo::PendingReceiver<network::mojom::URLLoader> loader,
      int32_t request_id,
      uint32_t options,
      const network::ResourceRequest& request,
      mojo::PendingRemote<network::mojom::URLLoaderClient> client,
      const net::MutableNetworkTrafficAnnotationTag& traffic_annotation)
      override;
  void Clone(
      mojo::PendingReceiver<network::mojom::URLLoaderFactory> receiver) override;

  // network::mojom::TrustedURLLoaderHeaderClient:
  void OnLoaderCreated(
      int32_t request_id,
      mojo::PendingReceiver<network::mojom::TrustedHeaderClient> receiver)
      override;
  void OnLoaderForCorsPreflightCreated(
      const network::ResourceRequest& request,
      mojo::PendingReceiver<network::mojom::TrustedHeaderClient> receiver)
      override;
  // Nothing to do: the request's own loader has its remote endpoint.
  void OnLoaderFailedWithRemoteEndpoint(
      int32_t request_id,
      const net::IPEndPoint& remote_endpoint) override {}

 private:
  class Preflight;

  ProxyFactory(ProxyTarget target,
               bool browser_request_ids,
               mojo::PendingReceiver<network::mojom::URLLoaderFactory> receiver,
               mojo::PendingRemote<network::mojom::URLLoaderFactory> network);
  void OnDisconnect();
  void PreflightDone(Preflight* preflight);
  void MaybeDelete();
  // Closes its pipes and goes (soon), with its loaders.
  void Close();

  const ProxyTarget target_;
  // Navigations and other browser-made requests keep their ids (content
  // matches them, e.g. for sign-in prompts); a renderer's get unique ones,
  // as webRequest's proxy does.
  const bool browser_request_ids_;
  mojo::ReceiverSet<network::mojom::URLLoaderFactory> receivers_;
  mojo::Remote<network::mojom::URLLoaderFactory> network_factory_;
  mojo::Receiver<network::mojom::TrustedURLLoaderHeaderClient> header_receiver_{
      this};
  std::map<ProxyLoader*, std::unique_ptr<ProxyLoader>> loaders_;
  std::map<int32_t, base::WeakPtr<ProxyLoader>> by_request_id_;
  std::map<Preflight*, std::unique_ptr<Preflight>> preflights_;
  bool deleting_ = false;
  base::WeakPtrFactory<ProxyFactory> weak_factory_{this};
};

// WebSockets of a tab's frames, from ContentBrowserClient::CreateWebSocket:
// logged with their frames, and held, blocked or failed by the tab's rules
// and breakpoints (web_socket_proxy.cc).
bool WillProxyWebSocket(content::RenderFrameHost* frame);
void ProxyWebSocket(
    content::RenderFrameHost* frame,
    content::ContentBrowserClient::WebSocketFactory factory,
    const GURL& url,
    const std::optional<std::string>& user_agent,
    mojo::PendingRemote<network::mojom::WebSocketHandshakeClient>
        handshake_client);

}  // namespace airframe

#endif  // AIRSIDE_BROWSER_NETWORK_PROXY_H_
