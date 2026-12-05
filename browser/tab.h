#ifndef TEWAZA_BROWSER_TAB_H_
#define TEWAZA_BROWSER_TAB_H_

#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "base/functional/callback.h"
#include "base/functional/callback_helpers.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/weak_ptr.h"
#include "base/values.h"
#include "content/public/browser/web_contents_delegate.h"
#include "content/public/browser/web_contents_observer.h"
#include "ui/gfx/geometry/size.h"
#include "url/gurl.h"

namespace tewaza {

class Engine;
class TabWindow;

// One page. Lives in the background with no window; it keeps rendering at its
// virtual window size, so pages see a visible tab. tab.open_window shows it in
// a real window, where the user's own mouse and keyboard reach it directly.
class Tab : public content::WebContentsDelegate,
            public content::WebContentsObserver {
 public:
  using ThumbnailCallback =
      base::OnceCallback<void(std::optional<std::vector<uint8_t>> jpeg)>;

  // The size background tabs render at (a typical laptop browser viewport).
  static constexpr gfx::Size kDefaultSize{1280, 800};

  Tab(Engine* engine,
      std::string id,
      std::string session_id,
      std::unique_ptr<content::WebContents> contents);
  Tab(const Tab&) = delete;
  Tab& operator=(const Tab&) = delete;
  ~Tab() override;

  const std::string& id() const { return id_; }
  const std::string& session_id() const { return session_id_; }
  content::WebContents* contents() const { return contents_.get(); }
  bool window_open() const { return window_ != nullptr; }

  void Navigate(const GURL& url);
  void OpenWindow();
  void CloseWindow();
  // JPEG of the last frame, `width` px wide. nullopt if nothing rendered yet.
  void CaptureThumbnail(int width, ThumbnailCallback callback);
  base::DictValue ToJson() const;

  // Called by TabWindow when the user closes the window.
  void OnWindowClosed();

  // content::WebContentsDelegate:
  content::WebContents* OpenURLFromTab(
      content::WebContents* source,
      const content::OpenURLParams& params,
      base::OnceCallback<void(content::NavigationHandle&)>
          navigation_handle_callback) override;
  content::WebContents* AddNewContents(
      content::WebContents* source,
      std::unique_ptr<content::WebContents> new_contents,
      const GURL& target_url,
      WindowOpenDisposition disposition,
      const blink::mojom::WindowFeatures& window_features,
      bool user_gesture,
      bool* was_blocked) override;
  void CloseContents(content::WebContents* source) override;
  void LoadingStateChanged(content::WebContents* source,
                           bool should_show_loading_ui) override;
  void NavigationStateChanged(content::WebContents* source,
                              content::InvalidateTypes changed_flags) override;

  // content::WebContentsObserver:
  void TitleWasSet(content::NavigationEntry* entry) override;
  void DidStopLoading() override;
  void DidUpdateFaviconURL(
      content::RenderFrameHost* render_frame_host,
      const std::vector<blink::mojom::FaviconURLPtr>& candidates,
      blink::mojom::FaviconUpdateReason reason) override;

 private:
  void Changed();

  const raw_ptr<Engine> engine_;
  const std::string id_;
  std::string session_id_;
  std::unique_ptr<content::WebContents> contents_;
  // Keeps the renderer producing frames while no window shows the tab.
  base::ScopedClosureRunner keep_rendering_;
  std::unique_ptr<TabWindow> window_;
  GURL favicon_;
  base::WeakPtrFactory<Tab> weak_factory_{this};
};

}  // namespace tewaza

#endif  // TEWAZA_BROWSER_TAB_H_
