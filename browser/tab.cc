#include "tewaza/browser/tab.h"

#include <algorithm>

#include "base/strings/stringprintf.h"
#include "base/strings/utf_string_conversions.h"
#include "components/viz/common/frame_sinks/copy_output_result.h"
#include "components/input/native_web_keyboard_event.h"
#include "content/public/browser/navigation_controller.h"
#include "content/public/browser/navigation_entry.h"
#include "content/public/browser/render_widget_host_view.h"
#include "content/public/browser/web_contents.h"
#include "third_party/blink/public/common/renderer_preferences/renderer_preferences.h"
#include "third_party/blink/public/mojom/favicon/favicon_url.mojom.h"
#include "base/strings/string_number_conversions.h"
#include "third_party/skia/include/core/SkBitmap.h"
#include "third_party/skia/include/core/SkColor.h"
#include "components/permissions/permission_request_manager.h"
#include "base/supports_user_data.h"
#include "base/task/sequenced_task_runner.h"
#include "tewaza/browser/browser_client.h"
#include "tewaza/browser/dialogs.h"
#include "tewaza/browser/file_chooser.h"
#include "tewaza/browser/repost_dialog.h"
#include "tewaza/browser/media_access.h"
#include "third_party/blink/public/mojom/frame/fullscreen.mojom.h"
#include "tewaza/browser/popups.h"
#include "tewaza/browser/tab_model.h"
#include "tewaza/browser/profile.h"
#include "components/blocked_content/popup_blocker_tab_helper.h"
#include "content/public/browser/page_navigator.h"
#include "components/zoom/page_zoom.h"
#include "components/zoom/zoom_controller.h"
#include "content/public/browser/keyboard_event_processing_result.h"
#include "content/public/browser/reload_type.h"
#include "ui/events/keycodes/keyboard_codes.h"
#include "tewaza/browser/external_protocol.h"
#include "third_party/blink/public/common/input/web_input_event.h"
#include "content/public/browser/file_select_listener.h"
#include "tewaza/browser/input/driver.h"
#include "ui/base/cursor/cursor.h"
#include "ui/base/cursor/mojom/cursor_type.mojom-shared.h"
#include "ui/gfx/codec/png_codec.h"
#include "tewaza/browser/tab_window.h"
#include "ui/base/page_transition_types.h"
#include "ui/gfx/codec/jpeg_codec.h"
#include "ui/gfx/geometry/rect.h"

