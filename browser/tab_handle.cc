#include "airside/browser/tab_handle.h"

#include <algorithm>
#include <climits>
#include <optional>
#include <string_view>
#include <utility>
#include <vector>

#include "base/compiler_specific.h"
#include "base/functional/bind.h"
#include "base/json/json_reader.h"
#include "base/json/json_writer.h"
#include "base/task/sequenced_task_runner.h"
#include "base/time/time.h"
#include "components/viz/common/frame_sinks/copy_output_result.h"
#include "content/public/browser/navigation_controller.h"
#include "content/public/browser/navigation_entry.h"
#include "content/public/browser/page_navigator.h"
#include "content/public/browser/reload_type.h"
#include "content/public/browser/render_widget_host_view.h"
#include "content/public/browser/session_storage_namespace_handle.h"
#include "content/public/browser/web_contents.h"
#include "airside/browser/app.h"
#include "build/build_config.h"
#include "airside/browser/c_api.h"
#include "airside/browser/capture_handle.h"
#include "airside/browser/person_input.h"
#include "airside/browser/profile_handle.h"
#include "airside/browser/tab_discard.h"
#include "airside/browser/tab_history.h"
#include "airside/browser/tab_window_state.h"
#include "third_party/skia/include/core/SkBitmap.h"
#include "ui/gfx/codec/jpeg_codec.h"
#include "ui/gfx/codec/png_codec.h"
#include "ui/gfx/codec/webp_codec.h"
#include "ui/gfx/geometry/size.h"
#include "url/gurl.h"
#include "url/url_constants.h"

