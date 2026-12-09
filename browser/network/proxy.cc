#include "airside/browser/network/proxy.h"

#include <algorithm>
#include <optional>
#include <set>
#include <utility>

#include "base/functional/bind.h"
#include "base/no_destructor.h"
#include "base/strings/string_split.h"
#include "base/strings/string_util.h"
#include "base/task/sequenced_task_runner.h"
#include "base/time/time.h"
#include "content/public/browser/browser_context.h"
#include "content/public/browser/render_frame_host.h"
#include "content/public/browser/service_worker_context.h"
#include "content/public/browser/service_worker_running_info.h"
#include "content/public/browser/shared_worker_service.h"
#include "content/public/browser/storage_partition.h"
#include "content/public/browser/web_contents.h"
#include "mojo/public/cpp/bindings/receiver.h"
#include "net/base/load_flags.h"
#include "net/base/net_errors.h"
#include "net/http/http_connection_info.h"
#include "net/http/http_request_headers.h"
#include "net/http/http_response_headers.h"
#include "net/http/http_status_code.h"
#include "net/http/http_util.h"
#include "net/url_request/redirect_info.h"
#include "services/network/public/cpp/parsed_headers.h"
#include "services/network/public/cpp/resource_request.h"
#include "services/network/public/cpp/url_loader_completion_status.h"
#include "services/network/public/cpp/url_loader_factory_builder.h"
#include "services/network/public/mojom/early_hints.mojom.h"
#include "services/network/public/mojom/url_loader.mojom.h"
#include "services/network/public/mojom/url_response_head.mojom.h"
#include "airside/browser/network/body_pump.h"
#include "airside/browser/network/edits.h"
#include "airside/browser/network/shared_workers.h"
#include "airside/browser/profile.h"
#include "airside/browser/network/tab_network.h"
#include "airside/browser/tab.h"
#include "third_party/blink/public/common/tokens/tokens.h"
#include "third_party/blink/public/mojom/loader/resource_load_info.mojom-shared.h"