namespace tewaza {

namespace {

const char kTabKey[] = "tewaza-tab";

struct TabPointer : public base::SupportsUserData::Data {
  explicit TabPointer(Tab* tab) : tab(tab) {}
  raw_ptr<Tab> tab;
};

// A cursor's CSS name (what `cursor:` takes, and OSC 22).
const char* CssCursor(ui::mojom::CursorType type) {
  using T = ui::mojom::CursorType;
  switch (type) {
    case T::kHand: return "pointer";
    case T::kIBeam: return "text";
    case T::kVerticalText: return "vertical-text";
    case T::kWait: return "wait";
    case T::kProgress: return "progress";
    case T::kHelp: return "help";
    case T::kCross: return "crosshair";
    case T::kCell: return "cell";
    case T::kContextMenu: return "context-menu";
    case T::kAlias: return "alias";
    case T::kCopy: return "copy";
    case T::kMove: return "move";
    case T::kNoDrop: return "no-drop";
    case T::kNotAllowed: return "not-allowed";
    case T::kGrab: return "grab";
    case T::kGrabbing: return "grabbing";
    case T::kZoomIn: return "zoom-in";
    case T::kZoomOut: return "zoom-out";
    case T::kNone: return "none";
    case T::kColumnResize: return "col-resize";
    case T::kRowResize: return "row-resize";
    case T::kEastResize: return "e-resize";
    case T::kWestResize: return "w-resize";
    case T::kNorthResize: return "n-resize";
    case T::kSouthResize: return "s-resize";
    case T::kNorthEastResize: return "ne-resize";
    case T::kNorthWestResize: return "nw-resize";
    case T::kSouthEastResize: return "se-resize";
    case T::kSouthWestResize: return "sw-resize";
    case T::kEastWestResize: return "ew-resize";
    case T::kNorthSouthResize: return "ns-resize";
    case T::kNorthEastSouthWestResize: return "nesw-resize";
    case T::kNorthWestSouthEastResize: return "nwse-resize";
    default: return "default";  // the arrow, and custom cursors
  }
}

}  // namespace

TabHandle* Tab::Owner::AsTabHandle() {
  return nullptr;
}

// static
Tab* Tab::FromWebContents(content::WebContents* contents) {
  auto* data = contents ? static_cast<TabPointer*>(contents->GetUserData(kTabKey))
                        : nullptr;
  return data ? data->tab.get() : nullptr;
}

Tab::Tab(Owner* owner,
         std::string id,
         std::string session_id,
         std::unique_ptr<content::WebContents> contents,
         const gfx::Rect& window)
    : content::WebContentsObserver(contents.get()),
      owner_(owner),
      id_(std::move(id)),
      session_id_(std::move(session_id)),
      contents_(std::move(contents)) {
  contents_->SetDelegate(this);
  contents_->SetUserData(kTabKey, std::make_unique<TabPointer>(this));
  // Before the features that look the tab up through it.
  model_ = std::make_unique<TabModel>(this);
  // alert/confirm/prompt and "Leave site?" through Chrome's managers.
  AttachDialogs(this);
  // Chrome's per-tab features (the popup blocker).
  model_->CreateFeatures();
  // Page zoom (⌘+ ⌘- ⌘0) through Chrome's ZoomController.
  zoom::ZoomController::CreateForWebContents(contents_.get());
  // Permission requests queue and wait for an answer, as in a Chrome tab.
  permissions::PermissionRequestManager::CreateForWebContents(contents_.get());
  // Overlay scroll bars, as on a MacBook used with its trackpad (stock_mac.h).
  contents_->GetMutableRendererPrefs()->use_overlay_scrollbar = true;
  // navigator.languages: the profile's install's (Chrome's intl.accept_languages).
  contents_->GetMutableRendererPrefs()->accept_languages =
      Profile::FromBrowserContext(contents_->GetBrowserContext())
          ->install()
          .AcceptLanguages();
  // Chrome's WebRTC IP handling policy (webrtc.ip_handling_policy): behind an
  // HTTP proxy, which can't carry UDP, WebRTC uses only the proxy, so it
  // never shows this machine's address. A SOCKS5 proxy carries WebRTC's UDP
  // (proxy/proxy_relay.h), so Chrome's default stays.
  if (const auto& proxy = Profile::FromBrowserContext(contents_->GetBrowserContext())->proxy();
      proxy && !proxy->CarriesUdp()) {
    contents_->GetMutableRendererPrefs()->webrtc_ip_handling_policy =
        blink::mojom::WebRtcIpHandlingPolicy::kDisableNonProxiedUdp;
  }
  contents_->SyncRendererPrefs();
  window_ = std::make_unique<TabWindow>(this, window);
  window_->SetControl(/*agent_has_page=*/true, /*paused=*/false);
  keep_rendering_ = contents_->IncrementCapturerCount(
      window_->page_size(), /*stay_hidden=*/false, /*stay_awake=*/true,
      /*is_activity=*/false);
}

Tab::~Tab() {
  // Objects owned by the WebContents (a permission prompt) go after us.
  weak_factory_.InvalidateWeakPtrs();
  window_->SetDialog(nullptr);
  window_->SetPermissionAsk(nullptr);
  queued_dialogs_.clear();
  dialog_.reset();
  model_->WillClose();
  drivers_.clear();
  window_.reset();
  keep_rendering_.RunAndReset();
  Observe(nullptr);
  contents_->SetDelegate(nullptr);
  model_.reset();
  MediaAccessWebContentsDestroyed(contents_.get());
  contents_->RemoveUserData(kTabKey);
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
  window_->SetDialog(dialog_.get());
  window_->SetPermissionAsk(permission_ask_);
  if (!window_open_) {
    window_open_ = true;
    Changed();
  }
}

void Tab::CloseWindow() {
  window_->SetDialog(nullptr);
  window_->SetPermissionAsk(nullptr);
  window_->Hide();
  if (window_open_) {
    window_open_ = false;
    Changed();
  }
}

void Tab::SetPermissionAsk(PermissionAsk* ask) {
  permission_ask_ = ask;
  if (window_open_) {
    window_->SetPermissionAsk(ask);
  }
  Changed();
}

void Tab::ClearPermissionAsk(PermissionAsk* ask) {
  if (permission_ask_ != ask) {
    return;
  }
  permission_ask_ = nullptr;
  window_->SetPermissionAsk(nullptr);
  Changed();
}

void Tab::SetDialog(std::unique_ptr<Dialog> dialog) {
  if (dialog_) {
    DropDialog(dialog_.get());
  }
  dialog_ = std::move(dialog);
  if (window_open_) {
    window_->SetDialog(dialog_.get());
  }
  Changed();
}

void Tab::DropDialog(Dialog* dialog) {
  if (!dialog || dialog_.get() != dialog) {
    return;
  }
  window_->SetDialog(nullptr);
  // Its callers are still on the stack.
  base::SequencedTaskRunner::GetCurrentDefault()->DeleteSoon(FROM_HERE,
                                                             std::move(dialog_));
  Changed();
  if (!queued_dialogs_.empty()) {
    base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
        FROM_HERE, base::BindOnce(&Tab::ShowNextDialog, weak_factory_.GetWeakPtr()));
  }
}

