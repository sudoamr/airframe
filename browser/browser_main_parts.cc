#include "tewaza/browser/browser_main_parts.h"

#include "base/functional/bind.h"
#include "base/run_loop.h"
#include "content/public/browser/network_quality_observer_factory.h"
#include "content/public/browser/network_service_instance.h"
#include "services/network/public/cpp/network_quality_tracker.h"
#include "tewaza/app/paths_mac.h"
#include "services/device/public/cpp/geolocation/buildflags.h"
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
  // Chrome's Google speech voices next to the system's.
  GoogleVoices::Install();
  engine_ = std::make_unique<Engine>(GetHomeDir());
  server_ = std::make_unique<Server>(engine_.get(), GetHomeDir());
  return 0;
}

void BrowserMainParts::WillRunMainMessageLoop(
    std::unique_ptr<base::RunLoop>& run_loop) {
  engine_->set_quit_closure(run_loop->QuitClosure());
}

void BrowserMainParts::PostMainMessageLoopRun() {
  server_.reset();
  engine_.reset();
  network_quality_observer_.reset();
  network_quality_tracker_.reset();
  screen_.reset();
}

}  // namespace tewaza