namespace airframe {

namespace {

// Bodies an edit or a breakpoint needs whole; bigger ones go through as
// they are.
constexpr size_t kMaxEditableBody = 32 * 1024 * 1024;

base::DictValue HeadersJson(const net::HttpRequestHeaders& headers) {
  base::DictValue dict;
  for (const auto& [name, value] : headers.GetHeaderVector()) {
    dict.Set(name, value);
  }
  return dict;
}

base::DictValue HeadersJson(const net::HttpResponseHeaders& headers) {
  base::DictValue dict;
  size_t iter = 0;
  std::string name;
  std::string value;
  while (headers.EnumerateHeaderLines(&iter, &name, &value)) {
    if (const std::string* earlier = dict.FindString(name)) {
      value = *earlier + "\n" + value;  // as DevTools shows Set-Cookie
    }
    dict.Set(name, value);
  }
  return dict;
}

double Ms(base::TimeTicks from, base::TimeTicks to) {
  return (from.is_null() || to.is_null())
             ? -1
             : std::round((to - from).InMillisecondsF() * 10) / 10;
}

// What the request's load cost, as DevTools' timing shows it (ms).
base::DictValue TimingJson(const net::LoadTimingInfo& timing) {
  base::DictValue json;
  const base::TimeTicks start = timing.request_start;
  auto add = [&](const char* name, base::TimeTicks a, base::TimeTicks b) {
    if (!a.is_null() && !b.is_null()) {
      json.Set(name, Ms(a, b));
    }
  };
  add("dns", timing.connect_timing.domain_lookup_start,
      timing.connect_timing.domain_lookup_end);
  add("connect", timing.connect_timing.connect_start,
      timing.connect_timing.connect_end);
  add("ssl", timing.connect_timing.ssl_start, timing.connect_timing.ssl_end);
  add("send", timing.send_start, timing.send_end);
  add("wait", timing.send_end, timing.receive_headers_end);
  add("headers", start, timing.receive_headers_end);
  if (timing.socket_reused) {
    json.Set("socket_reused", true);
  }
  return json;
}

// The fetch response type CORS would give a response made here (a mock).
network::mojom::FetchResponseType ResponseTypeFor(
    const network::ResourceRequest& request) {
  using Mode = network::mojom::RequestMode;
  if (request.mode == Mode::kNavigate || request.mode == Mode::kSameOrigin ||
      !request.request_initiator ||
      request.request_initiator->IsSameOriginWith(request.url)) {
    return network::mojom::FetchResponseType::kBasic;
  }
  if (request.mode == Mode::kNoCors) {
    return network::mojom::FetchResponseType::kOpaque;
  }
  return network::mojom::FetchResponseType::kCors;
}

// The bytes of a request body, if it is bytes only (forms, fetch() with a
// string or buffer); nullopt for files, blobs and streams.
std::optional<std::string> BodyBytes(const network::ResourceRequestBody* body) {
  if (!body) {
    return std::nullopt;
  }
  std::string bytes;
  for (const network::DataElement& element : *body->elements()) {
    if (element.type() != network::DataElement::Tag::kBytes) {
      return std::nullopt;
    }
    bytes.append(element.As<network::DataElementBytes>().AsStringPiece());
  }
  return bytes;
}

std::string MimeTypeOf(const net::HttpRequestHeaders& headers) {
  return headers.GetHeader(net::HttpRequestHeaders::kContentType)
      .value_or(std::string());
}

// Chrome's console line for a failed load (DevTools shows it from the
// network log; here it comes with the console's messages).
base::DictValue FailedLoadMessage(const GURL& url,
                                  int status,
                                  const std::string& status_text,
                                  int net_error) {
  std::string text = "Failed to load resource: ";
  if (status) {
    text += "the server responded with a status of " +
            base::NumberToString(status) + " (" + status_text + ")";
  } else {
    text += "net::" + net::ErrorToShortString(net_error);
  }
  return base::DictValue()
      .Set("type", "console.message")
      .Set("level", "error")
      .Set("kind", "network")
      .Set("text", text)
      .Set("source", url.spec())
      .Set("time", base::Time::Now().InSecondsFSinceUnixEpoch());
}

// Every tab's frames, for the workers' lookups.
std::vector<Tab*> TabsIn(content::BrowserContext* context) {
  std::vector<Tab*> tabs;
  for (TabNetwork* network : TabNetwork::All()) {
    if (network->tab()->contents()->GetBrowserContext() == context) {
      tabs.push_back(network->tab());
    }
  }
  return tabs;
}

std::set<ProxyFactory*>& Factories() {
  static base::NoDestructor<std::set<ProxyFactory*>> factories;
  return *factories;
}

std::set<RouteUser*>& RouteUsers() {
  static base::NoDestructor<std::set<RouteUser*>> users;
  return *users;
}

}  // namespace

// ---- RouteUser -------------------------------------------------------------------

RouteUser::RouteUser(content::BrowserContext* context) : context_(context) {
  RouteUsers().insert(this);
}

RouteUser::~RouteUser() {
  RouteUsers().erase(this);
}

// static
void RouteUser::DropAll(content::BrowserContext* context) {
  std::vector<RouteUser*> users;
  for (RouteUser* user : RouteUsers()) {
    if (user->context_ == context) {
      users.push_back(user);
    }
  }
  for (RouteUser* user : users) {
    // One dropping may end another (a loader and its factory).
    if (RouteUsers().contains(user)) {
      user->DropRoute();
    }
  }
}

// ---- ProxyTarget ---------------------------------------------------------------

ProxyTarget::ProxyTarget() = default;
ProxyTarget::ProxyTarget(const ProxyTarget&) = default;
ProxyTarget& ProxyTarget::operator=(const ProxyTarget&) = default;
ProxyTarget::~ProxyTarget() = default;

std::vector<base::WeakPtr<TabNetwork>> ProxyTarget::Tabs() const {
  std::vector<base::WeakPtr<TabNetwork>> tabs;
  auto add = [&](content::WebContents* contents) {
    Tab* tab = Tab::FromWebContents(contents);
    if (tab && tab->network() &&
        !std::ranges::any_of(tabs, [&](const auto& t) {
          return t.get() == tab->network();
        })) {
      tabs.push_back(tab->network()->GetWeakPtr());
    }
  };
  if (frame) {
    add(content::WebContents::FromFrameTreeNodeId(frame));
    return tabs;
  }
  if (!context) {
    return tabs;
  }
  if (worker == "shared") {
    for (const content::GlobalRenderFrameHostId& id :
         Profile::FromBrowserContext(context)->shared_workers()->ClientsOf(
             process_id, initiator)) {
      add(content::WebContents::FromRenderFrameHost(
          content::RenderFrameHost::FromID(id)));
    }
  } else if (worker == "service") {
    // The tabs with a page in the scope of a service worker of this process
    // and origin: the pages it can serve.
    // Not running yet (its script is being fetched): the tabs with a page
    // of its origin.
    std::vector<GURL> scopes;
    for (const auto& [version, info] : context->GetDefaultStoragePartition()
                                           ->GetServiceWorkerContext()
                                           ->GetRunningServiceWorkerInfos()) {
      if (url::Origin::Create(info.scope) == initiator) {
        scopes.push_back(info.scope);
      }
    }
    for (Tab* tab : TabsIn(context)) {
      bool served = false;
      tab->contents()->ForEachRenderFrameHost(
          [&](content::RenderFrameHost* rfh) {
            const GURL& url = rfh->GetLastCommittedURL();
            if (scopes.empty()) {
              served = served || url::Origin::Create(url) == initiator;
            }
            for (const GURL& scope : scopes) {
              served = served || url.spec().starts_with(scope.spec());
            }
          });
      if (served) {
        add(tab->contents());
      }
    }
  }
  return tabs;
}

// ---- ProxyLoader -----------------------------------------------------------------

// One request through a ProxyFactory: logged, held, edited, mocked or
// failed as the tab's rules and breakpoints say; else passed on as it is.
class ProxyLoader : public network::mojom::URLLoader,
                    public network::mojom::URLLoaderClient,
                    public network::mojom::TrustedHeaderClient,
                    public HeldRequest,
                    public RouteUser {
 public:
  ProxyLoader(ProxyFactory* factory,
              std::vector<base::WeakPtr<TabNetwork>> tabs,
              int32_t network_request_id,
              uint32_t options,
              const network::ResourceRequest& request,
              mojo::PendingReceiver<network::mojom::URLLoader> loader,
              mojo::PendingRemote<network::mojom::URLLoaderClient> client,
              const net::MutableNetworkTrafficAnnotationTag& traffic_annotation)
      : RouteUser(factory->target().context),
        factory_(factory),
        tabs_(std::move(tabs)),
        network_request_id_(network_request_id),
        options_(options),
        request_(request),
        traffic_annotation_(traffic_annotation),
        page_receiver_(this, std::move(loader)),
        page_client_(std::move(client)) {
    page_receiver_.set_disconnect_handler(
        base::BindOnce(&ProxyLoader::OnPageGone, base::Unretained(this)));
  }
  ProxyLoader(const ProxyLoader&) = delete;
  ProxyLoader& operator=(const ProxyLoader&) = delete;
  ~ProxyLoader() override {
    if (TabNetwork* tab = primary(); tab && held_) {
      tab->Unhold(id_);
    }
  }

  base::WeakPtr<ProxyLoader> GetWeakPtr() { return weak_factory_.GetWeakPtr(); }

  void Start() {
    start_ = base::TimeTicks::Now();
    id_ = TabNetwork::NewId("r_");
    type_ = request_.mode == network::mojom::RequestMode::kNavigate
                ? std::string("document")
                : RequestTypeName(request_.resource_type,
                                  static_cast<int>(request_.destination),
                                  request_.is_fetch_like_api);
    if (TabNetwork* tab = primary()) {
      plan_ = tab->PlanFor(request_.url, request_.method, type_);
    }
    base::DictValue request = RequestJson();
    request.Set("time", base::Time::Now().InSecondsFSinceUnixEpoch());
    if (!plan_.rules.empty()) {
      base::ListValue rules;
      for (const std::string& rule : plan_.rules) {
        rules.Append(rule);
      }
      request.Set("rules", std::move(rules));
    }
    if (std::optional<std::string> body = BodyBytes(request_.request_body.get())) {
      request.Set("body_size", static_cast<int>(body->size()));
      for (const auto& tab : tabs_) {
        if (tab) {
          tab->SetBody(id_, /*request=*/true, *body, MimeTypeOf(request_.headers));
        }
      }
    }
    Emit(base::DictValue()
             .Set("type", "network.request")
             .Set("request", std::move(request)));
    if (TabNetwork* tab = primary()) {
      if (std::optional<base::TimeDelta> timeout = tab->BreakpointFor(
              request_.url, request_.method, type_, /*response=*/false)) {
        held_ = true;
        tab->Hold(id_, this, *timeout);
        return;
      }
    }
    Proceed(Edits());
  }

  void BindHeaderClient(
      mojo::PendingReceiver<network::mojom::TrustedHeaderClient> receiver) {
    header_client_.reset();
    header_client_.Bind(std::move(receiver));
  }

  // HeldRequest:
  base::DictValue PausedJson() const override {
    base::DictValue json;
    json.Set("id", id_);
    json.Set("stage", head_ ? "response" : "request");
    json.Set("request", RequestJson());
    if (head_ && head_->headers) {
      json.Set("response",
               base::DictValue()
                   .Set("status", head_->headers->response_code())
                   .Set("headers", HeadersJson(*head_->headers))
                   .Set("mime_type", head_->mime_type)
                   .Set("size", static_cast<int>(held_body_.size())));
    }
    return json;
  }

  void Resume(Edits edits, const std::string& by) override {
    held_ = false;
    if (head_) {
      // The response stage: the page gets it now, edited.
      NetworkPlan plan;
      plan.Add(edits);
      if (plan.request.fails()) {
        FailWith(plan.request.net_error(), plan.request.block);
        return;
      }
      Edits response = std::move(plan_.response);
      response.Merge(plan.response);
      Deliver(std::move(held_body_), response, /*rest=*/{});
      return;
    }
    Proceed(std::move(edits));
  }

  // network::mojom::URLLoader:
  void FollowRedirect(
      network::HttpRequestHeadersUpdateParams headers_update_params,
      const std::optional<GURL>& new_url) override {
    if (network_loader_) {
      network_loader_->FollowRedirect(std::move(headers_update_params),
                                      new_url);
    }
  }
  void SetPriority(net::RequestPriority priority,
                   int32_t intra_priority_value) override {
    priority_ = std::make_pair(priority, intra_priority_value);
    if (network_loader_) {
      network_loader_->SetPriority(priority, intra_priority_value);
    }
  }

  // network::mojom::URLLoaderClient:
  void OnReceiveEarlyHints(network::mojom::EarlyHintsPtr early_hints) override {
    page_client_->OnReceiveEarlyHints(std::move(early_hints));
  }

  void OnReceiveResponse(
      network::mojom::URLResponseHeadPtr head,
      mojo::ScopedDataPipeConsumerHandle body,
      std::optional<mojo_base::BigBuffer> cached_metadata) override {
    cached_metadata_ = std::move(cached_metadata);
    TabNetwork* tab = primary();
    const bool hold =
        tab && tab->BreakpointFor(request_.url, request_.method, type_,
                                  /*response=*/true);
    const bool edit_body =
        plan_.response.edits_response_body() ||
        (plan_.response.edits_response_head() && !head_edited_below_);
    if (!hold && !edit_body) {
      // As it is, its body kept on the way.
      EmitResponse(*head, /*edited=*/head_edited_below_);
      PassOn(std::move(head), std::move(body), std::string());
      return;
    }
    head_ = std::move(head);
    if (!body) {
      OnBodyRead(hold, std::string(), {});
      return;
    }
    reader_ = std::make_unique<BodyReader>(
        std::move(body), kMaxEditableBody,
        base::BindOnce(&ProxyLoader::OnBodyRead, base::Unretained(this), hold));
  }

  void OnReceiveRedirect(const net::RedirectInfo& redirect_info,
                         network::mojom::URLResponseHeadPtr head) override {
    base::DictValue event;
    event.Set("type", "network.redirect");
    event.Set("id", id_);
    event.Set("url", redirect_info.new_url.spec());
    event.Set("status", redirect_info.status_code);
    if (head->headers) {
      event.Set("headers", HeadersJson(*head->headers));
    }
    Emit(std::move(event));
    request_.url = redirect_info.new_url;
    request_.method = redirect_info.new_method;
    received_headers_.clear();
    page_client_->OnReceiveRedirect(redirect_info, std::move(head));
  }

  void OnUploadProgress(int64_t current_position,
                        int64_t total_size,
                        OnUploadProgressCallback callback) override {
    page_client_->OnUploadProgress(current_position, total_size,
                                   std::move(callback));
  }

  void OnTransferSizeUpdated(int32_t transfer_size_diff) override {
    page_client_->OnTransferSizeUpdated(transfer_size_diff);
  }

  void OnComplete(const network::URLLoaderCompletionStatus& status) override {
    if (!delivered_ && (head_ || reader_)) {
      pending_complete_ = status;  // after the page has the response
      return;
    }
    Complete(status);
  }

  // network::mojom::TrustedHeaderClient:
  void OnBeforeSendHeaders(const GURL& url,
                           const net::HttpRequestHeaders& headers,
                           OnBeforeSendHeadersCallback callback) override {
    std::optional<net::HttpRequestHeaders> edited;
    if (plan_.request.edits_request_headers()) {
      edited = headers;
      plan_.request.EditRequestHeaders(*edited);
    }
    // The headers as they leave: cookies and all.
    Emit(base::DictValue()
             .Set("type", "network.sent")
             .Set("id", id_)
             .Set("headers", HeadersJson(edited ? *edited : headers)));
    std::move(callback).Run(net::OK, edited, std::nullopt);
  }

  void OnHeadersReceived(const std::string& headers,
                         const net::IPEndPoint& remote_endpoint,
                         const std::optional<net::SSLInfo>& ssl_info,
                         OnHeadersReceivedCallback callback) override {
    received_headers_ = headers;
    // A rule's status and headers go in here, below CORS and the cache, as
    // if the server had sent them (not on redirects: they go on).
    auto original = base::MakeRefCounted<net::HttpResponseHeaders>(headers);
    std::string location;
    if (!plan_.response.edits_response_head() ||
        original->IsRedirect(&location)) {
      std::move(callback).Run(net::OK, std::nullopt, std::nullopt);
      return;
    }
    scoped_refptr<net::HttpResponseHeaders> edited =
        plan_.response.EditResponseHeaders(*original);
    head_edited_below_ = true;
    std::move(callback).Run(net::OK, edited->raw_headers(), std::nullopt);
  }

 private:
  // The tab whose rules apply: the only one (a worker serving several tabs
  // can't tell whose a request is, so none of their rules apply).
  TabNetwork* primary() const {
    return tabs_.size() == 1 ? tabs_[0].get() : nullptr;
  }

  void Emit(base::DictValue event) {
    for (const auto& tab : tabs_) {
      if (tab) {
        tab->Emit(event.Clone());
      }
    }
  }

  base::DictValue RequestJson() const {
    const ProxyTarget& target = factory_->target();
    base::DictValue json;
    json.Set("id", id_);
    json.Set("url", request_.url.spec());
    json.Set("method", request_.method);
    json.Set("type", type_);
    if (request_.request_initiator) {
      json.Set("initiator", request_.request_initiator->Serialize());
    }
    if (request_.referrer.is_valid()) {
      json.Set("referrer", request_.referrer.spec());
    }
    if (!target.worker.empty()) {
      json.Set("worker", target.worker);
    } else if (target.frame) {
      json.Set("frame", target.main_frame ? "main" : "sub");
    }
    if (tabs_.size() > 1) {
      json.Set("shared", true);  // a worker's, for several tabs
    }
    if (request_.keepalive) {
      json.Set("keepalive", true);
    }
    json.Set("headers", HeadersJson(request_.headers));
    return json;
  }

  void Proceed(Edits extra) {
    plan_.Add(extra);
    Edits& request = plan_.request;
    if (request.fails()) {
      FailWith(request.net_error(), request.block);
      return;
    }
    if (plan_.response.mock()) {
      Fulfill(plan_.response);
      return;
    }
    if (request.url) {
      request_.url = *request.url;
    }
    if (request.method) {
      request_.method = *request.method;
    }
    if (request.edits_request_body()) {
      std::string body = request.EditBody(
          BodyBytes(request_.request_body.get()).value_or(std::string()));
      request_.request_body = network::ResourceRequestBody::CreateFromCopyOfBytes(
          base::as_byte_span(body));
      for (const auto& tab : tabs_) {
        if (tab) {
          tab->SetBody(id_, /*request=*/true, body,
                       MimeTypeOf(request_.headers));
        }
      }
    }
    if (TabNetwork* tab = primary(); tab && !request.throttle.empty()) {
      // Chrome's network conditions, as DevTools sets them, for this
      // request.
      request_.throttling_profile_id = tab->ThrottleToken(request.throttle);
    }
    uses_header_client_ = factory_->has_header_client() &&
                          request_.url.SchemeIsHTTPOrHTTPS();
    if (!uses_header_client_ && request.edits_request_headers()) {
      request.EditRequestHeaders(request_.headers);  // no lower place for it
    }
    uint32_t options = options_;
    if (uses_header_client_) {
      options |= network::mojom::kURLLoadOptionUseHeaderClient;
      factory_->ExpectHeaderClient(network_request_id_, this);
    }
    factory_->network_factory()->CreateLoaderAndStart(
        network_loader_.BindNewPipeAndPassReceiver(), network_request_id_,
        options, request_, network_client_.BindNewPipeAndPassRemote(),
        traffic_annotation_);
    network_client_.set_disconnect_handler(
        base::BindOnce(&ProxyLoader::OnNetworkGone, base::Unretained(this)));
    if (priority_) {
      network_loader_->SetPriority(priority_->first, priority_->second);
    }
  }

  void EmitResponse(const network::mojom::URLResponseHead& head, bool edited) {
    base::DictValue event;
    event.Set("type", "network.response");
    event.Set("id", id_);
    const net::HttpResponseHeaders* headers = head.headers.get();
    // The headers as received (Set-Cookie too), unless edited on the way.
    scoped_refptr<net::HttpResponseHeaders> raw;
    if (!received_headers_.empty() && !edited) {
      raw = base::MakeRefCounted<net::HttpResponseHeaders>(received_headers_);
      headers = raw.get();
    }
    const int status = headers ? headers->response_code() : 0;
    if (headers) {
      event.Set("status", status);
      event.Set("status_text", headers->GetStatusText());
      event.Set("headers", HeadersJson(*headers));
    }
    event.Set("mime_type", head.mime_type);
    event.Set("protocol",
              !head.alpn_negotiated_protocol.empty() &&
                      head.alpn_negotiated_protocol != "unknown"
                  ? head.alpn_negotiated_protocol
                  : std::string(net::HttpConnectionInfoToString(
                        head.connection_info)));
    if (head.remote_endpoint.address().IsValid()) {
      event.Set("remote", head.remote_endpoint.ToString());
    }
    if (head.was_fetched_via_cache) {
      event.Set("cached", true);
    }
    if (head.was_fetched_via_service_worker) {
      event.Set("service_worker", true);
    }
    event.Set("timing", TimingJson(head.load_timing));
    if (edited) {
      event.Set("edited", true);
    }
    Emit(std::move(event));
    // Chrome's console says nothing of a missing favicon.
    if (status >= 400 && !request_.is_favicon &&
        request_.resource_type !=
            static_cast<int>(blink::mojom::ResourceType::kFavicon)) {
      Emit(FailedLoadMessage(request_.url, status,
                             headers ? headers->GetStatusText() : "", 0));
    }
  }

  // The response to the page, with its body pumped through and kept.
  void PassOn(network::mojom::URLResponseHeadPtr head,
              mojo::ScopedDataPipeConsumerHandle body,
              std::string prefix) {
    delivered_ = true;
    if (!body && prefix.empty()) {
      page_client_->OnReceiveResponse(std::move(head), {},
                                      std::move(cached_metadata_));
      return;
    }
    mojo::ScopedDataPipeProducerHandle producer;
    mojo::ScopedDataPipeConsumerHandle consumer;
    if (mojo::CreateDataPipe(BodyPipeSize(), producer, consumer) !=
        MOJO_RESULT_OK) {
      Complete(network::URLLoaderCompletionStatus(net::ERR_INSUFFICIENT_RESOURCES));
      return;
    }
    const std::string mime_type = head->mime_type;
    for (const auto& tab : tabs_) {
      if (tab) {
        tab->SetBody(id_, /*request=*/false, prefix, mime_type);
      }
    }
    pumping_ = true;
    pump_ = std::make_unique<BodyPump>(
        std::move(body), std::move(producer), std::move(prefix),
        base::BindRepeating(
            [](std::vector<base::WeakPtr<TabNetwork>> tabs, std::string id,
               std::string mime, base::span<const uint8_t> chunk) {
              for (const auto& tab : tabs) {
                if (tab) {
                  tab->AppendBody(id, /*request=*/false, chunk, mime);
                }
              }
            },
            tabs_, id_, mime_type),
        base::BindOnce(&ProxyLoader::OnPumped, base::Unretained(this)));
    page_client_->OnReceiveResponse(std::move(head), std::move(consumer),
                                    std::move(cached_metadata_));
  }

  void OnPumped() {
    pumping_ = false;
    MaybeDone();
  }

  void OnBodyRead(bool hold,
                  std::string body,
                  mojo::ScopedDataPipeConsumerHandle rest) {
    reader_.reset();
    if (rest) {
      // Too big to hold or edit: it goes on as it is.
      EmitResponse(*head_, head_edited_below_);
      PassOn(std::move(head_), std::move(rest), std::move(body));
      FlushComplete();
      return;
    }
    if (hold) {
      held_body_ = std::move(body);
      for (const auto& tab : tabs_) {
        if (tab) {
          tab->SetBody(id_, /*request=*/false, held_body_, head_->mime_type);
        }
      }
      held_ = true;
      primary()->Hold(id_, this,
                      *primary()->BreakpointFor(request_.url, request_.method,
                                                type_, /*response=*/true));
      return;
    }
    Edits response = std::move(plan_.response);
    Deliver(std::move(body), response, {});
  }

  // The held or read response to the page, with `edits` made.
  void Deliver(std::string body,
               const Edits& edits,
               mojo::ScopedDataPipeConsumerHandle rest) {
    bool edited = head_edited_below_;
    if (edits.edits_response_head() && !head_edited_below_ && head_->headers) {
      head_->headers = edits.EditResponseHeaders(*head_->headers);
      edited = true;
    }
    if (edits.edits_response_body()) {
      body = edits.EditBody(std::move(body));
      edited = true;
    }
    if (edited && head_->headers) {
      if (head_->headers.get()->HasHeader("Content-Length")) {
        head_->headers->SetHeader("Content-Length",
                                  base::NumberToString(body.size()));
      }
      head_->headers->GetMimeTypeAndCharset(&head_->mime_type, &head_->charset);
      head_->parsed_headers =
          network::PopulateParsedHeaders(head_->headers.get(), request_.url);
      head_->content_length = static_cast<int64_t>(body.size());
      edited_size_ = body.size();
    }
    EmitResponse(*head_, edited);
    delivered_ = true;
    for (const auto& tab : tabs_) {
      if (tab) {
        tab->SetBody(id_, /*request=*/false, body, head_->mime_type);
      }
    }
    page_client_->OnReceiveResponse(std::move(head_), PipeWith(std::move(body)),
                                    std::move(cached_metadata_));
    FlushComplete();
  }

  void FlushComplete() {
    if (pending_complete_) {
      network::URLLoaderCompletionStatus status = *pending_complete_;
      pending_complete_.reset();
      Complete(status);
    }
  }

  // A response made here, without the network.
  void Fulfill(const Edits& edits) {
    std::string body = edits.EditBody(std::string());
    scoped_refptr<net::HttpResponseHeaders> headers =
        MockHeaders(*edits.status, edits.headers, body);
    auto head = network::mojom::URLResponseHead::New();
    const base::TimeTicks now = base::TimeTicks::Now();
    head->request_time = base::Time::Now();
    head->response_time = base::Time::Now();
    head->load_timing.request_start_time = base::Time::Now();
    head->load_timing.request_start = start_;
    head->load_timing.receive_headers_end = now;
    head->request_start = start_;
    head->response_start = now;
    head->headers = headers;
    headers->GetMimeTypeAndCharset(&head->mime_type, &head->charset);
    head->content_length = static_cast<int64_t>(body.size());
    head->encoded_data_length =
        static_cast<int64_t>(headers->raw_headers().size());
    head->encoded_body_length = network::mojom::EncodedBodyLength::New(0u);
    head->parsed_headers =
        network::PopulateParsedHeaders(headers.get(), request_.url);
    head->response_type = ResponseTypeFor(request_);
    if (std::optional<std::string> exposed =
            headers->GetNormalizedHeader("Access-Control-Expose-Headers")) {
      head->cors_exposed_header_names = base::SplitString(
          *exposed, ",", base::TRIM_WHITESPACE, base::SPLIT_WANT_NONEMPTY);
    }
    base::DictValue event;
    event.Set("type", "network.response");
    event.Set("id", id_);
    event.Set("status", *edits.status);
    event.Set("status_text", headers->GetStatusText());
    event.Set("headers", HeadersJson(*headers));
    event.Set("mime_type", head->mime_type);
    event.Set("mocked", true);
    Emit(std::move(event));
    for (const auto& tab : tabs_) {
      if (tab) {
        tab->SetBody(id_, /*request=*/false, body, head->mime_type);
      }
    }
    delivered_ = true;
    const size_t size = body.size();
    page_client_->OnReceiveResponse(std::move(head), PipeWith(std::move(body)),
                                    std::nullopt);
    network::URLLoaderCompletionStatus status(net::OK);
    status.encoded_data_length =
        base::ByteSize(headers->raw_headers().size() + size);
    status.encoded_body_length = base::ByteSize(size);
    status.decoded_body_length = base::ByteSize(size);
    Complete(status);
  }

  void FailWith(int error, bool blocked) {
    network::URLLoaderCompletionStatus status(error);
    if (blocked) {
      status.extended_error_code = 0;
    }
    blocked_ = blocked;
    Complete(status);
  }

  void Complete(network::URLLoaderCompletionStatus status) {
    if (completed_) {
      return;
    }
    completed_ = true;
    const double ms = Ms(start_, base::TimeTicks::Now());
    if (status.error_code == net::OK) {
      base::DictValue event;
      event.Set("type", "network.done");
      event.Set("id", id_);
      event.Set("ms", ms);
      event.Set("encoded_size",
                static_cast<double>(status.encoded_data_length.InBytes()));
      const uint64_t size =
          edited_size_ ? *edited_size_ : status.decoded_body_length.InBytes();
      event.Set("size", static_cast<double>(size));
      if (edited_size_) {
        status.decoded_body_length = base::ByteSize(*edited_size_);
      }
      Emit(std::move(event));
    } else {
      base::DictValue event;
      event.Set("type", "network.failed");
      event.Set("id", id_);
      event.Set("ms", ms);
      event.Set("error", net::ErrorToShortString(status.error_code));
      if (blocked_) {
        event.Set("blocked", true);
      }
      if (status.cors_error_status) {
        event.Set("cors", static_cast<int>(status.cors_error_status->cors_error));
      }
      Emit(std::move(event));
      if (status.error_code != net::ERR_ABORTED && !request_.is_favicon) {
        Emit(FailedLoadMessage(request_.url, 0, "", status.error_code));
      }
    }
    page_client_->OnComplete(status);
    network_client_.reset();
    MaybeDone();
  }

  void OnNetworkGone() {
    if (!completed_ && !pending_complete_) {
      if (head_ || reader_) {
        pending_complete_ = network::URLLoaderCompletionStatus(net::ERR_FAILED);
        return;
      }
      Complete(network::URLLoaderCompletionStatus(net::ERR_FAILED));
    }
  }

  // RouteUser: on the network still (sent, its response not all in): it
  // fails as when the network changes under it. Held at the request stage,
  // it isn't out yet, and goes over the new route.
  void DropRoute() override {
    if (completed_ || pending_complete_ || !network_loader_.is_bound()) {
      return;
    }
    network_loader_.reset();
    network_client_.reset();
    header_client_.reset();
    const network::URLLoaderCompletionStatus status(net::ERR_NETWORK_CHANGED);
    if (head_ || reader_) {
      // The page gets what came, then the error.
      pending_complete_ = status;
      return;
    }
    Complete(status);
  }

  void OnPageGone() {
    // The page cancelled it (or went).
    if (!completed_) {
      completed_ = true;
      Emit(base::DictValue()
               .Set("type", "network.failed")
               .Set("id", id_)
               .Set("ms", Ms(start_, base::TimeTicks::Now()))
               .Set("error", net::ErrorToShortString(net::ERR_ABORTED))
               .Set("canceled", true));
    }
    if (TabNetwork* tab = primary(); tab && held_) {
      held_ = false;
      tab->Unhold(id_);
    }
    pumping_ = false;
    factory_->LoaderDone(this);
  }

  void MaybeDone() {
    if (completed_ && !pumping_ && !held_) {
      factory_->LoaderDone(this);
    }
  }

  const raw_ptr<ProxyFactory> factory_;
  const std::vector<base::WeakPtr<TabNetwork>> tabs_;
  const int32_t network_request_id_;
  const uint32_t options_;
  network::ResourceRequest request_;
  const net::MutableNetworkTrafficAnnotationTag traffic_annotation_;
  std::string id_;
  std::string type_;
  NetworkPlan plan_;
  base::TimeTicks start_;
  bool held_ = false;
  bool uses_header_client_ = false;
  bool head_edited_below_ = false;
  bool delivered_ = false;
  bool completed_ = false;
  bool blocked_ = false;
  bool pumping_ = false;
  std::optional<size_t> edited_size_;
  std::string received_headers_;
  std::optional<std::pair<net::RequestPriority, int32_t>> priority_;
  network::mojom::URLResponseHeadPtr head_;
  std::optional<mojo_base::BigBuffer> cached_metadata_;
  std::string held_body_;
  std::optional<network::URLLoaderCompletionStatus> pending_complete_;
  std::unique_ptr<BodyReader> reader_;
  std::unique_ptr<BodyPump> pump_;
  mojo::Receiver<network::mojom::URLLoader> page_receiver_;
  mojo::Remote<network::mojom::URLLoaderClient> page_client_;
  mojo::Remote<network::mojom::URLLoader> network_loader_;
  mojo::Receiver<network::mojom::URLLoaderClient> network_client_{this};
  mojo::Receiver<network::mojom::TrustedHeaderClient> header_client_{this};
  base::WeakPtrFactory<ProxyLoader> weak_factory_{this};
};

// ---- Preflights ---------------------------------------------------------------

// A CORS preflight the network service sends for a request: logged (not
// held or edited: it isn't the page's own request).
class ProxyFactory::Preflight : public network::mojom::TrustedHeaderClient {
 public:
  Preflight(ProxyFactory* factory,
            std::vector<base::WeakPtr<TabNetwork>> tabs,
            const network::ResourceRequest& request,
            mojo::PendingReceiver<network::mojom::TrustedHeaderClient> receiver)
      : factory_(factory),
        tabs_(std::move(tabs)),
        receiver_(this, std::move(receiver)),
        start_(base::TimeTicks::Now()),
        id_(TabNetwork::NewId("r_")) {
    receiver_.set_disconnect_handler(
        base::BindOnce(&Preflight::OnDone, base::Unretained(this)));
    Emit(base::DictValue()
             .Set("type", "network.request")
             .Set("request",
                  base::DictValue()
                      .Set("id", id_)
                      .Set("url", request.url.spec())
                      .Set("method", request.method)
                      .Set("type", "preflight")
                      .Set("initiator", request.request_initiator
                                            ? request.request_initiator->Serialize()
                                            : std::string())
                      .Set("headers", HeadersJson(request.headers))
                      .Set("time", base::Time::Now().InSecondsFSinceUnixEpoch())));
  }