namespace airframe {

namespace {

const char* ReasonName(Tab::CloseReason reason) {
  switch (reason) {
    case Tab::CloseReason::kHost:
      return "host";
    case Tab::CloseReason::kPage:
      return "page";
    case Tab::CloseReason::kKeyboard:
      return "keyboard";
    case Tab::CloseReason::kProfile:
      return "profile";
  }
  return "host";
}

const char* DispositionName(WindowOpenDisposition disposition) {
  switch (disposition) {
    case WindowOpenDisposition::kNewBackgroundTab:
      return "new_background_tab";
    case WindowOpenDisposition::kNewPopup:
      return "new_popup";
    case WindowOpenDisposition::kNewWindow:
      return "new_window";
    default:
      return "new_foreground_tab";
  }
}

// Runs the host's image callback from the loop, with `bytes` or nothing.
void DeliverImage(airframe_image_cb done,
                  void* userdata,
                  std::optional<std::vector<uint8_t>> bytes) {
  App* app = App::Get();
  if (!app) {
    return;  // the lib has quit
  }
  app->Queue(base::BindOnce(
      [](airframe_image_cb done, void* userdata,
         std::optional<std::vector<uint8_t>> bytes) {
        if (bytes && !bytes->empty()) {
          done(userdata, bytes->data(), bytes->size());
        } else {
          done(userdata, nullptr, 0);
        }
      },
      done, userdata, std::move(bytes)));
}

}  // namespace

GURL UrlFromUserText(const char* text) {
  if (!text) {
    return GURL(url::kAboutBlankURL);
  }
  GURL url(text);
  if (url.is_valid() && url.has_scheme()) {
    return url;
  }
  if (std::string_view(text).find("://") != std::string_view::npos) {
    return GURL();  // a scheme, and still no URL
  }
  return GURL(std::string("https://") + text);
}

TabHandle::TabHandle(ProfileHandle* profile,
                     TabHandle* opener,
                     std::unique_ptr<content::WebContents> contents,
                     const gfx::Rect& window,
                     void* userdata,
                     std::unique_ptr<RestoredHistory> restore)
    : profile_(profile),
      opener_(opener ? opener->weak_factory_.GetWeakPtr()
                     : base::WeakPtr<TabHandle>()),
      userdata_(userdata),
      tab_(std::make_unique<Tab>(this, std::move(contents), window,
                                 std::move(restore))) {
  // A saved profile's tabs keep their sessionStorage on disk when the app
  // quits, for the host to restore them (as Chrome's session service marks
  // its tabs'); a tab the host or the page closes lets it go.
  if (!profile_->temporary()) {
    tab_->contents()
        ->GetController()
        .GetDefaultSessionStorageNamespace()
        ->SetShouldPersist(true);
  }
  ScheduleStateCheck();
}

TabHandle::~TabHandle() {
  // The app is quitting with it open (no event), or it closed already.
  captures_.clear();
  person_.reset();
  tab_.reset();
}

void TabHandle::Load() {
  if (tab_) {
    tab_->Load();
  }
}

const char* TabHandle::Discard() {
  if (!tab_) {
    return "closed";
  }
  if (const char* reason = CannotDiscardReason(*tab_)) {
    return reason;
  }
  // As Chrome's Memory Saver discards a tab (TabLifecycleUnit::FinishDiscard,
  // Chrome's desktop default): a new WebContents with no renderer takes the
  // old one's history and sessionStorage, marked discarded so its page sees
  // document.wasDiscarded once it loads (Tab::Load); the old one's renderer
  // ends at once if it holds nothing else, then the old one goes.
  content::WebContents* old_contents = tab_->contents();
  content::WebContents::CreateParams create(old_contents->GetBrowserContext());
  create.desired_renderer_state =
      content::WebContents::CreateParams::kNoRendererProcess;
  create.last_active_time = old_contents->GetLastActiveTime();
  create.last_active_time_ticks = old_contents->GetLastActiveTimeTicks();
  std::unique_ptr<content::WebContents> contents =
      content::WebContents::Create(create);
  content::WebContents* raw_contents = contents.get();
  old_contents->AboutToBeDiscarded(raw_contents);
  raw_contents->GetController().CopyStateFrom(&old_contents->GetController(),
                                               /*needs_reload=*/false);
  AttemptFastKillForDiscard(old_contents);
  raw_contents->SetWasDiscarded(true);
  // Its viewers and the person's input were the old page's (none: only an
  // unused tab is discarded).
  EndCaptures();
  person_.reset();
  auto tab = std::make_unique<Tab>(this, std::move(contents),
                                   tab_->window_frame(), nullptr,
                                   /*discarded=*/true);
  tab->AdoptFrom(*tab_);
  if (!profile_->temporary()) {
    raw_contents->GetController()
        .GetDefaultSessionStorageNamespace()
        ->SetShouldPersist(true);
  }
  std::unique_ptr<Tab> old = std::exchange(tab_, std::move(tab));
  old.reset();
  raw_contents->NotifyWasDiscarded();
  ScheduleStateCheck();
  return nullptr;
}

std::vector<uint8_t> TabHandle::History() {
  return tab_ ? tab_->History() : std::vector<uint8_t>();
}

bool TabHandle::Navigate(const char* text) {
  const GURL url = UrlFromUserText(text);
  if (!tab_ || !text || !url.is_valid()) {
    return false;
  }
  tab_->Navigate(url);
  return true;
}

void TabHandle::Go(airframe_nav_e nav) {
  if (!tab_) {
    return;
  }
  // A viewer's toolbar buttons (back, forward, reload, stop), on the
  // page once it's there.
  tab_->Load();
  content::WebContents* contents = tab_->contents();
  content::NavigationController& controller = contents->GetController();
  switch (nav) {
    case AIRFRAME_NAV_BACK:
      if (controller.CanGoBack()) {
        controller.GoBack();
      }
      break;
    case AIRFRAME_NAV_FORWARD:
      if (controller.CanGoForward()) {
        controller.GoForward();
      }
      break;
    case AIRFRAME_NAV_RELOAD:
      controller.Reload(content::ReloadType::NORMAL,
                        /*check_for_repost=*/true);
      contents->Focus();
      break;
    case AIRFRAME_NAV_STOP:
      contents->Stop();
      break;
  }
}

bool TabHandle::GoToEntry(int entry_id) {
  if (!tab_ || entry_id <= 0) {
    return false;
  }
  tab_->Load();
  content::NavigationController& controller = tab_->contents()->GetController();
  for (int i = 0; i < controller.GetEntryCount(); ++i) {
    if (controller.GetEntryAtIndex(i)->GetUniqueID() == entry_id) {
      if (i != controller.GetLastCommittedEntryIndex()) {
        controller.GoToIndex(i);
      }
      return true;
    }
  }
  return false;
}

std::string TabHandle::StateJson() {
  if (!tab_) {
    return state_.empty() ? "{}" : state_;
  }
  return base::WriteJson(tab_->State()).value_or("{}");
}

airframe_window_t TabHandle::Window() {
  airframe_window_t window = {};
  if (!tab_) {
    return window;
  }
  const gfx::Rect frame = tab_->window_frame();
  window.bounds = {frame.x(), frame.y(), frame.width(), frame.height()};
  window.top_inset = tab_->window_top_inset();
  return window;
}

void TabHandle::SetWindowBounds(const airframe_rect_t& bounds) {
  if (!tab_ || bounds.width <= 0 || bounds.height <= 0) {
    return;
  }
  tab_->SetWindowFrame(
      gfx::Rect(bounds.x, bounds.y, bounds.width, bounds.height));
  ScheduleStateCheck();
}

void TabHandle::SetPageSize(int width, int height) {
  if (!tab_ || width < 0 || height < 0 || (width == 0) != (height == 0)) {
    return;
  }
  if (tab_->SetPageSize(gfx::Size(width, height))) {
    ScheduleStateCheck();
  }
}

void TabHandle::Screenshot(const airframe_image_options_t& options,
                           airframe_image_cb done,
                           void* userdata) {
  if (!done) {
    return;
  }
  if (tab_ && !tab_->loaded()) {
    // Nothing to picture yet: a restored tab loads only when used.
    tab_->Load();
  }
  content::RenderWidgetHostView* view =
      tab_ ? tab_->contents()->GetRenderWidgetHostView() : nullptr;
  const gfx::Size view_size =
      view ? view->GetViewBounds().size() : gfx::Size();
  if (view_size.IsEmpty()) {
    DeliverImage(done, userdata, std::nullopt);
    return;
  }
  // The viewport at device resolution, or `width` px wide.
  gfx::Size out;
  if (options.width > 0) {
    const int width = static_cast<int>(options.width);
    out = gfx::Size(width, std::max(1, width * view_size.height() /
                                           view_size.width()));
  }
  const airframe_image_format_e format = options.format;
  const int quality =
      options.quality == 0 ? 80 : std::min<int>(100, options.quality);
  // A copy of the compositor's frame, as Chrome's tab capture makes:
  // thumbnails take the last one and wait less for it.
  // TODO(capture): content has no public call to ask for a fresh frame
  // first; keep_rendering_ keeps frames current, so both copy the latest.
  view->CopyFromSurface(
      gfx::Rect(), out,
      options.last_frame ? base::Seconds(2) : base::Seconds(3),
      base::BindOnce(
          [](base::WeakPtr<Tab> tab, airframe_image_cb done, void* userdata,
             airframe_image_format_e format, int quality,
             const content::CopyFromSurfaceResult& result) {
            if (!result.has_value() || result->bitmap.drawsNothing()) {
              DeliverImage(done, userdata, std::nullopt);
              return;
            }
            if (tab) {
              tab->DidCopySurface();
            }
            const SkBitmap& bitmap = result->bitmap;
            DeliverImage(done, userdata,
                         format == AIRFRAME_IMAGE_JPEG
                             ? gfx::JPEGCodec::Encode(bitmap, quality)
                         : format == AIRFRAME_IMAGE_WEBP
                             ? gfx::WebpCodec::Encode(bitmap, quality)
                             : gfx::PNGCodec::EncodeBGRASkBitmap(
                                   bitmap, /*discard_transparency=*/true));
          },
          tab_->GetWeakPtr(), done, userdata, format, quality));
}

void TabHandle::Close(bool as_person) {
  if (!tab_) {
    return;
  }
  if (as_person) {
    // As ⌘W: beforeunload may ask first; OnTabWantsClose comes if it goes.
    tab_->CloseByUser(Tab::CloseReason::kHost);
    return;
  }
  CloseNow(Tab::CloseReason::kHost);
}

void TabHandle::Answer(uint64_t prompt_id,
                       const char* answer,
                       airframe_reply_cb reply,
                       void* userdata) {
  App* app = App::Get();
  auto fail = [&](std::string_view code, std::string_view message) {
    if (reply) {
      app->Reply(reply, userdata, false, ErrorJson(code, message));
    }
  };
  if (!tab_) {
    fail("closed", "the tab closed");
    return;
  }
  std::optional<base::Value> json =
      answer ? base::JSONReader::Read(answer, base::JSON_PARSE_RFC)
             : std::optional<base::Value>(base::DictValue());
  if (!json || !json->is_dict()) {
    fail("bad_request", "the answer must be a JSON object");
    return;
  }
  if (prompt_id == 0 || prompt_id > static_cast<uint64_t>(INT_MAX)) {
    fail("not_found", "no such prompt");
    return;
  }
  base::expected<void, Tab::PromptError> result =
      tab_->AnswerPrompt(static_cast<int>(prompt_id), json->GetDict());
  if (!result.has_value()) {
    fail(result.error().code, result.error().message);
    return;
  }
  if (reply) {
    app->Reply(reply, userdata, true, "{}");
  }
}

CaptureHandle* TabHandle::StartCapture(const airframe_capture_config_t& config) {
  const bool format_ok =
      config.format == AIRFRAME_FRAME_BGRA ||
      config.format == AIRFRAME_FRAME_SKIA ||
      (config.format == AIRFRAME_FRAME_LAYER && BUILDFLAG(IS_MAC));
  if (!tab_ || !config.frame || !format_ok || config.in_flight > 8) {
    return nullptr;
  }
  // Someone looks at it: a restored tab loads, as a selected one does.
  tab_->Load();
  captures_.push_back(std::make_unique<CaptureHandle>(this, config));
  // Where the pointer is now, for a viewer that just came.
  EmitCursor();
  return captures_.back().get();
}

void TabHandle::StopCapture(CaptureHandle* capture) {
  auto it = std::ranges::find_if(
      captures_, [&](const auto& running) { return running.get() == capture; });
  if (it == captures_.end()) {
    return;  // stopped already, or ended with its tab
  }
  (*it)->Stop();
  base::SequencedTaskRunner::GetCurrentDefault()->DeleteSoon(FROM_HERE,
                                                             std::move(*it));
  captures_.erase(it);
}

void TabHandle::EndCaptures() {
  for (std::unique_ptr<CaptureHandle>& capture : captures_) {
    capture->End();
    base::SequencedTaskRunner::GetCurrentDefault()->DeleteSoon(
        FROM_HERE, std::move(capture));
  }
  captures_.clear();
}

bool TabHandle::PersonInput(const char* json) {
  if (!tab_ || !json) {
    return false;
  }
  std::optional<base::DictValue> event =
      base::JSONReader::ReadDict(json, base::JSON_PARSE_RFC);
  if (!event) {
    return false;
  }
  tab_->Load();
  if (!person_) {
    person_ = std::make_unique<airframe::PersonInput>(tab_.get());
  }
  return person_->Handle(*event);
}

void TabHandle::SetPaused(bool paused) {
  if (tab_) {
    tab_->SetPaused(paused);
  }
}

void TabHandle::CloseNow(Tab::CloseReason reason) {
  if (!tab_) {
    return;
  }
  // Closed for good (not with its profile, nor the app): its
  // sessionStorage goes with it.
  if (reason != Tab::CloseReason::kProfile) {
    tab_->contents()
        ->GetController()
        .GetDefaultSessionStorageNamespace()
        ->SetShouldPersist(false);
  }
  // Its captures and prompts end first (frame NULL; prompt.closed,
  // "page"), then the tab.
  EndCaptures();
  person_.reset();
  tab_->EndPrompts();
  state_ = base::WriteJson(tab_->State()).value_or("{}");
  tab_.reset();
  App* app = App::Get();
  app->Emit(profile_->handle(), handle(),
            base::DictValue()
                .Set("type", "tab.closed")
                .Set("reason", ReasonName(reason)),
            base::BindOnce(&ProfileHandle::RemoveTab, profile_->AsWeakPtr(),
                           base::Unretained(this)));
}

void TabHandle::OnTabChanged(Tab* tab) {
  ScheduleStateCheck();
}

void TabHandle::OnTabColorsChanged(Tab* tab) {
  ScheduleStateCheck();
}

void TabHandle::OnTabHandMoved(Tab* tab, double x, double y, bool pressed) {
  if (captures_.empty()) {
    return;
  }
  App::Get()->Emit(profile_->handle(), handle(),
                   base::DictValue()
                       .Set("type", "tab.hand")
                       .Set("x", x)
                       .Set("y", y)
                       .Set("pressed", pressed));
}

void TabHandle::OnTabCursorChanged(Tab* tab) {
  if (!captures_.empty()) {
    EmitCursor();
  }
}

void TabHandle::EmitCursor() {
  App::Get()->Emit(profile_->handle(), handle(),
                   base::DictValue()
                       .Set("type", "tab.cursor")
                       .Set("cursor", tab_->cursor()));
}

void TabHandle::OnTabPromptOpened(Tab* tab, base::DictValue prompt) {
  App::Get()->Emit(profile_->handle(), handle(),
                   base::DictValue()
                       .Set("type", "prompt.opened")
                       .Set("prompt", std::move(prompt)));
}

void TabHandle::OnTabCopied(Tab* tab, base::DictValue copy) {
  copy.Set("type", "tab.copied");
  App::Get()->Emit(profile_->handle(), handle(), copy);
}

void TabHandle::OnTabEvent(Tab* tab, base::DictValue event) {
  App::Get()->Emit(profile_->handle(), handle(), event);
}

void TabHandle::OnTabPromptClosed(Tab* tab,
                                  int id,
                                  const std::string& kind,
                                  const char* reason) {
  App::Get()->Emit(profile_->handle(), handle(),
                   base::DictValue()
                       .Set("type", "prompt.closed")
                       .Set("id", id)
                       .Set("kind", kind)
                       .Set("reason", reason));
}

content::WebContents* TabHandle::OnTabOpensUrl(
    Tab* opener,
    const content::OpenURLParams& params) {
  if (!profile_->profile()) {
    return nullptr;  // closing
  }
  content::WebContents::CreateParams create(
      opener->contents()->GetBrowserContext());
  TabHandle* opened = profile_->AddTab(
      this, content::WebContents::Create(create), gfx::Rect());
  EmitOpened(opened, params.url, params.disposition, params.user_gesture);
  opened->tab()->contents()->GetController().LoadURLWithParams(
      content::NavigationController::LoadURLParams(params));
  return opened->tab()->contents();
}

content::WebContents* TabHandle::OnTabOpensContents(
    Tab* opener,
    std::unique_ptr<content::WebContents> contents,
    const GURL& url,
    WindowOpenDisposition disposition,
    bool user_gesture) {
  if (!profile_->profile()) {
    return nullptr;  // closing
  }
  TabHandle* opened = profile_->AddTab(this, std::move(contents), gfx::Rect());
  EmitOpened(opened, url, disposition, user_gesture);
  return opened->tab()->contents();
}

void TabHandle::EmitOpened(TabHandle* opened,
                           const GURL& url,
                           WindowOpenDisposition disposition,
                           bool user_gesture) {
  App::Get()->Emit(profile_->handle(), opened->handle(),
                   base::DictValue()
                       .Set("type", "tab.opened")
                       .Set("url", url.spec())
                       .Set("disposition", DispositionName(disposition))
                       .Set("user_gesture", user_gesture));
}

void TabHandle::OnTabWantsClose(Tab* tab, Tab::CloseReason reason) {
  // Not from inside the WebContents' own call.
  base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
      FROM_HERE, base::BindOnce(&TabHandle::CloseNow,
                                weak_factory_.GetWeakPtr(), reason));
}