void Tab::QueueDialog(std::unique_ptr<Dialog> dialog) {
  if (!dialog_) {
    SetDialog(std::move(dialog));
    return;
  }
  queued_dialogs_.push_back(std::move(dialog));
}

void Tab::RemoveDialog(Dialog* dialog) {
  if (dialog_.get() == dialog) {
    DropDialog(dialog);
    return;
  }
  for (auto it = queued_dialogs_.begin(); it != queued_dialogs_.end(); ++it) {
    if (it->get() == dialog) {
      base::SequencedTaskRunner::GetCurrentDefault()->DeleteSoon(FROM_HERE,
                                                                 std::move(*it));
      queued_dialogs_.erase(it);
      return;
    }
  }
}

void Tab::ShowNextDialog() {
  if (dialog_ || queued_dialogs_.empty()) {
    return;
  }
  std::unique_ptr<Dialog> next = std::move(queued_dialogs_.front());
  queued_dialogs_.erase(queued_dialogs_.begin());
  SetDialog(std::move(next));
}

bool Tab::AnswerDialog(const DialogAnswer& answer) {
  if (!dialog_) {
    return false;
  }
  answered_prompts_.insert(dialog_->prompt_id());
  dialog_->Answer(answer);
  return true;
}

std::vector<std::pair<int, base::DictValue>> Tab::CurrentPrompts() const {
  std::vector<std::pair<int, base::DictValue>> prompts;
  if (prompts_ended_) {
    return prompts;
  }
  if (dialog_) {
    base::DictValue json = dialog_->ToJson();
    json.Set("id", dialog_->prompt_id());
    json.Set("blocks_page", dialog_->blocks_page());
    prompts.emplace_back(dialog_->prompt_id(), std::move(json));
  }
  if (permission_ask_) {
    base::DictValue json = permission_ask_->ToJson();
    json.Set("id", permission_ask_->prompt_id());
    json.Set("kind", "permission");
    prompts.emplace_back(permission_ask_->prompt_id(), std::move(json));
  }
  if (auto* blocker =
          blocked_content::PopupBlockerTabHelper::FromWebContents(contents_.get())) {
    for (const auto& [popup_id, url] : blocker->GetBlockedPopupRequests()) {
      auto it = popup_prompt_ids_.find(popup_id);
      if (it == popup_prompt_ids_.end()) {
        continue;  // not seen yet: SyncPrompts gives it an id
      }
      prompts.emplace_back(it->second, base::DictValue()
                                           .Set("id", it->second)
                                           .Set("kind", "popup")
                                           .Set("url", url.spec()));
    }
  }
  return prompts;
}

base::ListValue Tab::Prompts() const {
  base::ListValue list;
  for (auto& [id, json] : CurrentPrompts()) {
    list.Append(std::move(json));
  }
  return list;
}

void Tab::SyncPrompts() {
  if (prompts_ended_) {
    return;
  }
  // Blocked pop-ups get their prompt ids as they appear.
  std::map<int32_t, int> popups;
  if (auto* blocker =
          blocked_content::PopupBlockerTabHelper::FromWebContents(contents_.get())) {
    for (const auto& [popup_id, url] : blocker->GetBlockedPopupRequests()) {
      auto it = popup_prompt_ids_.find(popup_id);
      popups[popup_id] =
          it != popup_prompt_ids_.end() ? it->second : NextPromptId();
    }
  }
  popup_prompt_ids_ = std::move(popups);

  std::vector<std::pair<int, base::DictValue>> now = CurrentPrompts();
  for (auto it = open_prompts_.begin(); it != open_prompts_.end();) {
    const int id = it->first;
    if (std::ranges::any_of(now, [id](const auto& p) { return p.first == id; })) {
      ++it;
      continue;
    }
    const std::string kind = it->second;
    it = open_prompts_.erase(it);
    const bool answered = answered_prompts_.erase(id) > 0;
    owner_->OnTabPromptClosed(this, id, kind, answered ? "answered" : "page");
  }
  for (auto& [id, json] : now) {
    if (open_prompts_.contains(id)) {
      continue;
    }
    const std::string* kind = json.FindString("kind");
    open_prompts_[id] = kind ? *kind : std::string();
    owner_->OnTabPromptOpened(this, std::move(json));
  }
}

