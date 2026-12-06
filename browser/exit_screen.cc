#include "tewaza/browser/exit_screen.h"

#include <memory>
#include <utility>
#include <vector>

#include "base/functional/bind.h"
#include "base/json/json_reader.h"
#include "base/rand_util.h"
#include "base/strings/string_number_conversions.h"
#include "base/strings/string_util.h"
#include "base/values.h"
#include "content/public/browser/network_service_instance.h"
#include "mojo/public/cpp/bindings/remote.h"
#include "net/proxy_resolution/proxy_config.h"
#include "net/proxy_resolution/proxy_config_with_annotation.h"
#include "net/traffic_annotation/network_traffic_annotation.h"
#include "services/cert_verifier/public/mojom/cert_verifier_service_factory.mojom.h"
#include "services/network/public/cpp/resource_request.h"
#include "services/network/public/cpp/simple_url_loader.h"
#include "services/network/public/mojom/network_context.mojom.h"
#include "services/network/public/mojom/url_loader_factory.mojom.h"
#include "components/embedder_support/user_agent_utils.h"
#include "services/network/public/cpp/originating_process_id.h"
#include "tewaza/browser/exit_location.h"
#include "tewaza/browser/proxy/proxy_relay.h"
#include "tewaza/browser/proxy/proxy_spec.h"
#include "url/gurl.h"

namespace tewaza {

namespace {

constexpr int kParallel = 8;

constexpr net::NetworkTrafficAnnotationTag kTrafficAnnotation =
    net::DefineNetworkTrafficAnnotation("tewaza_exit_screen", R"(
      semantics {
        sender: "Tewaza exit screen"
        description:
          "Which OS the device behind a proxy exit runs, read by a TCP/IP "
          "fingerprint service from the connection the exit opens."
        trigger: "A session or profile created with a {session} proxy URL."
        data: "None."
        destination: OTHER
      }
      policy {
        cookies_allowed: NO
        setting: "Use a proxy URL without {session}."
        policy_exception_justification: "Not a Chrome feature."
      })");

// One exit being tried: its relay, a network context through it, the
// classifier request.
struct Candidate {
  std::string url;
  std::unique_ptr<ProxyRelay> relay;
  mojo::Remote<network::mojom::NetworkContext> context;
  mojo::Remote<network::mojom::URLLoaderFactory> factory;
  std::unique_ptr<network::SimpleURLLoader> loader;
};

class Screen {
 public:
  Screen(std::string proxy_template,
         int max_attempts,
         base::OnceCallback<void(std::optional<std::string>)> done)
      : template_(std::move(proxy_template)),
        attempts_left_(max_attempts),
        done_(std::move(done)) {}

  void Start() {
    for (int i = 0; i < kParallel; ++i) {
      Next();
    }
    MaybeFinish();
  }

 private:
  void Next() {
    if (!done_ || attempts_left_ <= 0) {
      return;
    }
    --attempts_left_;
    auto candidate = std::make_unique<Candidate>();
    candidate->url = FillSessionToken(template_);
    std::optional<ProxySpec> spec = ProxySpec::Parse(candidate->url);
    candidate->relay = spec ? ProxyRelay::Start(*spec) : nullptr;
    if (!candidate->relay) {
      return;
    }
    // An in-memory network context whose traffic goes through the relay.
    auto params = network::mojom::NetworkContextParams::New();
    params->user_agent = embedder_support::GetUserAgent();
    net::ProxyConfig config;
    config.proxy_rules().ParseFromString(
        "socks5://127.0.0.1:" + base::NumberToString(candidate->relay->port()));
    params->initial_proxy_config =
        net::ProxyConfigWithAnnotation(config, kTrafficAnnotation);
    params->cert_verifier_params = content::GetCertVerifierParams(
        cert_verifier::mojom::CertVerifierCreationParams::New());
    content::CreateNetworkContextInNetworkService(
        candidate->context.BindNewPipeAndPassReceiver(), std::move(params));
    auto factory_params = network::mojom::URLLoaderFactoryParams::New();
    factory_params->process_id = network::OriginatingProcessId::browser();
    factory_params->is_orb_enabled = false;
    candidate->context->CreateURLLoaderFactory(
        candidate->factory.BindNewPipeAndPassReceiver(),
        std::move(factory_params));

    auto request = std::make_unique<network::ResourceRequest>();
    request->url = GURL("https://tcpip.incolumitas.com/classify");
    request->credentials_mode = network::mojom::CredentialsMode::kOmit;
    candidate->loader =
        network::SimpleURLLoader::Create(std::move(request), kTrafficAnnotation);
    candidate->loader->SetTimeoutDuration(base::Seconds(15));
    Candidate* raw = candidate.get();
    pending_.push_back(std::move(candidate));
    raw->loader->DownloadToString(
        raw->factory.get(),
        base::BindOnce(&Screen::OnClassified, base::Unretained(this), raw),
        64 * 1024);
  }

  void OnClassified(Candidate* candidate, std::optional<std::string> body) {
    std::optional<base::Value> json =
        body ? base::JSONReader::Read(*body, base::JSON_PARSE_RFC)
             : std::nullopt;
    const base::DictValue* dict = json ? json->GetIfDict() : nullptr;
    const base::DictValue* scores =
        dict ? dict->FindDict("avg_score_os_class") : nullptr;
    std::string os;
    double best = 0;
    if (scores) {
      for (const auto [name, score] : *scores) {
        if (score.is_double() && score.GetDouble() > best) {
          best = score.GetDouble();
          os = name;
        }
      }
    }
    if (done_ && ExitOsMatchesBrowser(os)) {
      std::move(done_).Run(candidate->url);
    }
    std::erase_if(pending_, [&](const auto& c) { return c.get() == candidate; });
    Next();
    MaybeFinish();
  }

  void MaybeFinish() {
    if (!pending_.empty()) {
      return;
    }
    if (done_) {
      std::move(done_).Run(std::nullopt);
    }
    delete this;
  }

  const std::string template_;
  int attempts_left_;
  base::OnceCallback<void(std::optional<std::string>)> done_;
  std::vector<std::unique_ptr<Candidate>> pending_;
};

}  // namespace

std::string FillSessionToken(const std::string& proxy) {
  std::string url = proxy;
  const size_t at = url.find(kSessionToken);
  if (at != std::string::npos) {
    url.replace(at, std::size(kSessionToken) - 1,
                "tw" + base::ToLowerASCII(
                           base::HexEncode(base::RandBytesAsVector(6))));
  }
  return url;
}

void FindExitMatchingOs(const std::string& proxy_template,
                        int max_attempts,
                        base::OnceCallback<void(std::optional<std::string>)> done) {
  (new Screen(proxy_template, max_attempts, std::move(done)))->Start();
}

}  // namespace tewaza
