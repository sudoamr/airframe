#include "tewaza/browser/browser_client.h"

#include "base/strings/string_number_conversions.h"
#include "components/embedder_support/user_agent_utils.h"
#include "base/version_info/version_info.h"
#include "content/public/browser/web_contents_view_delegate.h"
#include "net/http/http_util.h"
#include "services/network/public/mojom/network_context.mojom.h"
#include "tewaza/app/paths_mac.h"
#include "tewaza/browser/browser_main_parts.h"
#include "tewaza/browser/view_delegate_mac.h"
#include "third_party/blink/public/common/user_agent/user_agent_metadata.h"

#include "base/containers/extend.h"
#include "base/feature_list.h"
#include "net/base/features.h"
#include "net/cert/x509_util.h"
#include "net/net_buildflags.h"
#include "services/network/public/mojom/ssl_config.mojom.h"
#if BUILDFLAG(CHROME_ROOT_STORE_SUPPORTED)
#include "net/cert/internal/trust_store_chrome.h"
#endif

#include "tewaza/common/version.h"

namespace tewaza {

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

// static
blink::UserAgentMetadata BrowserClient::UserAgentMetadata() {
  blink::UserAgentMetadata metadata = embedder_support::GetUserAgentMetadata();
  // Chrome's branded build adds "Google Chrome"; same generator, same seed.
  const std::string major_string = version_info::GetMajorVersionNumber();
  int major = 0;
  base::StringToInt(major_string, &major);
  // The Chrome stable release this engine matches (same milestone). The full
  // version is only visible through high-entropy client hints; a build number
  // Chrome never shipped stands out to detectors that know the releases.
  // script/bump-chromium keeps this in step with the source.
  const std::string full = kChromeStableVersion;
  metadata.full_version = full;
  metadata.brand_version_list = embedder_support::GenerateBrandVersionList(
      major, "Google Chrome", major_string,
      blink::UserAgentBrandVersionType::kMajorVersion);
  metadata.brand_full_version_list = embedder_support::GenerateBrandVersionList(
      major, "Google Chrome", full,
      blink::UserAgentBrandVersionType::kFullVersion);
  return metadata;
}

blink::UserAgentMetadata BrowserClient::GetUserAgentMetadata() {
  return UserAgentMetadata();
}

std::unique_ptr<content::WebContentsViewDelegate>
BrowserClient::GetWebContentsViewDelegate(content::WebContents* web_contents) {
  return CreateViewDelegate(web_contents);
}

bool BrowserClient::ShouldForceDownloadResource(
    content::BrowserContext* browser_context,
    const GURL& url,
    const std::string& mime_type) {
  // No PDF viewer yet: a PDF opened in a tab downloads instead of rendering
  // as an empty plugin page.
  return mime_type == "application/pdf" || mime_type == "text/pdf";
}

std::string BrowserClient::GetAcceptLangs(content::BrowserContext* context) {
  return kAcceptLanguages;
}

// The SSL config Chrome starts every network context with (//chrome's
// SSLConfigServiceManager): Encrypted Client Hello on, and the TLS Trust
// Anchor IDs of the compiled-in Chrome Root Store, so the ClientHello carries
// the trust_anchors extension (0xca34) like Chrome's.
network::mojom::SSLConfigPtr BrowserClient::ChromeSSLConfig() {
  auto config = network::mojom::SSLConfig::New();
  config->ech_enabled = true;
#if BUILDFLAG(CHROME_ROOT_STORE_SUPPORTED)
  if (base::FeatureList::IsEnabled(net::features::kTLSTrustAnchorIDs)) {
    std::vector<std::vector<uint8_t>> ids;
    if (base::FeatureList::IsEnabled(net::features::kNonMtcTrustAnchorIDs)) {
      base::Extend(ids, net::TrustStoreChrome::GetTrustAnchorIDsFromCompiledInRootStore());
    }
    if (base::FeatureList::IsEnabled(net::features::kVerifyMTCs)) {
      base::Extend(ids, net::TrustStoreChrome::GetTrustedMtcCaIDsFromCompiledInRootStore());
    }
    config->trust_anchor_ids =
        net::x509_util::EncodeTlsRequestedTrustAnchorIDList(std::move(ids));
  }
#endif
  return config;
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
      net::HttpUtil::GenerateAcceptLanguageHeader(kAcceptLanguages);
  network_context_params->enable_zstd = true;
  network_context_params->initial_ssl_config = ChromeSSLConfig();
}

std::vector<base::FilePath> BrowserClient::GetNetworkContextsParentDirectory() {
  return {GetHomeDir()};
}

}  // namespace tewaza