base::expected<void, Tab::PromptError> Tab::AnswerPrompt(
    int id,
    const base::DictValue& answer) {
  if (prompts_ended_ || !open_prompts_.contains(id)) {
    return base::unexpected(PromptError{
        "not_found", "no open prompt " + base::NumberToString(id) +
                         " on this tab (answered, or gone)"});
  }
  if (dialog_ && dialog_->prompt_id() == id) {
    base::expected<DialogAnswer, std::string> parsed =
        DialogAnswerFromJson(*dialog_, answer);
    if (!parsed.has_value()) {
      return base::unexpected(PromptError{"bad_request", parsed.error()});
    }
    AnswerDialog(*parsed);
    return base::ok();
  }
  if (permission_ask_ && permission_ask_->prompt_id() == id) {
    const std::string* decision = answer.FindString("decision");
    answered_prompts_.insert(id);
    if (!decision || !permission_ask_->Answer(*decision)) {
      answered_prompts_.erase(id);
      return base::unexpected(PromptError{
          "bad_request",
          "decision: allow, allow_once (when offered), block, dismiss"});
    }
    return base::ok();
  }
  for (const auto& [popup_id, prompt_id] : popup_prompt_ids_) {
    if (prompt_id != id) {
      continue;
    }
    const base::Value* accept = answer.Find("accept");
    if (accept && !accept->is_bool()) {
      return base::unexpected(
          PromptError{"bad_request", "accept must be true or false"});
    }
    if (accept && !accept->GetBool()) {
      return base::ok();  // as closing Chrome's bubble: it stays listed
    }
    answered_prompts_.insert(id);
    if (!OpenBlockedPopup(popup_id)) {
      answered_prompts_.erase(id);
      break;
    }
    return base::ok();
  }
  // Open by the last sync, but not any more (its close is on its way).
  return base::unexpected(PromptError{
      "not_found", "prompt " + base::NumberToString(id) + " is gone"});
}

void Tab::EndPrompts() {
  if (prompts_ended_) {
    return;
  }
  prompts_ended_ = true;
  std::map<int, std::string> open = std::move(open_prompts_);
  open_prompts_.clear();
  for (const auto& [id, kind] : open) {
    owner_->OnTabPromptClosed(this, id, kind, "page");
  }
}

content::JavaScriptDialogManager* Tab::GetJavaScriptDialogManager(
    content::WebContents* source) {
  return DialogManagerFor(source);
}

// Chrome's FullscreenController for tab fullscreen: the window goes
// fullscreen and the page fills the screen; Esc leaves (PreHandleKeyboardEvent).
void Tab::EnterFullscreenModeForTab(content::RenderFrameHost* requesting_frame,
                                    const blink::mojom::FullscreenOptions& options) {
  if (fullscreen_) {
    return;
  }
  fullscreen_ = true;
  window_->SetFullscreen(true);
  Changed();
}

void Tab::ExitFullscreenModeForTab(content::WebContents* web_contents) {
  if (!fullscreen_) {
    return;
  }
  fullscreen_ = false;
  window_->SetFullscreen(false);
  Changed();
}

bool Tab::IsFullscreenForTabOrPending(const content::WebContents* web_contents) {
  return fullscreen_;
}

void Tab::RequestMediaAccessPermission(content::WebContents* web_contents,
                                       const content::MediaStreamRequest& request,
                                       content::MediaResponseCallback callback) {
  RequestMediaAccess(web_contents, request, std::move(callback));
}

bool Tab::CheckMediaAccessPermission(content::RenderFrameHost* render_frame_host,
                                     const url::Origin& security_origin,
                                     blink::mojom::MediaStreamType type) {
  return CheckMediaAccess(render_frame_host, security_origin, type);
}

void Tab::ShowRepostFormWarningDialog(content::WebContents* source) {
  ShowRepostDialog(this);
}