void TabHandle::OnTabSuggestsClose(Tab* tab) {
  App::Get()->Emit(profile_->handle(), handle(),
                   base::DictValue()
                       .Set("type", "tab.close_suggested")
                       .Set("reason", "opened_app"));
}

TabHandle* TabHandle::AsTabHandle() {
  return this;
}

void TabHandle::ScheduleStateCheck() {
  if (state_check_pending_) {
    return;
  }
  state_check_pending_ = true;
  base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
      FROM_HERE,
      base::BindOnce(&TabHandle::CheckState, weak_factory_.GetWeakPtr()));
}

void TabHandle::CheckState() {
  state_check_pending_ = false;
  if (!tab_) {
    return;
  }
  base::DictValue state = tab_->State();
  std::string json = base::WriteJson(state).value_or("{}");
  if (json == state_) {
    return;
  }
  state_ = std::move(json);
  App::Get()->Emit(profile_->handle(), handle(),
                   base::DictValue()
                       .Set("type", "tab.updated")
                       .Set("tab", std::move(state)));
}

}  // namespace airframe

// ---- The C API: tabs ------------------------------------------------------

airframe_tab_t* airframe_tab_new(airframe_profile_t* profile,
                             const airframe_tab_config_t* config) {
  if (!profile) {
    return nullptr;
  }
  const airframe_tab_config_t empty = {};
  airframe::TabHandle* tab =
      airframe::ProfileHandle::From(profile)->NewTab(config ? *config : empty);
  return tab ? tab->handle() : nullptr;
}

