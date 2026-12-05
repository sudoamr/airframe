#include "tewaza/browser/browser_client.h"

#include "components/embedder_support/user_agent_utils.h"
#include "net/http/http_util.h"
#include "services/network/public/mojom/network_context.mojom.h"
#include "tewaza/app/paths_mac.h"
#include "tewaza/browser/browser_main_parts.h"
#include "third_party/blink/public/common/user_agent/user_agent_metadata.h"

namespace tewaza {

namespace {
// TODO(parity): follow the user's system languages, as Chrome does on first run.
constexpr char kAcceptLangs[] = "en-US,en";
}  // namespace

BrowserClient::BrowserClient() = default;
BrowserClient::~BrowserClient() = default;

std::unique_ptr<content::BrowserMainParts> BrowserClient::CreateBrowserMainParts(
    bool is_integration_test) {
  return std::make_unique<BrowserMainParts>();
}

std::string BrowserClient::GetProduct() {
  return embedder_support::GetProductAndVersion();
}

std::string BrowserClient::GetUserAgent() {
  return embedder_support::GetUserAgent();
}

blink::UserAgentMetadata BrowserClient::GetUserAgentMetadata() {
  return embedder_support::GetUserAgentMetadata();
}

std::string BrowserClient::GetAcceptLangs(content::BrowserContext* context) {
  return kAcceptLangs;
}

void BrowserClient::ConfigureNetworkContextParams(
    content::BrowserContext* context,
    bool in_memory,
    const base::FilePath& relative_partition_path,
    network::mojom::NetworkContextParams* network_context_params,
    cert_verifier::mojom::CertVerifierCreationParams*
        cert_verifier_creation_params) {
  network_context_params->user_agent = GetUserAgent();
  // "en-US,en;q=0.9", generated the way Chrome generates it.
  network_context_params->accept_language =
      net::HttpUtil::GenerateAcceptLanguageHeader(kAcceptLangs);
  network_context_params->enable_zstd = true;
}

std::vector<base::FilePath> BrowserClient::GetNetworkContextsParentDirectory() {
  return {GetHomeDir()};
}

}  // namespace tewaza
