#include "tewaza/browser/profile_fetch.h"

#include <utility>

#include "base/functional/bind.h"
#include "base/json/json_reader.h"
#include "base/json/json_writer.h"
#include "base/memory/ptr_util.h"
#include "base/strings/string_number_conversions.h"
#include "base/strings/string_util.h"
#include "base/strings/utf_string_conversions.h"
#include "base/unguessable_token.h"
#include "base/values.h"
#include "components/embedder_support/user_agent_utils.h"
#include "content/public/browser/network_service_instance.h"
#include "content/public/browser/storage_partition.h"
#include "net/base/isolation_info.h"
#include "net/base/net_errors.h"
#include "net/http/http_response_headers.h"
#include "net/http/http_util.h"
#include "net/proxy_resolution/proxy_config.h"
#include "net/proxy_resolution/proxy_config_with_annotation.h"
#include "net/traffic_annotation/network_traffic_annotation.h"
#include "services/cert_verifier/public/mojom/cert_verifier_service_factory.mojom.h"
#include "services/network/public/cpp/originating_process_id.h"
#include "services/network/public/cpp/resource_request.h"
#include "services/network/public/cpp/shared_url_loader_factory.h"
#include "services/network/public/cpp/simple_url_loader.h"
#include "services/network/public/mojom/url_response_head.mojom.h"
#include "tewaza/browser/c_api.h"
#include "tewaza/browser/profile.h"
#include "tewaza/browser/proxy/proxy_relay.h"
#include "tewaza/browser/proxy/proxy_spec.h"
#include "url/gurl.h"