void airframe_tab_close(airframe_tab_t* tab, bool as_person) {
  if (tab) {
    airframe::TabHandle::From(tab)->Close(as_person);
  }
}

void* airframe_tab_userdata(airframe_tab_t* tab) {
  return tab ? airframe::TabHandle::From(tab)->userdata() : nullptr;
}

void airframe_tab_set_userdata(airframe_tab_t* tab, void* userdata) {
  if (tab) {
    airframe::TabHandle::From(tab)->set_userdata(userdata);
  }
}

airframe_profile_t* airframe_tab_profile(airframe_tab_t* tab) {
  return tab ? airframe::TabHandle::From(tab)->profile()->handle() : nullptr;
}

airframe_tab_t* airframe_tab_opener(airframe_tab_t* tab) {
  airframe::TabHandle* opener =
      tab ? airframe::TabHandle::From(tab)->opener() : nullptr;
  return opener ? opener->handle() : nullptr;
}

void airframe_tab_load(airframe_tab_t* tab) {
  if (tab) {
    airframe::TabHandle::From(tab)->Load();
  }
}

void airframe_tab_set_viewport_only_raster(airframe_tab_t* tab,
                                           bool viewport_only) {
  if (auto* page = tab ? airframe::TabHandle::From(tab)->tab() : nullptr) {
    page->SetViewportOnlyRaster(viewport_only);
  }
}