void Tab::CloseByUser(CloseReason reason) {
  // UnloadController::RunUnloadEventsHelper: the page's beforeunload first
  // (it may ask "Leave site?"); BeforeUnloadFired and CloseContents finish.
  contents_->SetClosedByUserGesture(true);
  if (contents_->NeedToFireBeforeUnloadOrUnloadEvents()) {
    closing_reason_ = reason;
    contents_->DispatchBeforeUnload(/*auto_cancel=*/false);
    return;
  }
  owner_->OnTabWantsClose(this, reason);
}

void Tab::BeforeUnloadFired(content::WebContents* tab,
                            bool proceed,
                            bool* proceed_to_fire_unload) {
  // UnloadController::BeforeUnloadFired, for one tab.
  if (!proceed) {
    tab->SetClosedByUserGesture(false);
    closing_reason_.reset();
  }
  *proceed_to_fire_unload = proceed;
}

content::WebContents* Tab::OpenFromHere(const content::OpenURLParams& params) {
  return owner_->OnTabOpensUrl(this, params);
}

void Tab::PopupsChanged() {
  Changed();
}

bool Tab::OpenBlockedPopup(int32_t id) {
  auto* blocker =
      blocked_content::PopupBlockerTabHelper::FromWebContents(contents_.get());
  if (!blocker || !blocker->GetBlockedPopupRequests().contains(id)) {
    return false;
  }
  // As a click in Chrome's bubble: the pop-up's own disposition.
  blocker->ShowBlockedPopup(id, WindowOpenDisposition::kCurrentTab);
  Changed();
  return true;
}

void Tab::CloseIfNotAlone() {
  owner_->OnTabSuggestsClose(this);
}

void Tab::OnVisibilityChanged(content::Visibility visibility) {
  if (model_) {
    model_->VisibilityChanged(visibility == content::Visibility::VISIBLE);
  }
}

void Tab::DidGetUserInteraction(const blink::WebInputEvent& event) {
  // ExternalProtocolObserver.
  if (event.GetType() != blink::WebInputEvent::Type::kGestureScrollBegin) {
    PermitExternalProtocolLaunch();
  }
}

void Tab::RunFileChooser(content::RenderFrameHost* render_frame_host,
                         scoped_refptr<content::FileSelectListener> listener,
                         const blink::mojom::FileChooserParams& params) {
  tewaza::RunFileChooser(this, render_frame_host, std::move(listener), params);
}

void Tab::EnumerateDirectory(content::WebContents* web_contents,
                             scoped_refptr<content::FileSelectListener> listener,
                             const base::FilePath& path) {
  tewaza::EnumerateDirectory(std::move(listener), path);
}

Tab::Control Tab::control() const {
  return paused_ || request_done_ ? Control::kPerson : Control::kAgent;
}

void Tab::SetPaused(bool paused) {
  if (paused_ == paused) {
    return;
  }
  paused_ = paused;
  ControlChanged();
}

void Tab::WhenAgentHasPage(base::OnceClosure run) {
  if (control() == Control::kAgent) {
    std::move(run).Run();
    return;
  }
  agent_waiters_.push_back(std::move(run));
}

void Tab::ControlChanged() {
  window_->SetControl(control() == Control::kAgent, paused_);
  Changed();
  if (control() == Control::kAgent) {
    std::vector<base::OnceClosure> waiters = std::move(agent_waiters_);
    for (base::OnceClosure& run : waiters) {
      std::move(run).Run();
    }
  }
}

void Tab::SetActivity(const std::string& text) {
  if (activity_ == text) {
    return;
  }
  activity_ = text;
  window_->SetActivity(text);
  Changed();
}

void Tab::HandMoved(double x, double y, bool pressed) {
  window_->MoveHand(x, y, pressed);
  for (Viewer& viewer : viewers_) {
    viewer.OnHandMoved(x, y, pressed);
  }
  owner_->OnTabHandMoved(this, x, y, pressed);
}

void Tab::SetPageSize(const gfx::Size& size) {
  window_->SetPageSize(size);
}

gfx::Size Tab::page_size() const {
  return window_->page_size();
}

gfx::Rect Tab::window_frame() const {
  return window_->web_frame();
}

int Tab::window_top_inset() const {
  return window_->web_top_inset();
}

void Tab::SetWindowFrame(const gfx::Rect& frame) {
  window_->SetWebFrame(frame);
}

void Tab::SetRequest(const std::string& message, base::OnceClosure done) {
  request_done_ = std::move(done);
  window_->SetRequest(message);
  ControlChanged();
}