  void OnBeforeSendHeaders(const GURL& url,
                           const net::HttpRequestHeaders& headers,
                           OnBeforeSendHeadersCallback callback) override {
    Emit(base::DictValue()
             .Set("type", "network.sent")
             .Set("id", id_)
             .Set("headers", HeadersJson(headers)));
    std::move(callback).Run(net::OK, std::nullopt, std::nullopt);
  }

  void OnHeadersReceived(const std::string& headers,
                         const net::IPEndPoint& remote_endpoint,
                         const std::optional<net::SSLInfo>& ssl_info,
                         OnHeadersReceivedCallback callback) override {
    auto parsed = base::MakeRefCounted<net::HttpResponseHeaders>(headers);
    Emit(base::DictValue()
             .Set("type", "network.response")
             .Set("id", id_)
             .Set("status", parsed->response_code())
             .Set("status_text", parsed->GetStatusText())
             .Set("headers", HeadersJson(*parsed))
             .Set("remote", remote_endpoint.ToString()));
    responded_ = true;
    std::move(callback).Run(net::OK, std::nullopt, std::nullopt);
  }

 private:
  void Emit(base::DictValue event) {
    for (const auto& tab : tabs_) {
      if (tab) {
        tab->Emit(event.Clone());
      }
    }
  }

