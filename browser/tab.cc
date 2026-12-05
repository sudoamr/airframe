#include "tewaza/browser/tab.h"

#include "base/strings/utf_string_conversions.h"
#include "components/viz/common/frame_sinks/copy_output_result.h"
#include "components/input/native_web_keyboard_event.h"
#include "content/public/browser/navigation_controller.h"
#include "content/public/browser/navigation_entry.h"
#include "content/public/browser/render_widget_host_view.h"
#include "content/public/browser/web_contents.h"
#include "third_party/blink/public/common/renderer_preferences/renderer_preferences.h"
#include "third_party/blink/public/mojom/favicon/favicon_url.mojom.h"
#include "third_party/skia/include/core/SkBitmap.h"
#include "tewaza/browser/browser_client.h"
#include "tewaza/browser/engine.h"
#include "tewaza/browser/input/driver.h"
#include "ui/gfx/codec/png_codec.h"
#include "tewaza/browser/tab_window_mac.h"
#include "ui/base/page_transition_types.h"
#include "ui/gfx/codec/jpeg_codec.h"
#include "ui/gfx/geometry/rect.h"

namespace tewaza {

Tab::Tab(Engine* engine,
         std::string id,
         std::string session_id,
         std::unique_ptr<content::WebContents> contents)
    : content::WebContentsObserver(contents.get()),
      engine_(engine),
      id_(std::move(id)),
      session_id_(std::move(session_id)),
      contents_(std::move(contents)) {
  contents_->SetDelegate(this);
  // navigator.languages and Accept-Language, as Chrome's defaults.
  contents_->GetMutableRendererPrefs()->accept_languages =
      BrowserClient::kAcceptLanguages;
  contents_->SyncRendererPrefs();
  window_ = std::make_unique<TabWindow>(this);
  keep_rendering_ = contents_->IncrementCapturerCount(
      window_->page_size(), /*stay_hidden=*/false, /*stay_awake=*/true,
      /*is_activity=*/false);
}

Tab::~Tab() {
  drivers_.clear();
  window_.reset();
  keep_rendering_.RunAndReset();
  Observe(nullptr);
  contents_->SetDelegate(nullptr);
}

void Tab::Navigate(const GURL& url) {
  // Exactly what typing in an address bar does.
  content::NavigationController::LoadURLParams params(url);
  params.transition_type = ui::PageTransitionFromInt(
      ui::PAGE_TRANSITION_TYPED | ui::PAGE_TRANSITION_FROM_ADDRESS_BAR);
  contents_->GetController().LoadURLWithParams(params);
  contents_->Focus();
}

void Tab::OpenWindow() {
  window_->Show();
  if (!window_open_) {
    window_open_ = true;
    Changed();
  }
}

void Tab::CloseWindow() {
  window_->Hide();
  if (window_open_) {
    window_open_ = false;
    Changed();
  }
}

void Tab::SetRequest(const std::string& message, base::OnceClosure done) {
  request_done_ = std::move(done);
  window_->SetRequest(message);
}

void Tab::ClearRequest() {
  request_done_.Reset();
  window_->SetRequest(std::string());
}

void Tab::FinishRequest() {
  if (request_done_) {
    window_->SetRequest(std::string());
    std::move(request_done_).Run();
  }
}

void Tab::CaptureThumbnail(int width, ThumbnailCallback callback) {
  content::RenderWidgetHostView* view = contents_->GetRenderWidgetHostView();
  if (!view || width <= 0) {
    std::move(callback).Run(std::nullopt);
    return;
  }
  const gfx::Size view_size = view->GetViewBounds().size();
  if (view_size.IsEmpty()) {
    std::move(callback).Run(std::nullopt);
    return;
  }
  const gfx::Size out(width, width * view_size.height() / view_size.width());
  view->CopyFromSurface(
      gfx::Rect(), out, base::Seconds(2),
      base::BindOnce(
          [](ThumbnailCallback callback,
             const content::CopyFromSurfaceResult& result) {
            if (!result.has_value() || result->bitmap.drawsNothing()) {
              std::move(callback).Run(std::nullopt);
              return;
            }
            std::move(callback).Run(
                gfx::JPEGCodec::Encode(result->bitmap, /*quality=*/80));
          },
          std::move(callback)));
}

Driver* Tab::DriverFor(const std::string& person) {
  auto& driver = drivers_[person];
  if (!driver) {
    driver = std::make_unique<Driver>(contents_.get(), person);
  }
  return driver.get();
}

void Tab::CaptureScreenshot(ThumbnailCallback callback) {
  content::RenderWidgetHostView* view = contents_->GetRenderWidgetHostView();
  if (!view) {
    std::move(callback).Run(std::nullopt);
    return;
  }
  view->CopyFromSurface(
      gfx::Rect(), gfx::Size(), base::Seconds(3),
      base::BindOnce(
          [](ThumbnailCallback callback,
             const content::CopyFromSurfaceResult& result) {
            if (!result.has_value() || result->bitmap.drawsNothing()) {
              std::move(callback).Run(std::nullopt);
              return;
            }
            std::move(callback).Run(gfx::PNGCodec::EncodeBGRASkBitmap(
                result->bitmap, /*discard_transparency=*/true));
          },
          std::move(callback)));
}

base::DictValue Tab::ToJson() const {
  base::DictValue d;
  d.Set("id", id_);
  d.Set("session_id", session_id_);
  d.Set("url", contents_->GetVisibleURL().spec());
  d.Set("title", base::UTF16ToUTF8(contents_->GetTitle()));
  d.Set("loading", contents_->IsLoading());
  if (favicon_.is_valid()) {
    d.Set("favicon", favicon_.spec());
  } else {
    d.Set("favicon", base::Value());
  }
  d.Set("agent", base::Value());   // set by the agent engine (later)
  d.Set("status", base::Value());  // set by the agent engine (later)
  d.Set("window_open", window_open());
  return d;
}

void Tab::Changed() {
  engine_->OnTabChanged(this);
}

content::WebContents* Tab::OpenURLFromTab(
    content::WebContents* source,
    const content::OpenURLParams& params,
    base::OnceCallback<void(content::NavigationHandle&)>
        navigation_handle_callback) {
  if (params.disposition != WindowOpenDisposition::kCurrentTab) {
    // ⌘-click, middle click, target=_blank without opener: a new tab in the
    // same session.
    return engine_->OpenTabFromTab(this, params);
  }
  base::WeakPtr<content::NavigationHandle> handle =
      source->GetController().LoadURLWithParams(
          content::NavigationController::LoadURLParams(params));
  if (handle && navigation_handle_callback) {
    std::move(navigation_handle_callback).Run(*handle);
  }
  return source;
}

content::WebContents* Tab::AddNewContents(
    content::WebContents* source,
    std::unique_ptr<content::WebContents> new_contents,
    const GURL& target_url,
    WindowOpenDisposition disposition,
    const blink::mojom::WindowFeatures& window_features,
    bool user_gesture,
    bool* was_blocked) {
  // window.open() and popups (OAuth, payment): adopt them as tabs.
  return engine_->AdoptContents(this, std::move(new_contents));
}

void Tab::CloseContents(content::WebContents* source) {
  // window.close() from the page.
  engine_->CloseTabSoon(id_);
}

bool Tab::HandleKeyboardEvent(content::WebContents* source,
                              const input::NativeWebKeyboardEvent& event) {
  // What Chrome's Edit menu does with a Command shortcut the page didn't use.
  if (event.GetType() != blink::WebInputEvent::Type::kRawKeyDown ||
      !(event.GetModifiers() & blink::WebInputEvent::kMetaKey)) {
    return false;
  }
  const bool shift = event.GetModifiers() & blink::WebInputEvent::kShiftKey;
  const bool alt = event.GetModifiers() & blink::WebInputEvent::kAltKey;
  switch (event.windows_key_code) {
    case 'A':
      source->SelectAll();
      return true;
    case 'C':
      source->Copy();
      return true;
    case 'X':
      source->Cut();
      return true;
    case 'V':
      shift && alt ? source->PasteAndMatchStyle() : source->Paste();
      return true;
    case 'Z':
      shift ? source->Redo() : source->Undo();
      return true;
  }
  return false;
}

void Tab::LoadingStateChanged(content::WebContents* source,
                              bool should_show_loading_ui) {
  Changed();
}

void Tab::NavigationStateChanged(content::WebContents* source,
                                 content::InvalidateTypes changed_flags) {
  if (changed_flags & (content::INVALIDATE_TYPE_URL |
                       content::INVALIDATE_TYPE_TITLE)) {
    window_->UpdateTitle();
    Changed();
  }
}

void Tab::TitleWasSet(content::NavigationEntry* entry) {
  Changed();
}

void Tab::DidStopLoading() {
  Changed();
  engine_->OnTabThumbnailChanged(this);
}

void Tab::DidUpdateFaviconURL(
    content::RenderFrameHost* render_frame_host,
    const std::vector<blink::mojom::FaviconURLPtr>& candidates,
    blink::mojom::FaviconUpdateReason reason) {
  for (const auto& candidate : candidates) {
    if (candidate->icon_url.is_valid()) {
      favicon_ = candidate->icon_url;
      Changed();
      return;
    }
  }
}

}  // namespace tewaza