namespace tewaza {

namespace {

constexpr net::NetworkTrafficAnnotationTag kTrafficAnnotation =
    net::DefineNetworkTrafficAnnotation("tewaza_profile_fetch", R"(
      semantics {
        sender: "Tewaza profile fetch"
        description:
          "A request the host of the lib makes through a profile's network, "
          "e.g. to find where its proxy exits."
        trigger: "tewaza_profile_fetch."
        data: "What the host asks for."
        destination: OTHER
      }
      policy {
        cookies_allowed: NO
        setting: "Up to the host."
        policy_exception_justification: "Not a Chrome feature."
      })");

constexpr size_t kMaxBody = 1024 * 1024;
constexpr base::TimeDelta kDefaultTimeout = base::Seconds(15);
constexpr base::TimeDelta kMaxTimeout = base::Minutes(5);

}  // namespace

ProfileFetch::ProfileFetch() = default;
ProfileFetch::~ProfileFetch() = default;

// static
std::unique_ptr<ProfileFetch> ProfileFetch::Create(Profile* profile,
                                                   std::string_view json,
                                                   std::string* error) {
  std::optional<base::DictValue> dict =
      base::JSONReader::ReadDict(json, base::JSON_PARSE_RFC);
  if (!dict) {
    *error = "a JSON object: {\"url\", \"method\", \"headers\", \"body\", "
             "\"timeout_ms\", \"proxy\"}";
    return nullptr;
  }
  auto fetch = base::WrapUnique(new ProfileFetch());
  fetch->profile_ = profile;
  fetch->request_ = std::make_unique<network::ResourceRequest>();
  network::ResourceRequest& request = *fetch->request_;

  const std::string* url = dict->FindString("url");
  request.url = url ? GURL(*url) : GURL();
  if (!request.url.is_valid() || !request.url.SchemeIsHTTPOrHTTPS()) {
    *error = "url: an http(s) URL";
    return nullptr;
  }
  if (const base::Value* method = dict->Find("method"); method) {
    if (!method->is_string() || !net::HttpUtil::IsToken(method->GetString())) {
      *error = "method: an HTTP method, e.g. GET";
      return nullptr;
    }
    request.method = method->GetString();
  }
  if (const base::Value* headers = dict->Find("headers"); headers) {
    if (!headers->is_dict()) {
      *error = "headers: {name: value}";
      return nullptr;
    }
    for (const auto [name, value] : headers->GetDict()) {
      if (!value.is_string() || !net::HttpUtil::IsValidHeaderName(name) ||
          !net::HttpUtil::IsValidHeaderValue(value.GetString())) {
        *error = "headers: not a valid header: " + name;
        return nullptr;
      }
      if (base::EqualsCaseInsensitiveASCII(name, "content-type")) {
        fetch->content_type_ = value.GetString();
      } else {
        request.headers.SetHeader(name, value.GetString());
      }
    }
  }
  if (const base::Value* body = dict->Find("body"); body) {
    if (!body->is_string()) {
      *error = "body: a string";
      return nullptr;
    }
    fetch->body_ = body->GetString();
    if (fetch->content_type_.empty()) {
      fetch->content_type_ = "text/plain;charset=UTF-8";  // as fetch() sends
    }
  }
  fetch->timeout_ = kDefaultTimeout;
  if (const base::Value* timeout = dict->Find("timeout_ms"); timeout) {
    if (!timeout->is_int() || timeout->GetInt() <= 0 ||
        base::Milliseconds(timeout->GetInt()) > kMaxTimeout) {
      *error = "timeout_ms: 1 to 300000";
      return nullptr;
    }
    fetch->timeout_ = base::Milliseconds(timeout->GetInt());
  }
  // Without the profile's cookies.
  request.credentials_mode = network::mojom::CredentialsMode::kOmit;

  const std::string* proxy_url = dict->FindString("proxy");
  if (!proxy_url || proxy_url->empty()) {
    // The profile's own network context, in a partition of its own: fresh
    // connections through the profile's proxy as it is now.
    const net::IsolationInfo isolation =
        net::IsolationInfo::CreateTransient(base::UnguessableToken::Create());
    request.trusted_params = network::ResourceRequest::TrustedParams();
    request.trusted_params->isolation_info = isolation;
    request.site_for_cookies = isolation.site_for_cookies();
    fetch->profile_factory_ = profile->GetDefaultStoragePartition()
                                  ->GetURLLoaderFactoryForBrowserProcess();
    return fetch;
  }
  // This request only, through a proxy of its own: a relay and an in-memory
  // network context as the profile's would be (exit_screen.cc).
  std::optional<ProxySpec> spec = ProxySpec::Parse(*proxy_url);
  if (!spec) {
    *error = "proxy: socks5://user:pass@host:port or http://...";
    return nullptr;
  }
  fetch->relay_ = ProxyRelay::Start(*spec);
  if (!fetch->relay_) {
    *error = "proxy: couldn't start its relay";
    return nullptr;
  }
  auto params = network::mojom::NetworkContextParams::New();
  params->user_agent = embedder_support::GetUserAgent();
  net::ProxyConfig config;
  config.proxy_rules().ParseFromString(
      "socks5://127.0.0.1:" + base::NumberToString(fetch->relay_->port()));
  params->initial_proxy_config =
      net::ProxyConfigWithAnnotation(config, kTrafficAnnotation);
  params->cert_verifier_params = content::GetCertVerifierParams(
      cert_verifier::mojom::CertVerifierCreationParams::New());
  content::CreateNetworkContextInNetworkService(
      fetch->context_.BindNewPipeAndPassReceiver(), std::move(params));
  auto factory_params = network::mojom::URLLoaderFactoryParams::New();
  factory_params->process_id = network::OriginatingProcessId::browser();
  factory_params->is_orb_enabled = false;
  fetch->context_->CreateURLLoaderFactory(
      fetch->own_factory_.BindNewPipeAndPassReceiver(),
      std::move(factory_params));
  return fetch;
}

void ProfileFetch::Start(Done done) {
  done_ = std::move(done);
  loader_ = network::SimpleURLLoader::Create(std::move(request_),
                                             kTrafficAnnotation);
  loader_->SetTimeoutDuration(timeout_);
  loader_->SetAllowHttpErrorResults(true);
  if (body_) {
    loader_->AttachStringForUpload(*body_, content_type_);
  }
  network::mojom::URLLoaderFactory* factory = own_factory_.get();
  if (profile_factory_) {
    factory = profile_factory_.get();
  }
  loader_->DownloadToString(
      factory,
      base::BindOnce(&ProfileFetch::OnBody, base::Unretained(this)),
      kMaxBody);
}

void ProfileFetch::OnBody(std::optional<std::string> body) {
  const network::mojom::URLResponseHead* head = loader_->ResponseInfo();
  if (!body || !head || !head->headers) {
    const int net_error =
        loader_->NetError() == net::OK ? net::ERR_FAILED : loader_->NetError();
    std::move(done_).Run(
        false, ErrorJson("failed", net_error == net::ERR_INSUFFICIENT_RESOURCES
                                       ? "the body is over 1 MB"
                                       : net::ErrorToString(net_error)));
    return;  // `this` may be gone
  }
  base::DictValue headers;
  size_t iter = 0;
  std::string name;
  std::string value;
  while (head->headers->EnumerateHeaderLines(&iter, &name, &value)) {
    name = base::ToLowerASCII(name);
    if (const std::string* earlier = headers.FindString(name)) {
      value = *earlier + ", " + value;
    }
    headers.Set(name, value);
  }
  // As UTF-8 text: anything else becomes U+FFFD.
  std::string text = base::IsStringUTF8(*body)
                         ? std::move(*body)
                         : base::UTF16ToUTF8(base::UTF8ToUTF16(*body));
  base::DictValue reply;
  reply.Set("status", head->headers->response_code());
  reply.Set("headers", std::move(headers));
  reply.Set("body", std::move(text));
  std::move(done_).Run(true, base::WriteJson(reply).value_or("{}"));
  // `this` may be gone.
}

}  // namespace tewaza