bool airframe_tab_set_background(airframe_tab_t* tab, bool background) {
  auto* page = tab ? airframe::TabHandle::From(tab)->tab() : nullptr;
  if (!page || !page->loaded()) {
    return false;
  }
  if (background && airframe::CannotDiscardReason(*page)) {
    return false;
  }
  page->SetRendering(!background);
  if (background) {
    page->contents()->WasHidden();
  } else {
    page->contents()->WasShown();
  }
  return true;
}

const char* airframe_tab_discard(airframe_tab_t* tab) {
  return tab ? airframe::TabHandle::From(tab)->Discard() : "closed";
}

airframe_bytes_t airframe_tab_history(airframe_tab_t* tab) {
  std::vector<uint8_t> bytes =
      tab ? airframe::TabHandle::From(tab)->History() : std::vector<uint8_t>();
  if (bytes.empty()) {
    return {nullptr, 0};
  }
  uint8_t* ptr = new uint8_t[bytes.size()];
  std::ranges::copy(bytes, ptr);
  return {ptr, bytes.size()};
}

bool airframe_tab_navigate(airframe_tab_t* tab, const char* url) {
  return tab && airframe::TabHandle::From(tab)->Navigate(url);
}

void airframe_tab_go(airframe_tab_t* tab, airframe_nav_e nav) {
  if (tab) {
    airframe::TabHandle::From(tab)->Go(nav);
  }
}

