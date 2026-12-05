#include "tewaza/browser/browser_main_parts.h"

#include "base/run_loop.h"
#include "tewaza/app/paths_mac.h"
#include "tewaza/browser/engine.h"
#include "tewaza/browser/server.h"
#include "ui/display/screen.h"

namespace tewaza {

BrowserMainParts::BrowserMainParts() = default;
BrowserMainParts::~BrowserMainParts() = default;

int BrowserMainParts::PreMainMessageLoopRun() {
  screen_ = std::make_unique<display::ScopedNativeScreen>();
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
  screen_.reset();
}

}  // namespace tewaza