  void OnDone() {
    Emit(base::DictValue()
             .Set("type", responded_ ? "network.done" : "network.failed")
             .Set("id", id_)
             .Set("ms", Ms(start_, base::TimeTicks::Now()))
             .Set("error", responded_ ? std::string() : std::string("ERR_FAILED")));
    factory_->PreflightDone(this);
  }

  const raw_ptr<ProxyFactory> factory_;
  const std::vector<base::WeakPtr<TabNetwork>> tabs_;
  mojo::Receiver<network::mojom::TrustedHeaderClient> receiver_;
  const base::TimeTicks start_;
  const std::string id_;
  bool responded_ = false;
};

// ---- ProxyFactory -----------------------------------------------------------------

// static
void ProxyFactory::MaybeProxy(
    content::BrowserContext* context,
    content::RenderFrameHost* frame,
    int render_process_id,
    content::ContentBrowserClient::URLLoaderFactoryType type,
    const url::Origin& request_initiator,
    network::URLLoaderFactoryBuilder& factory_builder,
    mojo::PendingRemote<network::mojom::TrustedURLLoaderHeaderClient>*
        header_client,
    bool is_for_network_service) {
  using Type = content::ContentBrowserClient::URLLoaderFactoryType;
  if (!is_for_network_service || type == Type::kDownload ||
      type == Type::kDevTools) {
    return;
  }
  ProxyTarget target;
  target.context = context;
  target.process_id = render_process_id;
  target.initiator = request_initiator;
  if (frame) {
    target.frame = frame->GetFrameTreeNodeId();
    target.main_frame = !frame->GetParentOrOuterDocument();
    // A worker's script, fetched for the frame that made it (dedicated or
    // shared: content doesn't say); a dedicated worker's own requests.
    if (type == Type::kWorkerMainResource) {
      target.worker = "worker";
    } else if (type == Type::kWorkerSubResource) {
      target.worker = "dedicated";
    }
  } else if (type == Type::kServiceWorkerScript ||
             type == Type::kServiceWorkerSubResource) {
    target.worker = "service";
  } else if (type == Type::kWorkerSubResource ||
             type == Type::kWorkerMainResource) {
    target.worker = "shared";
  } else {
    return;  // the browser's own
  }
  // A profile on its way out gets no new factories: they'd outlive it
  // (CloseAll has run or is about to).
  if (context->ShutdownStarted()) {
    return;
  }
  // Only for our tabs' frames (workers are looked up per request).
  if (frame && !Tab::FromWebContents(content::WebContents::FromRenderFrameHost(frame))) {
    return;
  }
  // Its shared workers' clients, known from before any page can make one.
  Profile::FromBrowserContext(context)->shared_workers();
  const bool browser_ids = type == Type::kNavigation ||
                           type == Type::kWorkerMainResource ||
                           type == Type::kServiceWorkerScript ||
                           type == Type::kPrefetch ||
                           type == Type::kEarlyHints;
  auto [receiver, network] = factory_builder.Append();
  auto* proxy = new ProxyFactory(std::move(target), browser_ids,
                                 std::move(receiver), std::move(network));
  if (header_client && !*header_client) {
    proxy->header_receiver_.Bind(header_client->InitWithNewPipeAndPassReceiver());
  }
}

ProxyFactory::ProxyFactory(
    ProxyTarget target,
    bool browser_request_ids,
    mojo::PendingReceiver<network::mojom::URLLoaderFactory> receiver,
    mojo::PendingRemote<network::mojom::URLLoaderFactory> network)
    : target_(std::move(target)),
      browser_request_ids_(browser_request_ids),
      network_factory_(std::move(network)) {
  receivers_.Add(this, std::move(receiver));
  receivers_.set_disconnect_handler(
      base::BindRepeating(&ProxyFactory::OnDisconnect, base::Unretained(this)));
  network_factory_.set_disconnect_handler(
      base::BindOnce(&ProxyFactory::OnDisconnect, base::Unretained(this)));
  Factories().insert(this);
}

ProxyFactory::~ProxyFactory() {
  Factories().erase(this);
}

// static
void ProxyFactory::CloseAll(content::BrowserContext* context) {
  std::vector<ProxyFactory*> closing;
  for (ProxyFactory* factory : Factories()) {
    if (factory->target_.context == context) {
      closing.push_back(factory);
    }
  }
  for (ProxyFactory* factory : closing) {
    factory->Close();
  }
}

void ProxyFactory::CreateLoaderAndStart(
    mojo::PendingReceiver<network::mojom::URLLoader> loader,
    int32_t request_id,
    uint32_t options,
    const network::ResourceRequest& request,
    mojo::PendingRemote<network::mojom::URLLoaderClient> client,
    const net::MutableNetworkTrafficAnnotationTag& traffic_annotation) {
  std::vector<base::WeakPtr<TabNetwork>> tabs = target_.Tabs();
  if (tabs.empty()) {
    // Not a tab's: straight on.
    network_factory_->CreateLoaderAndStart(std::move(loader), request_id,
                                           options, request, std::move(client),
                                           traffic_annotation);
    return;
  }
  static int32_t next_id = 1;
  const int32_t network_request_id =
      browser_request_ids_ || request_id == 0 ? request_id : next_id++;
  if (next_id == INT32_MAX) {
    next_id = 1;
  }
  auto owned = std::make_unique<ProxyLoader>(
      this, std::move(tabs), network_request_id, options, request,
      std::move(loader), std::move(client), traffic_annotation);
  ProxyLoader* raw = owned.get();
  loaders_[raw] = std::move(owned);
  raw->Start();
}

void ProxyFactory::Clone(
    mojo::PendingReceiver<network::mojom::URLLoaderFactory> receiver) {
  receivers_.Add(this, std::move(receiver));
}

void ProxyFactory::ExpectHeaderClient(int32_t request_id, ProxyLoader* loader) {
  by_request_id_[request_id] = loader->GetWeakPtr();
}

void ProxyFactory::OnLoaderCreated(
    int32_t request_id,
    mojo::PendingReceiver<network::mojom::TrustedHeaderClient> receiver) {
  auto it = by_request_id_.find(request_id);
  if (it == by_request_id_.end() || !it->second) {
    return;  // dropped: the network service goes on without it
  }
  it->second->BindHeaderClient(std::move(receiver));
  by_request_id_.erase(it);
}

void ProxyFactory::OnLoaderForCorsPreflightCreated(
    const network::ResourceRequest& request,
    mojo::PendingReceiver<network::mojom::TrustedHeaderClient> receiver) {
  std::vector<base::WeakPtr<TabNetwork>> tabs = target_.Tabs();
  if (tabs.empty()) {
    return;
  }
  auto preflight = std::make_unique<Preflight>(this, std::move(tabs), request,
                                               std::move(receiver));
  Preflight* raw = preflight.get();
  preflights_[raw] = std::move(preflight);
}

void ProxyFactory::PreflightDone(Preflight* preflight) {
  auto it = preflights_.find(preflight);
  if (it != preflights_.end()) {
    base::SequencedTaskRunner::GetCurrentDefault()->DeleteSoon(
        FROM_HERE, std::move(it->second));
    preflights_.erase(it);
  }
  MaybeDelete();
}

void ProxyFactory::LoaderDone(ProxyLoader* loader) {
  auto it = loaders_.find(loader);
  if (it == loaders_.end()) {
    return;
  }
  // Not from inside its own calls.
  base::SequencedTaskRunner::GetCurrentDefault()->DeleteSoon(
      FROM_HERE, std::move(it->second));
  loaders_.erase(it);
  MaybeDelete();
}

void ProxyFactory::OnDisconnect() {
  MaybeDelete();
}

void ProxyFactory::Close() {
  if (deleting_) {
    return;  // its pipes are closed already
  }
  deleting_ = true;
  receivers_.Clear();
  header_receiver_.reset();
  by_request_id_.clear();
  // Its loaders go before it does (the same sequence, in order), and not
  // from inside their own calls.
  auto runner = base::SequencedTaskRunner::GetCurrentDefault();
  for (auto& [raw, loader] : loaders_) {
    runner->DeleteSoon(FROM_HERE, std::move(loader));
  }
  loaders_.clear();
  for (auto& [raw, preflight] : preflights_) {
    runner->DeleteSoon(FROM_HERE, std::move(preflight));
  }
  preflights_.clear();
  runner->DeleteSoon(FROM_HERE, this);
}

void ProxyFactory::MaybeDelete() {
  // Once: both pipes can go before the delete runs (a temporary profile's
  // network context closes with its pages), and a second DeleteSoon would
  // run on a deleted factory.
  if (deleting_) {
    return;
  }
  // Loaders outlive their factory's pipes (a page's last requests).
  if ((receivers_.empty() || !network_factory_.is_connected()) &&
      loaders_.empty() && preflights_.empty()) {
    deleting_ = true;
    // No new loaders for a factory on its way out.
    receivers_.Clear();
    header_receiver_.reset();
    base::SequencedTaskRunner::GetCurrentDefault()->DeleteSoon(FROM_HERE, this);
  }
}

}  // namespace airframe