bool airframe_tab_go_to_entry(airframe_tab_t* tab, int entry_id) {
  return tab && airframe::TabHandle::From(tab)->GoToEntry(entry_id);
}

airframe_string_t airframe_tab_state(airframe_tab_t* tab) {
  return airframe::ToCString(tab ? airframe::TabHandle::From(tab)->StateJson()
                               : std::string("{}"));
}

airframe_bytes_t airframe_tab_favicon(airframe_tab_t* tab) {
  airframe::Tab* open = tab ? airframe::TabHandle::From(tab)->tab() : nullptr;
  if (!open || open->favicon_png().empty()) {
    return {nullptr, 0};
  }
  const std::vector<uint8_t>& png = open->favicon_png();
  uint8_t* ptr = new uint8_t[png.size()];
  std::ranges::copy(png, ptr);
  return {ptr, png.size()};
}

airframe_window_t airframe_tab_window(airframe_tab_t* tab) {
  if (!tab) {
    return airframe_window_t{};
  }
  return airframe::TabHandle::From(tab)->Window();
}

void airframe_tab_set_window_bounds(airframe_tab_t* tab, airframe_rect_t bounds) {
  if (tab) {
    airframe::TabHandle::From(tab)->SetWindowBounds(bounds);
  }
}

int32_t airframe_chrome_top_inset(void) {
  return airframe::RowFor(airframe::WindowMode::kWindowed).reported_top_inset;
}

