#ifndef TEWAZA_BROWSER_BROWSER_MAIN_PARTS_H_
#define TEWAZA_BROWSER_BROWSER_MAIN_PARTS_H_

#include <memory>

#include "build/build_config.h"
#include "content/public/browser/browser_main_parts.h"
#include "services/network/public/cpp/network_quality_tracker.h"

namespace display {
class Screen;
class ScopedNativeScreen;
}

namespace tewaza {

class PermissionsClient;

class Engine;
class QuitSignals;
class Server;

// Brings up the engine and the API server. No windows at startup; tabs are
// created through the API.
class BrowserMainParts : public content::BrowserMainParts {
 public:
  BrowserMainParts();
  BrowserMainParts(const BrowserMainParts&) = delete;
  BrowserMainParts& operator=(const BrowserMainParts&) = delete;
  ~BrowserMainParts() override;

  // Shared by every profile's client hints (ECT, RTT, downlink).
  static network::NetworkQualityTracker* network_quality_tracker();

  // content::BrowserMainParts:
  void PreCreateMainMessageLoop() override;  // browser_main_parts_<os>
  int PreMainMessageLoopRun() override;
  void WillRunMainMessageLoop(
      std::unique_ptr<base::RunLoop>& run_loop) override;
  void PostMainMessageLoopRun() override;
#if BUILDFLAG(IS_LINUX)
  void PostCreateMainMessageLoop() override;  // browser_main_parts_linux
  void PostDestroyThreads() override;
#endif

 private:
  // SIGTERM, SIGINT, SIGHUP quit cleanly, as in Chrome
  // (chrome_browser_main_posix.cc). browser_main_parts_<os>.
  void WatchQuitSignals();

  // Views (and tabs) need a display::Screen; it must outlive them.
#if BUILDFLAG(IS_MAC)
  std::unique_ptr<display::ScopedNativeScreen> screen_;  // the real one
#else
  std::unique_ptr<display::Screen> own_screen_;  // screen_linux.h
#endif
  std::unique_ptr<PermissionsClient> permissions_client_;
  std::unique_ptr<network::NetworkQualityTracker> network_quality_tracker_;
  std::unique_ptr<network::NetworkQualityTracker::RTTAndThroughputEstimatesObserver>
      network_quality_observer_;
  std::unique_ptr<Engine> engine_;
  std::unique_ptr<Server> server_;
#if BUILDFLAG(IS_LINUX)
  std::unique_ptr<QuitSignals> quit_signals_;
#endif
};

}  // namespace tewaza

#endif  // TEWAZA_BROWSER_BROWSER_MAIN_PARTS_H_
