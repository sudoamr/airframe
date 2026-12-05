#ifndef TEWAZA_BROWSER_TAB_H_
#define TEWAZA_BROWSER_TAB_H_

#include <map>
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

class SkBitmap;

namespace tewaza {

class Driver;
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
  bool window_open() const { return window_open_; }
  const std::vector<uint8_t>& favicon_png() const { return favicon_png_; }

  void Navigate(const GURL& url);
  void OpenWindow();
  void CloseWindow();
  // While the tab is shown to the user: a message in its window with a Done
  // button; `done` runs when they press it or close the window.
  void SetRequest(const std::string& message, base::OnceClosure done);
  void ClearRequest();
  void FinishRequest();
  // A person's hands on this tab (created on first use), by person name.
  Driver* DriverFor(const std::string& person);
  // PNG of the whole viewport at device resolution.
  void CaptureScreenshot(ThumbnailCallback callback);
  // JPEG of the last frame, `width` px wide. nullopt if nothing rendered yet.
  void CaptureThumbnail(int width, ThumbnailCallback callback);
  base::DictValue ToJson() const;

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
  bool HandleKeyboardEvent(content::WebContents* source,
                           const input::NativeWebKeyboardEvent& event) override;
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
  std::unique_ptr<TabWindow> window_;  // always present; shown on request
  bool window_open_ = false;
  base::OnceClosure request_done_;
  // The page's favicon, downloaded the way Chrome downloads favicons (the
  // page's own network context), as PNG; candidates in the page's order.
  void DownloadNextFavicon();
  void OnFaviconDownloaded(GURL url,
                           int http_status,
                           const std::vector<SkBitmap>& bitmaps,
                           const std::vector<gfx::Size>& sizes);
  std::vector<GURL> favicon_candidates_;
  size_t favicon_next_ = 0;
  GURL favicon_url_;
  std::vector<uint8_t> favicon_png_;
  int favicon_version_ = 0;
  std::map<std::string, std::unique_ptr<Driver>> drivers_;
  base::WeakPtrFactory<Tab> weak_factory_{this};
};

}  // namespace tewaza

#endif  // TEWAZA_BROWSER_TAB_H_