void airframe_tab_set_page_size(airframe_tab_t* tab,
                              int32_t width,
                              int32_t height) {
  if (tab) {
    airframe::TabHandle::From(tab)->SetPageSize(width, height);
  }
}

void airframe_tab_answer(airframe_tab_t* tab,
                       uint64_t prompt_id,
                       const char* answer,
                       airframe_reply_cb reply,
                       void* userdata) {
  if (!tab) {
    return;
  }
  airframe::TabHandle::From(tab)->Answer(prompt_id, answer, reply, userdata);
}

void airframe_tab_screenshot(airframe_tab_t* tab,
                           const airframe_image_options_t* options,
                           airframe_image_cb done,
                           void* userdata) {
  if (!tab) {
    return;
  }
  const airframe_image_options_t defaults = {};
  airframe::TabHandle::From(tab)->Screenshot(options ? *options : defaults,
                                           done, userdata);
}

airframe_capture_t* airframe_tab_capture_start(
    airframe_tab_t* tab,
    const airframe_capture_config_t* config) {
  if (!tab || !config) {
    return nullptr;
  }
  airframe::CaptureHandle* capture =
      airframe::TabHandle::From(tab)->StartCapture(*config);
  return capture ? capture->handle() : nullptr;
}

void airframe_capture_ack(airframe_capture_t* capture) {
  if (capture) {
    airframe::CaptureHandle::From(capture)->Ack();
  }
}

void airframe_capture_stop(airframe_capture_t* capture) {
  if (capture) {
    airframe::CaptureHandle* handle = airframe::CaptureHandle::From(capture);
    handle->tab()->StopCapture(handle);
  }
}

bool airframe_tab_person_input(airframe_tab_t* tab, const char* event) {
  return tab && airframe::TabHandle::From(tab)->PersonInput(event);
}

void airframe_tab_set_paused(airframe_tab_t* tab, bool paused) {
  if (tab) {
    airframe::TabHandle::From(tab)->SetPaused(paused);
  }
}
