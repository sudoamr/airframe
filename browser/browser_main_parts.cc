#include "airside/browser/browser_main_parts.h"

#include "build/build_config.h"


#include "base/functional/bind.h"
#include "base/functional/callback_helpers.h"
#include "base/run_loop.h"
#include "content/public/browser/network_quality_observer_factory.h"
#include "base/feature_list.h"
#include "content/public/browser/network_service_instance.h"
#include "content/public/browser/text_input_state_hook.h"
#include "media/base/localized_strings.h"
#include "net/base/features.h"
#include "net/dns/public/dns_over_https_config.h"
#include "net/dns/public/insecure_dns_mode.h"
#include "net/dns/public/secure_dns_mode.h"
#include "services/network/public/mojom/network_service.mojom.h"
#include "services/network/public/cpp/network_quality_tracker.h"
#include "airside/app/host_config.h"
#include "services/device/public/cpp/geolocation/buildflags.h"
#include "airside/browser/dialogs.h"
#include "airside/browser/mocks/media_router.h"
#include "airside/browser/app.h"
#include "airside/browser/chrome_strings.h"
#include "airside/browser/clipboard.h"
#include "airside/browser/permissions.h"

#include "airside/browser/geolocation.h"
#include "airside/browser/google_voices_engine.h"
#include "airside/browser/system_permissions.h"
#include "airside/browser/tab.h"
#include "airside/browser/widevine.h"
#include "ui/display/screen.h"

#if BUILDFLAG(IS_LINUX)
#include "airside/browser/quit_signals_linux.h"
#endif

namespace airframe {

namespace {
BrowserMainParts* g_parts = nullptr;

// Chrome's names for media's audio devices (chrome/common/media/
// media_resource_provider.cc): the "Default" in "Default - <device>" that
// enumerateDevices() labels carry. The browser's own UI is en-US.
std::u16string MediaLocalizedString(media::MessageId message_id) {
  if (message_id == media::DEFAULT_AUDIO_DEVICE_NAME) {
    return chrome_strings::kDEFAULT_AUDIO_DEVICE_NAME;
  }
  return std::u16string();
}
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
#if BUILDFLAG(IS_MAC)
  screen_ = std::make_unique<display::ScopedNativeScreen>();
#endif
  network_quality_tracker_ = std::make_unique<network::NetworkQualityTracker>(
      base::BindRepeating(&content::GetNetworkService));
  network_quality_observer_ =
      content::CreateNetworkQualityObserver(network_quality_tracker_.get());
  RegisterWidevine();
  // Pages' clipboard: the lib's own, never the person's.
  InstallClipboard();
  // As Chrome's browser process does (ChromeBrowserMainParts).
  media::SetLocalizedStringProvider(&MediaLocalizedString);
  // //components/permissions' embedder hooks, before any profile asks.
  permissions_client_ = std::make_unique<PermissionsClient>();
  CreateSystemGeolocationPermissionManager();
  // macOS's camera and microphone permissions for the app, read once now.
  RefreshSystemMediaPermissions(base::DoNothing());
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
  // What a tab's focused field takes, for a viewer's keyboard.
  content::SetTextInputStateHook(&Tab::OnTextInputState);
  app_ = std::make_unique<App>(GetHostConfig().runtime);
  return 0;
}

void BrowserMainParts::WillRunMainMessageLoop(
    std::unique_ptr<base::RunLoop>& run_loop) {
  app_->Start(run_loop->QuitClosure());
  WatchQuitSignals();
}

void BrowserMainParts::PostMainMessageLoopRun() {
  app_.reset();  // the host's server, then the tabs and profiles
  content::SetTextInputStateHook(nullptr);
  ShutdownClipboard();
  network_quality_observer_.reset();
  network_quality_tracker_.reset();
#if BUILDFLAG(IS_MAC)
  screen_.reset();
#else
  quit_signals_.reset();
  display::Screen::SetScreenInstance(nullptr);
  own_screen_.reset();
#endif
}

}  // namespace airframe
