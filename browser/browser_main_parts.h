#ifndef TEWAZA_BROWSER_BROWSER_MAIN_PARTS_H_
#define TEWAZA_BROWSER_BROWSER_MAIN_PARTS_H_

#include <memory>

#include "content/public/browser/browser_main_parts.h"

namespace tewaza {

class Engine;
class Server;

// Brings up the engine and the API server. No windows at startup; tabs are
// created through the API.
class BrowserMainParts : public content::BrowserMainParts {
 public:
  BrowserMainParts();
  BrowserMainParts(const BrowserMainParts&) = delete;
  BrowserMainParts& operator=(const BrowserMainParts&) = delete;
  ~BrowserMainParts() override;

  // content::BrowserMainParts:
  void PreCreateMainMessageLoop() override;  // browser_main_parts_mac.mm
  int PreMainMessageLoopRun() override;
  void WillRunMainMessageLoop(
      std::unique_ptr<base::RunLoop>& run_loop) override;
  void PostMainMessageLoopRun() override;

 private:
  std::unique_ptr<Engine> engine_;
  std::unique_ptr<Server> server_;
};

}  // namespace tewaza

#endif  // TEWAZA_BROWSER_BROWSER_MAIN_PARTS_H_
