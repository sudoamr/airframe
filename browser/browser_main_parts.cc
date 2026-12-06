#include "tewaza/browser/browser_main_parts.h"

#include <dispatch/dispatch.h>
#include <signal.h>

#include "base/functional/bind.h"
#include "base/run_loop.h"
#include "content/public/browser/network_quality_observer_factory.h"
#include "base/feature_list.h"
#include "content/public/browser/network_service_instance.h"
#include "net/base/features.h"
#include "net/dns/public/dns_over_https_config.h"
#include "net/dns/public/insecure_dns_mode.h"
#include "net/dns/public/secure_dns_mode.h"
#include "services/network/public/mojom/network_service.mojom.h"
#include "services/network/public/cpp/network_quality_tracker.h"
#include "tewaza/app/paths_mac.h"
#include "services/device/public/cpp/geolocation/buildflags.h"
#include "tewaza/browser/dialogs.h"
#include "tewaza/browser/mocks/media_router.h"
#include "tewaza/browser/engine.h"
#include "tewaza/browser/permissions.h"

#include "tewaza/browser/geolocation_mac.h"
#include "tewaza/browser/google_voices_mac.h"
#include "tewaza/browser/server.h"
#include "tewaza/browser/widevine.h"
#include "ui/display/screen.h"

namespace tewaza {

namespace {
BrowserMainParts* g_parts = nullptr;
}  // namespace

BrowserMainParts::BrowserMainParts() {
  g_parts = this;
}

BrowserMainParts::~BrowserMainParts() {
  g_parts = nullptr;
}

// static
network::NetworkQualityTracker* BrowserMainParts::network_quality_tracker() {
  return g_parts ? g_parts->network_quality_tracker_.get() : nullptr;
}

int BrowserMainParts::PreMainMessageLoopRun() {
  screen_ = std::make_unique<display::ScopedNativeScreen>();
  network_quality_tracker_ = std::make_unique<network::NetworkQualityTracker>(
      base::BindRepeating(&content::GetNetworkService));
  network_quality_observer_ =
      content::CreateNetworkQualityObserver(network_quality_tracker_.get());
  RegisterWidevine();
  // //components/permissions' embedder hooks, before any profile asks.
  permissions_client_ = std::make_unique<PermissionsClient>();
  CreateSystemGeolocationPermissionManager();
  // DNS as Chrome configures it (chrome/browser/net/stub_resolver_config_reader.cc,
  // defaults): its own DNS client, secure DNS "automatic" (upgrades to DoH when
  // the system's resolver offers it), HTTPS records too (Encrypted Client
  // Hello keys, HTTP/3 hints).
  content::GetNetworkService()->ConfigureStubHostResolver(
      base::FeatureList::IsEnabled(net::features::kAsyncDns)
          ? net::InsecureDnsMode::kEnabledBuiltIn
          : net::InsecureDnsMode::kDisabled,
      /*happy_eyeballs_v3_enabled=*/false, net::SecureDnsMode::kAutomatic,
      net::DnsOverHttpsConfig(), /*additional_dns_types_enabled=*/true,
      /*fallback_doh_nameservers=*/{});
  // Keyed-service factories, before any profile (Chrome: EnsureBrowser-
  // ContextKeyedServiceFactoriesBuilt).
  mocks::InstallMediaRouterFactory();
  // "Leave site?" dialogs (Chrome installs its views factory here).
  InstallAppModalDialogFactory();
  // Chrome's Google speech voices next to the system's.
  GoogleVoices::Install();
  engine_ = std::make_unique<Engine>(GetHomeDir());
  server_ = std::make_unique<Server>(engine_.get(), GetHomeDir());
  return 0;
}

void BrowserMainParts::WillRunMainMessageLoop(
    std::unique_ptr<base::RunLoop>& run_loop) {
  engine_->set_quit_closure(run_loop->QuitClosure());
  // SIGTERM, SIGINT, SIGHUP: quit cleanly, as Chrome does
  // (chrome_browser_main_posix.cc), so what's pending reaches the disk.
  for (int sig : {SIGTERM, SIGINT, SIGHUP}) {
    signal(sig, SIG_IGN);
    dispatch_source_t source =
        dispatch_source_create(DISPATCH_SOURCE_TYPE_SIGNAL, sig, 0, dispatch_get_main_queue());
    base::WeakPtr<Engine> engine = engine_->AsWeakPtr();
    dispatch_source_set_event_handler(source, ^{
      if (engine) {
        engine->Quit();
      }
    });
    dispatch_resume(source);
  }
}

void BrowserMainParts::PostMainMessageLoopRun() {
  server_.reset();
  engine_.reset();
  network_quality_observer_.reset();
  network_quality_tracker_.reset();
  screen_.reset();
}

}  // namespace tewaza
