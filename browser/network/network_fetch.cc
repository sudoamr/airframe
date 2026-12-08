#include "airside/browser/network/network_fetch.h"

#include <utility>

#include "base/base64.h"
#include "base/functional/bind.h"
#include "base/memory/ptr_util.h"
#include "base/strings/string_util.h"
#include "base/strings/utf_string_conversions.h"
#include "base/time/time.h"
#include "content/public/browser/browser_context.h"
#include "content/public/browser/storage_partition.h"
#include "content/public/browser/web_contents.h"
#include "net/base/isolation_info.h"
#include "net/base/net_errors.h"
#include "net/cookies/site_for_cookies.h"
#include "net/http/http_connection_info.h"
#include "net/http/http_request_headers.h"
#include "net/http/http_response_headers.h"
#include "net/http/http_util.h"
#include "net/traffic_annotation/network_traffic_annotation.h"
#include "services/network/public/cpp/resource_request.h"
#include "services/network/public/cpp/shared_url_loader_factory.h"
#include "services/network/public/cpp/simple_url_loader.h"
#include "services/network/public/mojom/url_response_head.mojom.h"
#include "airside/browser/network/tab_network.h"
#include "airside/browser/tab.h"
#include "url/origin.h"

namespace airframe {

namespace {

constexpr net::NetworkTrafficAnnotationTag kTrafficAnnotation =
    net::DefineNetworkTrafficAnnotation("airframe_network_fetch", R"(
      semantics {
        sender: "Airframe network fetch"
        description:
          "A request an agent makes through a tab's profile (network.fetch), "
          "with its cookies, as the profile's own browser would."
        trigger: "network.fetch."
        data: "What the agent asks for."
        destination: OTHER
      }
      policy {
        cookies_allowed: YES
        cookies_store: "The profile's."
        setting: "Up to the host."
        policy_exception_justification: "Not a Chrome feature."
      })");

constexpr size_t kMaxBody = 10 * 1024 * 1024;
constexpr base::TimeDelta kDefaultTimeout = base::Seconds(60);

// Headers that belong to the connection or the profile, not to a request
// copied from the log (--like): the network stack adds its own.
bool IsOwnHeader(std::string_view name) {
  for (const char* own : {"host", "content-length", "connection", "cookie",
                          "accept-encoding", "keep-alive", "transfer-encoding",
                          "upgrade", "te", "trailer", "proxy-connection"}) {
    if (base::EqualsCaseInsensitiveASCII(name, own)) {
      return true;
    }
  }
  return name.starts_with(":");
}

base::DictValue HeadersJson(const net::HttpResponseHeaders& headers) {
  base::DictValue dict;
  size_t iter = 0;
  std::string name;
  std::string value;
  while (headers.EnumerateHeaderLines(&iter, &name, &value)) {
    if (const std::string* earlier = dict.FindString(name)) {
      value = *earlier + "\n" + value;
    }
    dict.Set(name, value);
  }
  return dict;
}

}  // namespace

NetworkFetch::NetworkFetch() = default;
NetworkFetch::~NetworkFetch() = default;

// static
base::expected<std::unique_ptr<NetworkFetch>, std::string> NetworkFetch::Create(
    TabNetwork* network,
    const base::DictValue& args) {
  auto fetch = base::WrapUnique(new NetworkFetch());
  fetch->network_ = network->GetWeakPtr();
  const std::string* url = args.FindString("url");
  fetch->url_ = url ? GURL(*url) : GURL();
  if (!fetch->url_.is_valid() || !fetch->url_.SchemeIsHTTPOrHTTPS()) {
    return base::unexpected("bad_request: url: an http(s) URL");
  }
  const std::string* method = args.FindString("method");
  fetch->method_ = method && !method->empty() ? base::ToUpperASCII(*method)
                                               : std::string("GET");
  if (!net::HttpUtil::IsToken(fetch->method_)) {
    return base::unexpected("bad_request: method: an HTTP method");
  }
  if (const base::DictValue* headers = args.FindDict("request_headers")) {
    for (const auto [name, value] : *headers) {
      if (!value.is_string() || !net::HttpUtil::IsValidHeaderName(name) ||
          !net::HttpUtil::IsValidHeaderValue(value.GetString())) {
        return base::unexpected("bad_request: request_headers: not a valid "
                                "header: " + name);
      }
      if (!IsOwnHeader(name)) {
        fetch->headers_.emplace_back(name, value.GetString());
      }
    }
  }
  if (const std::string* body = args.FindString("request_body")) {
    fetch->body_ = *body;
  }
  if (const std::string* body = args.FindString("request_body_base64")) {
    std::string bytes;
    if (!base::Base64Decode(*body, &bytes)) {
      return base::unexpected("bad_request: request_body_base64: not base64");
    }
    fetch->body_ = std::move(bytes);
  }
  if (const std::string* like = args.FindString("like");
      like && !fetch->body_) {
    // A logged request's body, as it was sent.
    fetch->body_ = network->KeptBody(*like, /*request=*/true);
  }
  base::expected<Edits, std::string> edits = Edits::FromArgs(args);
  if (!edits.has_value()) {
    return base::unexpected("bad_request: " + edits.error());
  }
  fetch->edits_ = std::move(edits).value();
  fetch->timeout_ = kDefaultTimeout;
  if (std::optional<int> timeout = args.FindInt("timeout_ms");
      timeout && *timeout > 0) {
    fetch->timeout_ = base::Milliseconds(*timeout);
  }
  return fetch;
}

void NetworkFetch::Start(Done done) {
  done_ = std::move(done);
  start_ = base::TimeTicks::Now();
  id_ = TabNetwork::NewId("r_");
  NetworkPlan plan;
  plan.Add(edits_);
  // The request as it leaves.
  if (plan.request.method) {
    method_ = *plan.request.method;
  }
  if (plan.request.url) {
    url_ = *plan.request.url;
  }
  if (plan.request.edits_request_body() || body_) {
    body_ = plan.request.EditBody(body_.value_or(std::string()));
  }
  net::HttpRequestHeaders headers;
  for (const auto& [name, value] : headers_) {
    headers.SetHeader(name, value);
  }
  plan.request.EditRequestHeaders(headers);

  base::DictValue request;
  request.Set("id", id_);
  request.Set("url", url_.spec());
  request.Set("method", method_);
  request.Set("type", "fetch");
  request.Set("initiator", "airside");
  request.Set("time", base::Time::Now().InSecondsFSinceUnixEpoch());
  base::DictValue header_json;
  for (const auto& [name, value] : headers.GetHeaderVector()) {
    header_json.Set(name, value);
  }
  request.Set("headers", std::move(header_json));
  if (body_) {
    request.Set("body_size", static_cast<int>(body_->size()));
    network_->SetBody(id_, /*request=*/true, *body_,
                      headers.GetHeader("content-type").value_or(""));
  }
  network_->Emit(base::DictValue()
                     .Set("type", "network.request")
                     .Set("request", std::move(request)));

  if (plan.request.fails()) {
    network_->Emit(base::DictValue()
                       .Set("type", "network.failed")
                       .Set("id", id_)
                       .Set("error", net::ErrorToShortString(
                                         plan.request.net_error()))
                       .Set("blocked", plan.request.block));
    Finish(base::unexpected(
        "failed: " + net::ErrorToShortString(plan.request.net_error())));
    return;
  }
  edits_ = std::move(plan.response);

  auto resource = std::make_unique<network::ResourceRequest>();
  resource->url = url_;
  resource->method = method_;
  resource->headers = headers;
  // As the profile's own browser asks for it: its cookies, first party.
  const url::Origin origin = url::Origin::Create(url_);
  resource->credentials_mode = network::mojom::CredentialsMode::kInclude;
  resource->site_for_cookies = net::SiteForCookies::FromUrl(url_);
  resource->request_initiator = origin;
  resource->trusted_params = network::ResourceRequest::TrustedParams();
  resource->trusted_params->isolation_info =
      net::IsolationInfo::CreateForInternalRequest(origin);
  if (!plan.request.throttle.empty()) {
    resource->throttling_profile_id =
        network_->ThrottleToken(plan.request.throttle);
  }
  loader_ = network::SimpleURLLoader::Create(std::move(resource),
                                             kTrafficAnnotation);
  loader_->SetTimeoutDuration(timeout_);
  loader_->SetAllowHttpErrorResults(true);
  if (body_) {
    loader_->AttachStringForUpload(
        *body_, headers.GetHeader("content-type").value_or("text/plain"));
  }
  content::StoragePartition* partition =
      network_->tab()->contents()->GetBrowserContext()
          ->GetDefaultStoragePartition();
  loader_->DownloadToString(
      partition->GetURLLoaderFactoryForBrowserProcess().get(),
      base::BindOnce(&NetworkFetch::OnBody, base::Unretained(this)), kMaxBody);
}

void NetworkFetch::OnBody(std::optional<std::string> body) {
  const network::mojom::URLResponseHead* head = loader_->ResponseInfo();
  if (!network_) {
    Finish(base::unexpected("closed: the tab closed"));
    return;
  }
  const double ms = (base::TimeTicks::Now() - start_).InMillisecondsF();
  if (!body || !head || !head->headers) {
    const int error =
        loader_->NetError() == net::OK ? net::ERR_FAILED : loader_->NetError();
    network_->Emit(base::DictValue()
                       .Set("type", "network.failed")
                       .Set("id", id_)
                       .Set("error", net::ErrorToShortString(error))
                       .Set("ms", ms));
    Finish(base::unexpected("failed: " + net::ErrorToShortString(error)));
    return;
  }
  scoped_refptr<net::HttpResponseHeaders> headers = head->headers;
  if (edits_.edits_response_head()) {
    headers = edits_.EditResponseHeaders(*headers);
  }
  std::string bytes = std::move(*body);
  if (edits_.edits_response_body()) {
    bytes = edits_.EditBody(std::move(bytes));
  }
  std::string mime_type;
  headers->GetMimeType(&mime_type);
  network_->Emit(
      base::DictValue()
          .Set("type", "network.response")
          .Set("id", id_)
          .Set("status", headers->response_code())
          .Set("status_text", headers->GetStatusText())
          .Set("headers", HeadersJson(*headers))
          .Set("mime_type", mime_type)
          .Set("protocol", std::string(net::HttpConnectionInfoToString(
                               head->connection_info)))
          .Set("remote", head->remote_endpoint.ToString())
          .Set("cached", head->was_fetched_via_cache)
          .Set("edited", !edits_.empty()));
  network_->SetBody(id_, /*request=*/false, bytes, mime_type);
  network_->Emit(base::DictValue()
                     .Set("type", "network.done")
                     .Set("id", id_)
                     .Set("size", static_cast<int>(bytes.size()))
                     .Set("ms", ms));
  base::DictValue result;
  result.Set("id", id_);
  result.Set("status", headers->response_code());
  result.Set("headers", HeadersJson(*headers));
  result.Set("size", static_cast<int>(bytes.size()));
  if (base::IsStringUTF8(bytes)) {
    result.Set("body", std::move(bytes));
  } else {
    result.Set("body_base64", base::Base64Encode(bytes));
  }
  Finish(base::Value(std::move(result)));
}

void NetworkFetch::Finish(base::expected<base::Value, std::string> result) {
  std::move(done_).Run(std::move(result));  // may delete us
}

}  // namespace airframe