void Tab::ClearRequest() {
  request_done_.Reset();
  window_->SetRequest(std::string());
  ControlChanged();
}

void Tab::FinishRequest() {
  if (request_done_) {
    window_->SetRequest(std::string());
    std::move(request_done_).Run();
    ControlChanged();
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
  if (!favicon_png_.empty()) {
    // Where the app gets it (from us, never from the site).
    d.Set("favicon", "/favicon/" + id_ + "?v=" + base::NumberToString(favicon_version_));
  } else {
    d.Set("favicon", base::Value());
  }
  d.Set("dialog", dialog_ ? base::Value(dialog_->ToJson()) : base::Value());
  d.Set("permission_prompt",
        permission_ask_ ? base::Value(permission_ask_->ToJson()) : base::Value());
  base::ListValue popups;
  if (auto* blocker =
          blocked_content::PopupBlockerTabHelper::FromWebContents(contents_.get())) {
    for (const auto& [popup_id, url] : blocker->GetBlockedPopupRequests()) {
      popups.Append(base::DictValue().Set("id", popup_id).Set("url", url.spec()));
    }
  }
  d.Set("blocked_popups", std::move(popups));
  d.Set("window_open", window_open());
  d.Set("control", control() == Control::kAgent ? "agent" : "person");
  d.Set("paused", paused_);
  d.Set("activity", activity_);
  d.Set("fullscreen", fullscreen_);
  return d;
}

namespace {

std::string ColorString(SkColor color) {
  return base::StringPrintf("#%02x%02x%02x", SkColorGetR(color),
                            SkColorGetG(color), SkColorGetB(color));
}

}  // namespace

base::DictValue Tab::State() const {
  content::NavigationController& nav = contents_->GetController();
  base::DictValue d;
  d.Set("url", contents_->GetVisibleURL().spec());
  d.Set("title", base::UTF16ToUTF8(contents_->GetTitle()));
  d.Set("loading", contents_->IsLoading());
  d.Set("can_go_back", nav.CanGoBack());
  d.Set("can_go_forward", nav.CanGoForward());
  if (!favicon_png_.empty()) {
    d.Set("favicon", base::DictValue()
                         .Set("url", favicon_url_.spec())
                         .Set("version", favicon_version_));
  } else {
    d.Set("favicon", base::Value());
  }
  d.Set("paused", paused_);
  d.Set("fullscreen", fullscreen_);
  const gfx::Rect frame = window_frame();
  d.Set("window", base::DictValue()
                      .Set("x", frame.x())
                      .Set("y", frame.y())
                      .Set("width", frame.width())
                      .Set("height", frame.height())
                      .Set("top_inset", window_top_inset()));
  const gfx::Size viewport = page_size();
  d.Set("viewport", base::DictValue()
                        .Set("width", viewport.width())
                        .Set("height", viewport.height()));
  content::RenderWidgetHostView* view = contents_->GetRenderWidgetHostView();
  d.Set("scale",
        view ? static_cast<double>(view->GetDeviceScaleFactor()) : 1.0);
  // Chrome's canvas is white under a transparent page.
  SkColor background = contents_->GetBackgroundColor().value_or(SK_ColorWHITE);
  if (SkColorGetA(background) != SK_AlphaOPAQUE) {
    background = SK_ColorWHITE;
  }
  d.Set("background", ColorString(background));
  const std::optional<SkColor> theme = contents_->GetThemeColor();
  d.Set("theme_color", theme && SkColorGetA(*theme) == SK_AlphaOPAQUE
                           ? base::Value(ColorString(*theme))
                           : base::Value());
  d.Set("prompts", Prompts());
  return d;
}

void Tab::Changed() {
  SyncPrompts();
  owner_->OnTabChanged(this);
  for (Viewer& viewer : viewers_) {
    viewer.OnTabChanged();
  }
}

content::WebContents* Tab::OpenURLFromTab(
    content::WebContents* source,
    const content::OpenURLParams& params,
    base::OnceCallback<void(content::NavigationHandle&)>
        navigation_handle_callback) {
  if (params.disposition != WindowOpenDisposition::kCurrentTab) {
    // ⌘-click, middle click, target=_blank without opener: a new tab in the
    // same session.
    return owner_->OnTabOpensUrl(this, params);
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
  return owner_->OnTabOpensContents(this, std::move(new_contents), target_url,
                                    disposition, user_gesture);
}

void Tab::CloseContents(content::WebContents* source) {
  // window.close() from the page, or the end of CloseByUser.
  const CloseReason reason = closing_reason_.value_or(CloseReason::kPage);
  closing_reason_.reset();
  owner_->OnTabWantsClose(this, reason);
}

namespace {

// Command plus exactly `extra` (shift/alt/control) on a key-down.
bool IsCommand(const input::NativeWebKeyboardEvent& event, int extra = 0) {
  constexpr int kMods = blink::WebInputEvent::kMetaKey |
                        blink::WebInputEvent::kShiftKey |
                        blink::WebInputEvent::kAltKey |
                        blink::WebInputEvent::kControlKey;
  return event.GetType() == blink::WebInputEvent::Type::kRawKeyDown &&
         (event.GetModifiers() & kMods) ==
             (blink::WebInputEvent::kMetaKey | extra);
}

}  // namespace

content::KeyboardEventProcessingResult Tab::PreHandleKeyboardEvent(
    content::WebContents* source,
    const input::NativeWebKeyboardEvent& event) {
  // Chrome's reserved commands (accelerator_table.cc kReservedCommandIds)
  // never reach the page. Of those, a tab on its own has Close Tab (⌘W):
  // the page's beforeunload runs first ("Leave site?"), as in Chrome.
  // ExclusiveAccessManager::HandleUserKeyEvent: Esc leaves tab fullscreen.
  if (fullscreen_ && event.GetType() == blink::WebInputEvent::Type::kRawKeyDown &&
      event.windows_key_code == ui::VKEY_ESCAPE && !event.GetModifiers()) {
    source->ExitFullscreen(/*will_cause_resize=*/true);
    return content::KeyboardEventProcessingResult::HANDLED;
  }
  if (IsCommand(event) && event.windows_key_code == ui::VKEY_W) {
    CloseByUser();
    return content::KeyboardEventProcessingResult::HANDLED;
  }
  return content::KeyboardEventProcessingResult::NOT_HANDLED;
}

bool Tab::HandleKeyboardEvent(content::WebContents* source,
                              const input::NativeWebKeyboardEvent& event) {
  // Chrome's menu shortcuts (accelerators_cocoa.mm, main_menu_builder.mm,
  // global_keyboard_shortcuts_mac.mm) for a key the page didn't use.
  if (event.GetType() != blink::WebInputEvent::Type::kRawKeyDown ||
      !(event.GetModifiers() & blink::WebInputEvent::kMetaKey)) {
    return false;
  }
  content::NavigationController& nav = source->GetController();
  if (IsCommand(event)) {
    switch (event.windows_key_code) {
      case ui::VKEY_R:  // IDC_RELOAD
        nav.Reload(content::ReloadType::NORMAL, /*check_for_repost=*/true);
        source->Focus();
        return true;
      case ui::VKEY_OEM_4:  // ⌘[ IDC_BACK
      case ui::VKEY_LEFT:   // ⌘← (delayed: only if the page didn't use it)
        if (nav.CanGoBack()) {
          nav.GoBack();
        }
        return true;
      case ui::VKEY_OEM_6:  // ⌘] IDC_FORWARD
      case ui::VKEY_RIGHT:
        if (nav.CanGoForward()) {
          nav.GoForward();
        }
        return true;
      case ui::VKEY_OEM_PERIOD:  // IDC_STOP
        source->Stop();
        return true;
      case ui::VKEY_0:  // IDC_ZOOM_NORMAL
        zoom::PageZoom::Zoom(source, content::PAGE_ZOOM_RESET);
        return true;
      case ui::VKEY_OEM_MINUS:  // IDC_ZOOM_MINUS
        zoom::PageZoom::Zoom(source, content::PAGE_ZOOM_OUT);
        return true;
      case ui::VKEY_OEM_PLUS:  // ⌘= is View > Zoom In on US keyboards
        zoom::PageZoom::Zoom(source, content::PAGE_ZOOM_IN);
        return true;
    }
  }
  if (IsCommand(event, blink::WebInputEvent::kShiftKey)) {
    switch (event.windows_key_code) {
      case ui::VKEY_R:  // IDC_RELOAD_BYPASSING_CACHE
        nav.Reload(content::ReloadType::BYPASSING_CACHE, /*check_for_repost=*/true);
        source->Focus();
        return true;
      case ui::VKEY_OEM_PLUS:  // ⇧⌘= (⌘+), IDC_ZOOM_PLUS
        zoom::PageZoom::Zoom(source, content::PAGE_ZOOM_IN);
        return true;
    }
  }
  // Chrome's Edit menu.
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
  window_->UpdateTitle();  // reload / stop, back, forward
  Changed();
}

void Tab::DidChangeThemeColor() {
  window_->UpdateTitle();  // the bar takes the page's color
  owner_->OnTabColorsChanged(this);
}

void Tab::OnBackgroundColorChanged() {
  window_->UpdateTitle();
  owner_->OnTabColorsChanged(this);
}

void Tab::DidChangeCursor(const ui::Cursor& cursor) {
  const std::string name = CssCursor(cursor.type());
  if (name == cursor_) {
    return;
  }
  cursor_ = name;
  owner_->OnTabCursorChanged(this);
  for (Viewer& viewer : viewers_) {
    viewer.OnCursorChanged();
  }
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
  owner_->OnTabStoppedLoading(this);
}

void Tab::DidUpdateFaviconURL(
    content::RenderFrameHost* render_frame_host,
    const std::vector<blink::mojom::FaviconURLPtr>& candidates,
    blink::mojom::FaviconUpdateReason reason) {
  if (render_frame_host != contents_->GetPrimaryMainFrame()) {
    return;
  }
  SetFaviconCandidates(candidates);
}

void Tab::PrimaryPageChanged(content::Page& page) {
  // A page back from the back/forward cache doesn't send its favicons
  // again: they're the ones content kept for it. A new page sends them
  // when it has them (at least the default /favicon.ico).
  const std::vector<blink::mojom::FaviconURLPtr>& candidates =
      contents_->GetFaviconURLs();
  if (!candidates.empty()) {
    SetFaviconCandidates(candidates);
  }
}

void Tab::SetFaviconCandidates(
    const std::vector<blink::mojom::FaviconURLPtr>& candidates) {
  // Favicons first (as the page lists them), then touch icons.
  std::vector<GURL> urls;
  for (bool touch : {false, true}) {
    for (const auto& candidate : candidates) {
      const bool is_favicon =
          candidate->icon_type == blink::mojom::FaviconIconType::kFavicon;
      if (candidate->icon_url.is_valid() && is_favicon != touch) {
        urls.push_back(candidate->icon_url);
      }
    }
  }
  if (!urls.empty() && urls.front() == favicon_url_ && !favicon_png_.empty()) {
    return;  // the same icon
  }
  favicon_candidates_ = std::move(urls);
  favicon_next_ = 0;
  DownloadNextFavicon();
}

void Tab::DownloadNextFavicon() {
  if (favicon_next_ >= favicon_candidates_.size()) {
    // None of them loaded: no favicon (the app shows a generic one).
    if (!favicon_png_.empty()) {
      favicon_png_.clear();
      favicon_url_ = GURL();
      ++favicon_version_;
      Changed();
    }
    return;
  }
  const GURL url = favicon_candidates_[favicon_next_++];
  contents_->DownloadImage(
      url, /*is_favicon=*/true, gfx::Size(32, 32), /*max_bitmap_size=*/256,
      /*bypass_cache=*/false,
      base::BindOnce(
          [](base::WeakPtr<Tab> self, int id, int http_status, const GURL& url,
             const std::vector<SkBitmap>& bitmaps,
             const std::vector<gfx::Size>& sizes) {
            if (self) {
              self->OnFaviconDownloaded(url, http_status, bitmaps, sizes);
            }
          },
          weak_factory_.GetWeakPtr()));
}

void Tab::OnFaviconDownloaded(GURL url,
                              int http_status,
                              const std::vector<SkBitmap>& bitmaps,
                              const std::vector<gfx::Size>& sizes) {
  // The bitmap closest to 32 px (preferring larger), for crisp display.
  const SkBitmap* best = nullptr;
  int best_score = 0;
  for (const SkBitmap& bitmap : bitmaps) {
    if (bitmap.drawsNothing()) {
      continue;
    }
    const int side = std::max(bitmap.width(), bitmap.height());
    const int score = side >= 32 ? 1000 - side : side;
    if (!best || score > best_score) {
      best = &bitmap;
      best_score = score;
    }
  }
  std::optional<std::vector<uint8_t>> png =
      best ? gfx::PNGCodec::EncodeBGRASkBitmap(*best, /*discard_transparency=*/false)
           : std::nullopt;
  if (!png || png->empty()) {
    DownloadNextFavicon();
    return;
  }
  favicon_url_ = url;
  favicon_png_ = std::move(*png);
  ++favicon_version_;
  Changed();
}

}  // namespace tewaza
