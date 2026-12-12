#ifndef AIRSIDE_APP_MAIN_DELEGATE_H_
#define AIRSIDE_APP_MAIN_DELEGATE_H_

#include <memory>
#include <optional>
#include <vector>

#include "airside/text/buildflags.h"

#include "content/public/app/content_main_delegate.h"

namespace airframe {

class BrowserClient;
class ContentClient;
class RendererClient;

// Runs in every process. Creates the per-process clients and sets up logging
// and resources. No Chrome browser layer anywhere.
class MainDelegate : public content::ContentMainDelegate {
 public:
  MainDelegate();
  MainDelegate(const MainDelegate&) = delete;
  MainDelegate& operator=(const MainDelegate&) = delete;
  ~MainDelegate() override;

  // content::ContentMainDelegate:
  std::optional<int> BasicStartupComplete() override;
  void PreSandboxStartup() override;
  std::optional<int> PreBrowserMain() override;
  content::ContentClient* CreateContentClient() override;
  content::ContentBrowserClient* CreateContentBrowserClient() override;
  content::ContentRendererClient* CreateContentRendererClient() override;
#if BUILDFLAG(AIRSIDE_WIN_TEXT)
  void ZygoteStarting(
      std::vector<std::unique_ptr<content::ZygoteForkDelegate>>* delegates)
      override;
#endif

 private:
  std::unique_ptr<ContentClient> content_client_;
  std::unique_ptr<BrowserClient> browser_client_;
  std::unique_ptr<RendererClient> renderer_client_;
};

}  // namespace airframe

#endif  // AIRSIDE_APP_MAIN_DELEGATE_H_
