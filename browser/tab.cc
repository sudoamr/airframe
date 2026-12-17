#include "airside/browser/tab.h"

#include <algorithm>

#include "base/feature_list.h"
#include "base/strings/stringprintf.h"
#include "airside/browser/skp_capture.h"
#include "build/build_config.h"
#include "base/strings/utf_string_conversions.h"
#include "components/viz/common/frame_sinks/copy_output_result.h"
#include "components/input/native_web_keyboard_event.h"
#include "base/functional/bind.h"
#include "content/public/browser/navigation_controller.h"
#include "content/public/browser/navigation_details.h"
#include "content/public/browser/navigation_handle.h"
#include "ui/base/page_transition_types.h"
#include "content/public/browser/navigation_entry.h"
#include "content/public/browser/render_frame_host.h"
#include "content/public/browser/render_process_host.h"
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
#include "airside/browser/browser_client.h"
#include "airside/browser/clipboard.h"
#include "airside/browser/dialogs.h"
#include "airside/browser/file_chooser.h"
#include "airside/browser/repost_dialog.h"
#include "airside/browser/media_access.h"
#include "third_party/blink/public/mojom/frame/fullscreen.mojom.h"
#include "airside/browser/menus.h"
#include "airside/browser/popups.h"
#include "airside/browser/tab_discard.h"
#include "airside/browser/tab_model.h"
#include "airside/browser/network/tab_network.h"
#include "base/process/kill.h"
#include "third_party/blink/public/mojom/devtools/console_message.mojom-shared.h"
#include "airside/browser/install.h"
#include "airside/browser/profile.h"
#include "components/blocked_content/popup_blocker_tab_helper.h"
#include "content/public/browser/page_navigator.h"
#include "components/zoom/page_zoom.h"
#include "components/zoom/zoom_controller.h"
#include "content/public/browser/keyboard_event_processing_result.h"
#include "content/public/browser/reload_type.h"
#include "ui/events/keycodes/keyboard_codes.h"
#include "airside/browser/external_protocol.h"
#include "third_party/blink/public/common/input/web_input_event.h"
#include "content/public/browser/file_select_listener.h"
#include "airside/browser/input/driver.h"
#include "ui/base/cursor/cursor.h"
#include "ui/base/cursor/mojom/cursor_type.mojom-shared.h"
#include "content/public/browser/focused_node_details.h"
#include "ui/base/ime/mojom/text_input_state.mojom.h"
#include "ui/base/ime/text_input_action.h"
#include "ui/base/ime/text_input_flags.h"
#include "ui/base/ime/text_input_mode.h"
#include "ui/base/ime/text_input_type.h"
#include "ui/gfx/codec/png_codec.h"
#include "airside/browser/tab_history.h"
#include "airside/browser/tab_window.h"
#include "airside/common/skp_capture.mojom.h"
#include "mojo/public/cpp/bindings/associated_remote.h"
#include "third_party/blink/public/common/associated_interfaces/associated_interface_provider.h"
#include "content/public/browser/restore_type.h"
#include "ui/base/page_transition_types.h"
#include "ui/gfx/geometry/rect.h"

namespace airframe {

namespace {

const char kTabKey[] = "airside-tab";

BASE_FEATURE(kAirsideIdleReclaim, base::FEATURE_ENABLED_BY_DEFAULT);

#if BUILDFLAG(IS_MAC)
BASE_FEATURE(kAirsideEarlyCopyRedraw, base::FEATURE_ENABLED_BY_DEFAULT);
#endif

BASE_FEATURE(kAirsideOnDemandRaster,
             BUILDFLAG(IS_MAC) ? base::FEATURE_ENABLED_BY_DEFAULT
                               : base::FEATURE_DISABLED_BY_DEFAULT);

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

// What the focused field takes, as a viewer's keyboard needs it (TabState's
// focus), in HTML's words; nullopt if no field has focus. Never its value.
std::optional<base::DictValue> TextInputJson(
    const ui::mojom::TextInputState* state) {
  if (!state || state->type == ui::TEXT_INPUT_TYPE_NONE) {
    return std::nullopt;
  }
  const char* type = "text";
  switch (state->type) {
    case ui::TEXT_INPUT_TYPE_PASSWORD: type = "password"; break;
    case ui::TEXT_INPUT_TYPE_SEARCH: type = "search"; break;
    case ui::TEXT_INPUT_TYPE_EMAIL: type = "email"; break;
    case ui::TEXT_INPUT_TYPE_NUMBER: type = "number"; break;
    case ui::TEXT_INPUT_TYPE_TELEPHONE: type = "tel"; break;
    case ui::TEXT_INPUT_TYPE_URL: type = "url"; break;
    case ui::TEXT_INPUT_TYPE_DATE: type = "date"; break;
    case ui::TEXT_INPUT_TYPE_DATE_TIME:
    case ui::TEXT_INPUT_TYPE_DATE_TIME_LOCAL: type = "datetime-local"; break;
    case ui::TEXT_INPUT_TYPE_MONTH: type = "month"; break;
    case ui::TEXT_INPUT_TYPE_TIME: type = "time"; break;
    case ui::TEXT_INPUT_TYPE_WEEK: type = "week"; break;
    case ui::TEXT_INPUT_TYPE_TEXT_AREA: type = "textarea"; break;
    case ui::TEXT_INPUT_TYPE_CONTENT_EDITABLE: type = "contenteditable"; break;
    default: break;
  }
  base::DictValue d;
  d.Set("type", type);
  const uint32_t flags = state->flags;
  // A field that was a password (its "show password" button) still is.
  d.Set("password",
        state->type == ui::TEXT_INPUT_TYPE_PASSWORD ||
            (flags & (ui::TEXT_INPUT_FLAG_HAS_BEEN_PASSWORD |
                      ui::TEXT_INPUT_FLAG_HAS_BEEN_CUSTOM_PASSWORD)) != 0);
  d.Set("multiline", state->type == ui::TEXT_INPUT_TYPE_TEXT_AREA ||
                         state->type == ui::TEXT_INPUT_TYPE_CONTENT_EDITABLE);
  const char* mode = nullptr;
  switch (state->mode) {
    case ui::TEXT_INPUT_MODE_NONE: mode = "none"; break;
    case ui::TEXT_INPUT_MODE_TEXT: mode = "text"; break;
    case ui::TEXT_INPUT_MODE_TEL: mode = "tel"; break;
    case ui::TEXT_INPUT_MODE_URL: mode = "url"; break;
    case ui::TEXT_INPUT_MODE_EMAIL: mode = "email"; break;
    case ui::TEXT_INPUT_MODE_NUMERIC: mode = "numeric"; break;
    case ui::TEXT_INPUT_MODE_DECIMAL: mode = "decimal"; break;
    case ui::TEXT_INPUT_MODE_SEARCH: mode = "search"; break;
    default: break;
  }
  if (mode) {
    d.Set("inputmode", mode);
  }
  const char* action = nullptr;
  switch (state->action) {
    case ui::TextInputAction::kEnter: action = "enter"; break;
    case ui::TextInputAction::kDone: action = "done"; break;
    case ui::TextInputAction::kGo: action = "go"; break;
    case ui::TextInputAction::kNext: action = "next"; break;
    case ui::TextInputAction::kPrevious: action = "previous"; break;
    case ui::TextInputAction::kSearch: action = "search"; break;
    case ui::TextInputAction::kSend: action = "send"; break;
    default: break;
  }
  if (action) {
    d.Set("enterkeyhint", action);
  }
  if (flags & ui::TEXT_INPUT_FLAG_AUTOCORRECT_ON) {
    d.Set("autocorrect", true);
  } else if (flags & ui::TEXT_INPUT_FLAG_AUTOCORRECT_OFF) {
    d.Set("autocorrect", false);
  }
  if (flags & ui::TEXT_INPUT_FLAG_SPELLCHECK_ON) {
    d.Set("spellcheck", true);
  } else if (flags & ui::TEXT_INPUT_FLAG_SPELLCHECK_OFF) {
    d.Set("spellcheck", false);
  }
  if (flags & ui::TEXT_INPUT_FLAG_AUTOCAPITALIZE_NONE) {
    d.Set("autocapitalize", "none");
  } else if (flags & ui::TEXT_INPUT_FLAG_AUTOCAPITALIZE_CHARACTERS) {
    d.Set("autocapitalize", "characters");
  } else if (flags & ui::TEXT_INPUT_FLAG_AUTOCAPITALIZE_WORDS) {
    d.Set("autocapitalize", "words");
  } else if (flags & ui::TEXT_INPUT_FLAG_AUTOCAPITALIZE_SENTENCES) {
    d.Set("autocapitalize", "sentences");
  }
  return d;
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

struct Tab::Presentation {
  mojo::AssociatedRemote<mojom::SkpCapturer> remote;
  base::OneShotTimer timeout;
  std::vector<base::OnceCallback<void(bool)>> waiters;
};

Tab::Tab(Owner* owner,
         std::unique_ptr<content::WebContents> contents,
         const gfx::Rect& window,
         std::unique_ptr<RestoredHistory> restore,
         bool discarded)
    : content::WebContentsObserver(contents.get()),
      owner_(owner),
      contents_(std::move(contents)),
      restore_(std::move(restore)),
      discarded_(discarded) {
  contents_->SetDelegate(this);
  contents_->SetUserData(kTabKey, std::make_unique<TabPointer>(this));
  // Before the features that look the tab up through it.
  model_ = std::make_unique<TabModel>(this);
  // Its requests find it through their frame (network/proxy.h).
  network_ = std::make_unique<TabNetwork>(this);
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
  SetWebRtcPolicy();
  contents_->SyncRendererPrefs();
  window_ = std::make_unique<TabWindow>(this, window);
  if (loaded()) {
    SetRendering(true);
  }
}

void Tab::SetViewportOnlyRaster(bool viewport_only) {
  if (viewport_only_raster_ == viewport_only) {
    return;
  }
  viewport_only_raster_ = viewport_only;
  ApplyRasterPolicy();
}

void Tab::SetStreaming(bool streaming) {
  if (streaming_ != streaming) {
    streaming_ = streaming;
    ApplyRasterPolicy();
  }
}

base::ScopedClosureRunner Tab::BeginTool() {
  ++pending_tools_;
  reclaim_.Stop();
  return base::ScopedClosureRunner(base::BindOnce(&Tab::EndTool, GetWeakPtr()));
}

void Tab::EndTool() {
  --pending_tools_;
  ScheduleReclaim();
}

void Tab::ScheduleReclaim() {
  if (!pending_tools_ && viewport_only_raster_ && needs_presentation_ &&
      base::FeatureList::IsEnabled(kAirsideIdleReclaim)) {
    // Don't throw away the warm working set between closely spaced calls.
    reclaim_.Start(FROM_HERE, base::Milliseconds(2500),
                   base::BindOnce(&Tab::MaybeReclaim, GetWeakPtr(), false));
  }
}

bool Tab::CanReclaim() {
  return viewport_only_raster_ && needs_presentation_ && keep_rendering_ &&
         !pending_tools_ && !reclaim_.IsRunning() &&
         !release_raster_.IsRunning() && !streaming_ && !pending_copies_ &&
         !presentation_ && !paused_ && !fullscreen_ && !contents_->IsLoading() &&
         !contents_->GetCurrentlyPlayingVideoCount() &&
         !CannotDiscardReason(*this);
}

void Tab::MaybeReclaim(bool sampled) {
  if (!CanReclaim()) {
    return;
  }
  // An isolate and allocator can serve several pages. Only the last tab
  // to go idle requests a trim. Include subframes of other tabs, too.
  auto* frame = contents_->GetPrimaryMainFrame();
  bool idle = true;
  frame->GetProcess()->ForEachRenderFrameHost(
      [&](content::RenderFrameHost* rfh) {
        auto* contents = content::WebContents::FromRenderFrameHost(rfh);
        auto* tab = FromWebContents(contents);
        if (!tab || (tab != this && !tab->CanReclaim())) {
          idle = false;
        }
      });
  if (!idle) {
    return;
  }
  mojo::AssociatedRemote<mojom::SkpCapturer> compositor;
  frame->GetRemoteAssociatedInterfaces()->GetInterface(&compositor);
  if (sampled) {
    compositor->ReclaimIdleMemory();
  } else {
    // The page can still be allocating on its own. Measure that over a
    // quiet interval, then recheck *all* tabs before allowing any work.
    compositor->SampleHeap();
    reclaim_.Start(FROM_HERE, base::Milliseconds(750),
                   base::BindOnce(&Tab::MaybeReclaim, GetWeakPtr(), true));
  }
}

void Tab::ApplyRasterPolicy(bool defer) {
  reclaim_.Stop();
  auto* frame = contents_->GetPrimaryMainFrame();
  if (!loaded() || !frame || !frame->IsRenderFrameLive()) {
    return;
  }
  mojo::AssociatedRemote<mojom::SkpCapturer> compositor;
  frame->GetRemoteAssociatedInterfaces()->GetInterface(&compositor);
  compositor->SetRasterPolicy(viewport_only_raster_ && !streaming_, defer);
  if (defer) {
    needs_presentation_ = true;
    ScheduleReclaim();
  } else {
    ScheduleRasterRelease();
  }
}

void Tab::ScheduleRasterRelease() {
  release_raster_.Stop();
  if (viewport_only_raster_ && !streaming_ && !pending_copies_ &&
      !presentation_ && !contents_->IsLoading() && !SkpCaptureEnabled() &&
      base::FeatureList::IsEnabled(kAirsideOnDemandRaster)) {
    // Let the initial paint, previews and short screenshot bursts finish.
    release_raster_.Start(FROM_HERE, base::Seconds(1), this,
                          &Tab::ReleaseRaster);
  }
}

void Tab::ReleaseRaster() {
  if (!viewport_only_raster_ || streaming_ || presentation_ || pending_copies_ ||
      !keep_rendering_ || contents_->IsLoading() || fullscreen_ ||
      contents_->IsCurrentlyAudible() || capturing_media() ||
      contents_->GetCurrentlyPlayingVideoCount() ||
      contents_->HasPictureInPictureVideo() ||
      contents_->HasPictureInPictureDocument() ||
      contents_->GetContentsMimeType() == "application/pdf") {
    return;
  }
  ApplyRasterPolicy(true);
#if BUILDFLAG(IS_MAC)
  // Retire the last outstanding swap's references to the previous tiles.
  redraw_after_copy_.Start(FROM_HERE, base::Milliseconds(200), this,
                           &Tab::RedrawAfterCopy);
#endif
}

void Tab::WhenPresented(base::OnceCallback<void(bool)> ready) {
  if (!needs_presentation_) {
    std::move(ready).Run(true);
    return;
  }
  if (presentation_) {
    presentation_->waiters.push_back(std::move(ready));
    return;
  }
  auto* frame = contents_->GetPrimaryMainFrame();
  if (!frame || !frame->IsRenderFrameLive()) {
    std::move(ready).Run(false);
    return;
  }
  presentation_ = std::make_unique<Presentation>();
  presentation_->waiters.push_back(std::move(ready));
  release_raster_.Stop();
  auto& remote = presentation_->remote;
  frame->GetRemoteAssociatedInterfaces()->GetInterface(&remote);
  remote.set_disconnect_handler(
      base::BindOnce(&Tab::FinishPresentation, GetWeakPtr(), false));
  presentation_->timeout.Start(
      FROM_HERE, base::Seconds(2),
      base::BindOnce(&Tab::FinishPresentation, GetWeakPtr(), false));
  remote->SetRasterPolicy(viewport_only_raster_ && !streaming_, false);
  remote->Present(base::BindOnce(&Tab::FinishPresentation, GetWeakPtr()));
}

void Tab::FinishPresentation(bool success) {
  auto pending = std::move(presentation_);
  if (!pending) {
    return;
  }
  needs_presentation_ = !success;
  for (auto& ready : pending->waiters) {
    std::move(ready).Run(success);
  }
}

void Tab::SetRendering(bool rendering) {
  if (!loaded() || rendering == static_cast<bool>(keep_rendering_)) {
    return;
  }
  if (rendering) {
    keep_rendering_ = contents_->IncrementCapturerCount(
        window_->page_size(), /*stay_hidden=*/false, /*stay_awake=*/true,
        /*is_activity=*/false);
  } else {
    // WasHidden alone can't stop the compositor while a visible capture
    // holds the page awake. Dropping it also releases the wake lock.
    keep_rendering_.RunAndReset();
  }
}

void Tab::Load() {
  if (discarded_) {
    // As Chrome loads a discarded tab once it's selected
    // (TabLifecycleUnit::Load): its current entry again, restored with its
    // page state, and document.wasDiscarded set.
    discarded_ = false;
    SetRendering(true);
    contents_->GetController().SetNeedsReload();
    contents_->GetController().LoadIfNecessary();
    contents_->Focus();
    Changed();
    return;
  }
  if (!restore_) {
    return;
  }
  // Its history goes in now (RestoreType::kRestored, as Chrome's
  // CreateRestoredTab), not before: a WebContents whose window shows it
  // loads what it holds at once.
  std::unique_ptr<RestoredHistory> restore = std::move(restore_);
  contents_->GetController().Restore(
      restore->selected, content::RestoreType::kRestored, &restore->entries);
  SetRendering(true);
  contents_->GetController().LoadIfNecessary();
  // The page has the keyboard, as in a new tab whose address was typed
  // (Navigate) or a tab that's selected.
  contents_->Focus();
  Changed();
}

void Tab::AdoptFrom(const Tab& old) {
  favicon_url_ = old.favicon_url_;
  favicon_png_ = old.favicon_png_;
  favicon_version_ = old.favicon_version_ + 1;
  paused_ = old.paused_;
  viewport_only_raster_ = old.viewport_only_raster_;
}

void Tab::NoteTextInserted() {
  if (text_input_) {
    had_user_edits_ = true;
  }
}

void Tab::OnAudioStateChanged(bool audible) {
  last_audible_change_ = base::TimeTicks::Now();
  ApplyRasterPolicy();
}

void Tab::MediaStartedPlaying(const MediaPlayerInfo&,
                              const content::MediaPlayerId&) {
  ApplyRasterPolicy();
}

void Tab::MediaStoppedPlaying(const MediaPlayerInfo&,
                              const content::MediaPlayerId&,
                              MediaStoppedReason) {
  ScheduleRasterRelease();
}

void Tab::MediaPictureInPictureChanged(bool in_pip) {
  ApplyRasterPolicy();
}

void Tab::OnFrameIsCapturingMediaStreamChanged(content::RenderFrameHost* rfh,
                                               bool is_capturing_media_stream) {
  if (is_capturing_media_stream) {
    capturing_frames_.insert(rfh->GetGlobalId());
  } else {
    capturing_frames_.erase(rfh->GetGlobalId());
  }
  ApplyRasterPolicy();
}

void Tab::RenderFrameDeleted(content::RenderFrameHost* rfh) {
  if (capturing_frames_.erase(rfh->GetGlobalId())) {
    ScheduleRasterRelease();
  }
}

void Tab::SetWebRtcPolicy() {
  // Chrome's WebRTC IP handling policy (webrtc.ip_handling_policy): behind an
  // HTTP proxy, which can't carry UDP, WebRTC uses only the proxy, so it
  // never shows this machine's address. A SOCKS5 proxy carries WebRTC's UDP
  // (proxy/proxy_relay.h), so Chrome's default stays.
  const auto& proxy =
      Profile::FromBrowserContext(contents_->GetBrowserContext())->proxy();
  contents_->GetMutableRendererPrefs()->webrtc_ip_handling_policy =
      proxy && !proxy->CarriesUdp()
          ? blink::mojom::WebRtcIpHandlingPolicy::kDisableNonProxiedUdp
          : blink::mojom::WebRtcIpHandlingPolicy::kDefault;
}

void Tab::OnProxyChanged() {
  SetWebRtcPolicy();
  contents_->SyncRendererPrefs();
}

Tab::~Tab() {
  // Objects owned by the WebContents (a permission prompt) go after us.
  weak_factory_.InvalidateWeakPtrs();
  FinishPresentation(false);
  // Its held requests go on; its rules and breakpoints go.
  network_.reset();
  queued_dialogs_.clear();
  dialog_.reset();
  menu_.reset();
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

void Tab::OnDidAddMessageToConsole(
    content::RenderFrameHost* source_frame,
    blink::mojom::ConsoleMessageLevel log_level,
    const std::u16string& message,
    int32_t line_no,
    const std::u16string& source_id,
    const std::optional<std::u16string>& untrusted_stack_trace) {
  // What the renderer tells the browser anyway, as text: console.*,
  // uncaught exceptions, CSP and mixed content (no object previews: those
  // need the renderer's inspector).
  const char* level = "info";
  switch (log_level) {
    case blink::mojom::ConsoleMessageLevel::kVerbose:
      level = "debug";
      break;
    case blink::mojom::ConsoleMessageLevel::kInfo:
      level = "info";
      break;
    case blink::mojom::ConsoleMessageLevel::kWarning:
      level = "warning";
      break;
    case blink::mojom::ConsoleMessageLevel::kError:
      level = "error";
      break;
  }
  if (!owner_) {
    return;
  }
  base::DictValue event;
  event.Set("type", "console.message");
  event.Set("level", level);
  event.Set("text", base::UTF16ToUTF8(message));
  event.Set("source", base::UTF16ToUTF8(source_id));
  event.Set("line", line_no);
  event.Set("frame", source_frame && source_frame->GetParent() ? "sub" : "main");
  event.Set("time", base::Time::Now().InSecondsFSinceUnixEpoch());
  owner_->OnTabEvent(this, std::move(event));
}

void Tab::PrimaryMainFrameRenderProcessGone(base::TerminationStatus status) {
  if (!owner_ || status == base::TERMINATION_STATUS_NORMAL_TERMINATION ||
      status == base::TERMINATION_STATUS_STILL_RUNNING) {
    return;
  }
  const char* why = "crashed";
  switch (status) {
    case base::TERMINATION_STATUS_PROCESS_WAS_KILLED:
      why = "was killed";
      break;
    case base::TERMINATION_STATUS_OOM:
      why = "ran out of memory";
      break;
    case base::TERMINATION_STATUS_LAUNCH_FAILED:
      why = "failed to start";
      break;
    default:
      break;
  }
  owner_->OnTabEvent(
      this, base::DictValue()
                .Set("type", "console.message")
                .Set("level", "error")
                .Set("kind", "crash")
                .Set("text", std::string("The page's renderer process ") + why +
                                 " (Chrome shows \"Aw, Snap!\")")
                .Set("time", base::Time::Now().InSecondsFSinceUnixEpoch()));
}

std::vector<uint8_t> Tab::History() const {
  return restore_ ? restore_->bytes : EncodeTabHistory(contents_.get());
}

void Tab::Navigate(const GURL& url) {
  Load();
  // Exactly what typing in an address bar does.
  content::NavigationController::LoadURLParams params(url);
  params.transition_type = ui::PageTransitionFromInt(
      ui::PAGE_TRANSITION_TYPED | ui::PAGE_TRANSITION_FROM_ADDRESS_BAR);
  contents_->GetController().LoadURLWithParams(params);
  contents_->Focus();
}

void Tab::SetPermissionAsk(PermissionAsk* ask) {
  permission_ask_ = ask;
  Changed();
}

void Tab::ClearPermissionAsk(PermissionAsk* ask) {
  if (permission_ask_ != ask) {
    return;
  }
  permission_ask_ = nullptr;
  Changed();
}

void Tab::SetDialog(std::unique_ptr<Dialog> dialog) {
  if (dialog_) {
    DropDialog(dialog_.get());
  }
  dialog_ = std::move(dialog);
  Changed();
}

void Tab::DropDialog(Dialog* dialog) {
  if (!dialog || dialog_.get() != dialog) {
    return;
  }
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

void Tab::ShowMenu(std::unique_ptr<Menu> menu) {
  if (menu_) {
    menu_->Dismiss();
  }
  menu_ = std::move(menu);
  Changed();
}

void Tab::MenuClosed(Menu* menu) {
  if (!menu || menu_.get() != menu) {
    return;
  }
  // Its callers are still on the stack.
  base::SequencedTaskRunner::GetCurrentDefault()->DeleteSoon(FROM_HERE,
                                                             std::move(menu_));
  Changed();
}

bool Tab::HandleContextMenu(content::RenderFrameHost& render_frame_host,
                            const content::ContextMenuParams& params) {
  // Held as a prompt, never drawn here (Chrome: RenderViewContextMenu).
  if (!prompts_ended_) {
    ShowMenu(std::make_unique<ContextMenu>(this, render_frame_host, params));
  }
  return true;
}

void Tab::ClipboardWritten() {
  if (copy_report_pending_) {
    return;
  }
  copy_report_pending_ = true;
  // Whoever has the page copied: the person (paused the agent) or the
  // agent. The copy's formats come one by one; report them together.
  const bool by_person = control() == Control::kPerson;
  base::SequencedTaskRunner::GetCurrentDefault()->PostDelayedTask(
      FROM_HERE,
      base::BindOnce(
          [](base::WeakPtr<Tab> tab, bool by_person) {
            if (!tab) {
              return;
            }
            tab->copy_report_pending_ = false;
            base::DictValue copy = ReadClipboard(tab->contents());
            copy.Set("by", by_person ? "person" : "agent");
            tab->owner_->OnTabCopied(tab.get(), std::move(copy));
          },
          weak_factory_.GetWeakPtr(), by_person),
      base::Milliseconds(50));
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
  if (menu_) {
    prompts.emplace_back(menu_->prompt_id(), menu_->ToJson());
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
  if (menu_ && menu_->prompt_id() == id) {
    const base::Value* accept = answer.Find("accept");
    if (accept && !accept->is_bool()) {
      return base::unexpected(
          PromptError{"bad_request", "accept must be true or false"});
    }
    if (accept && !accept->GetBool()) {
      answered_prompts_.insert(id);
      menu_->Dismiss();
      return base::ok();
    }
    base::expected<size_t, std::string> item = menu_->ItemFor(answer);
    if (!item.has_value()) {
      return base::unexpected(PromptError{"bad_request", item.error()});
    }
    answered_prompts_.insert(id);
    menu_->Pick(*item);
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
  ApplyRasterPolicy();
  window_->SetFullscreen(true);
  Changed();
}

void Tab::ExitFullscreenModeForTab(content::WebContents* web_contents) {
  if (!fullscreen_) {
    return;
  }
  fullscreen_ = false;
  ApplyRasterPolicy();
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
  // A key that edits the focused field (Memory Saver keeps such a page, as
  // Chrome keeps one with user edits): a character, a deletion, a paste or
  // a cut; not moves, Tab or Esc.
  if (event.GetType() != blink::WebInputEvent::Type::kRawKeyDown ||
      !text_input_) {
    return;
  }
  const auto& key = static_cast<const blink::WebKeyboardEvent&>(event);
  const bool command = key.GetModifiers() & (blink::WebInputEvent::kMetaKey |
                                             blink::WebInputEvent::kControlKey);
  const int code = key.windows_key_code;
  if (code == ui::VKEY_BACK || code == ui::VKEY_DELETE ||
      (command && (code == ui::VKEY_V || code == ui::VKEY_X)) ||
      (!command && key.text[0] >= 0x20 && code != ui::VKEY_ESCAPE &&
       code != ui::VKEY_TAB &&
       // The Mac's function keys (arrows, Home, F1...): private-use chars.
       (key.text[0] < 0xF700 || key.text[0] > 0xF8FF))) {
    had_user_edits_ = true;
  }
}

void Tab::RunFileChooser(content::RenderFrameHost* render_frame_host,
                         scoped_refptr<content::FileSelectListener> listener,
                         const blink::mojom::FileChooserParams& params) {
  airframe::RunFileChooser(this, render_frame_host, std::move(listener), params);
}

void Tab::EnumerateDirectory(content::WebContents* web_contents,
                             scoped_refptr<content::FileSelectListener> listener,
                             const base::FilePath& path) {
  airframe::EnumerateDirectory(std::move(listener), path);
}

Tab::Control Tab::control() const {
  return paused_ ? Control::kPerson : Control::kAgent;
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
  Changed();
  if (control() == Control::kAgent) {
    std::vector<base::OnceClosure> waiters = std::move(agent_waiters_);
    for (base::OnceClosure& run : waiters) {
      std::move(run).Run();
    }
  }
}

void Tab::HandMoved(double x, double y, bool pressed) {
  owner_->OnTabHandMoved(this, x, y, pressed);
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

bool Tab::SetPageSize(const gfx::Size& size) {
  if (fullscreen_) {
    return false;
  }
  const gfx::Rect before = window_frame();
  gfx::Rect frame;
  if (size.IsEmpty()) {
    // A new tab's window: the install's, else Chrome's default.
    frame = Profile::FromBrowserContext(contents_->GetBrowserContext())
                ->install()
                .window;
    if (frame.IsEmpty()) {
      frame = ChromeDefaultWindowBounds();
    }
  } else {
    frame = WindowForPage(before, size, window_top_inset());
  }
  window_->SetWebFrame(frame);
  return window_frame() != before;
}

Driver* Tab::DriverFor(const std::string& person) {
  auto& driver = drivers_[person];
  if (!driver) {
    driver = std::make_unique<Driver>(contents_.get(), person);
  }
  return driver.get();
}

void Tab::CopySurface(const gfx::Size& out,
                      base::TimeDelta timeout,
                      BitmapCallback callback) {
  ++pending_copies_;
  release_raster_.Stop();
  WhenPresented(base::BindOnce(
      [](base::WeakPtr<Tab> tab, gfx::Size size, base::TimeDelta timeout,
         BitmapCallback callback, bool cold, bool ready) {
        auto* view = tab && ready ? tab->contents()->GetRenderWidgetHostView()
                                  : nullptr;
        if (!view) {
          if (tab) {
            tab->DidCopySurface(/*cold_copy=*/false);
          }
          std::move(callback).Run(nullptr);
          return;
        }
        view->CopyFromSurface(
            gfx::Rect(), size, timeout,
            base::BindOnce(
                [](base::WeakPtr<Tab> tab, BitmapCallback done, bool cold,
                   const content::CopyFromSurfaceResult& result) {
                  const bool copied =
                      result.has_value() && !result->bitmap.drawsNothing();
                  if (tab) {
                    tab->DidCopySurface(cold && copied);
                  }
                  std::move(done).Run(copied ? &result->bitmap : nullptr);
                },
                tab, std::move(callback), cold));
      },
      GetWeakPtr(), out, timeout, std::move(callback), needs_presentation_));
}

void Tab::DidCopySurface(bool cold_copy) {
  --pending_copies_;
  ScheduleRasterRelease();
#if BUILDFLAG(IS_MAC)
  // A sweep of cold tabs can pin a full Retina backing per copy. Let Viz
  // delegate the original layers to Core Animation while we encode, but
  // only if the last copy finished and we're still eligible for release.
  if (cold_copy && release_raster_.IsRunning() && !pending_tools_ &&
      !paused_ && !fullscreen_ && !contents_->GetCurrentlyPlayingVideoCount() &&
      base::FeatureList::IsEnabled(kAirsideEarlyCopyRedraw) &&
      !CannotDiscardReason(*this)) {
    redraw_after_copy_.Stop();
    RedrawAfterCopy();
    return;
  }
  // Coalesce warm bursts: redrawing between rapid JPEG copies slows them.
  redraw_after_copy_.Start(FROM_HERE, base::Milliseconds(250), this,
                           &Tab::RedrawAfterCopy);
#endif
}

void Tab::RedrawAfterCopy() {
  auto* frame = contents_->GetPrimaryMainFrame();
  if (!keep_rendering_ || !frame || !frame->IsRenderFrameLive()) {
    return;
  }
  mojo::AssociatedRemote<mojom::SkpCapturer> compositor;
  frame->GetRemoteAssociatedInterfaces()->GetInterface(&compositor);
  compositor->RedrawAfterCopy();
}

void Tab::CaptureScreenshot(ThumbnailCallback callback) {
  CopySurface(gfx::Size(), base::Seconds(3), base::BindOnce(
      [](ThumbnailCallback callback, const SkBitmap* bitmap) {
        std::move(callback).Run(bitmap ? gfx::PNGCodec::EncodeBGRASkBitmap(
                                             *bitmap, /*discard_transparency=*/true)
                                       : std::nullopt);
      },
      std::move(callback)));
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
  // A restored tab that hasn't loaded: its history's current entry.
  const content::NavigationEntry* restored =
      restore_ && !restore_->entries.empty()
          ? restore_->entries[static_cast<size_t>(restore_->selected)].get()
          : nullptr;
  d.Set("url", restored ? restored->GetVirtualURL().spec()
                        : contents_->GetVisibleURL().spec());
  d.Set("loaded", loaded());
  if (discarded_) {
    d.Set("discarded", true);
  }
  d.Set("title", base::UTF16ToUTF8(restored ? restored->GetTitleForDisplay()
                                            : contents_->GetTitle()));
  d.Set("loading", contents_->IsLoading());
  d.Set("navigations", navigations_);
  d.Set("navigating", !navigating_.empty());
  d.Set("commits", commits_);
  d.Set("replaced", replaced_);
  // The current history entry (its id is unique in the tab while it's
  // open; a restored tab's entries get new ones when it loads), so a host
  // knows Back went to a page it saw before; its url and title are the
  // committed page's, while url and title above are the address bar's.
  const content::NavigationEntry* entry =
      restored ? nullptr : nav.GetLastCommittedEntry();
  if (entry && !entry->IsInitialEntry()) {
    d.Set("entry", base::DictValue()
                       .Set("id", entry->GetUniqueID())
                       .Set("url", entry->GetVirtualURL().spec())
                       .Set("title", base::UTF16ToUTF8(entry->GetTitle())));
  } else {
    d.Set("entry", base::Value());
  }
  d.Set("dom_ready", contents_->GetPrimaryMainFrame()->IsDOMContentLoaded());
  d.Set("can_go_back", restore_ ? restore_->selected > 0 : nav.CanGoBack());
  d.Set("can_go_forward",
        restore_ ? restore_->selected + 1 <
                       static_cast<int>(restore_->entries.size())
                 : nav.CanGoForward());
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
  if (text_input_) {
    base::DictValue focus = text_input_->Clone();
    if (!focus_bounds_.IsEmpty()) {
      focus.Set("bounds", base::DictValue()
                              .Set("x", focus_bounds_.x())
                              .Set("y", focus_bounds_.y())
                              .Set("width", focus_bounds_.width())
                              .Set("height", focus_bounds_.height()));
    }
    d.Set("focus", std::move(focus));
  } else {
    d.Set("focus", base::Value());
  }
  return d;
}

// static
void Tab::OnTextInputState(content::WebContents* contents,
                           const ui::mojom::TextInputState* state) {
  Tab* tab = FromWebContents(contents);
  if (!tab) {
    return;
  }
  // It changes with every key (the field's value): only what a keyboard
  // needs counts.
  std::optional<base::DictValue> input = TextInputJson(state);
  if (input == tab->text_input_) {
    return;
  }
  tab->text_input_ = std::move(input);
  tab->Changed();
}

void Tab::OnFocusChangedInPage(const content::FocusedNodeDetails& details) {
  gfx::Rect bounds;
  content::RenderWidgetHostView* view = contents_->GetRenderWidgetHostView();
  if (details.editable_level != content::EditableLevel::kNotEditable &&
      view) {
    // Screen DIP to the viewport's CSS px.
    bounds = details.node_bounds_in_screen -
             view->GetViewBounds().OffsetFromOrigin();
  }
  if (bounds == focus_bounds_) {
    return;
  }
  focus_bounds_ = bounds;
  if (text_input_) {
    Changed();
  }
}

void Tab::Changed() {
  SyncPrompts();
  owner_->OnTabChanged(this);
}

content::WebContents* Tab::OpenURLFromTab(
    content::WebContents* source,
    const content::OpenURLParams& params,
    base::OnceCallback<void(content::NavigationHandle&)>
        navigation_handle_callback) {
  if (params.disposition != WindowOpenDisposition::kCurrentTab) {
    // ⌘-click, middle click, target=_blank without opener: a new tab in the
    // same profile.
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
  Changed();
}

void Tab::DidChangeThemeColor() {
  owner_->OnTabColorsChanged(this);
}

void Tab::OnBackgroundColorChanged() {
  owner_->OnTabColorsChanged(this);
}

void Tab::DidChangeCursor(const ui::Cursor& cursor) {
  const std::string name = CssCursor(cursor.type());
  if (name == cursor_) {
    return;
  }
  cursor_ = name;
  owner_->OnTabCursorChanged(this);
}

void Tab::NavigationStateChanged(content::WebContents* source,
                                 content::InvalidateTypes changed_flags) {
  if (changed_flags & (content::INVALIDATE_TYPE_URL |
                       content::INVALIDATE_TYPE_TITLE)) {
    Changed();
  }
}

void Tab::TitleWasSet(content::NavigationEntry* entry) {
  Changed();
  HistoryChanged();
}

void Tab::NavigationEntryCommitted(
    const content::LoadCommittedDetails& load_details) {
  HistoryChanged();
}

void Tab::NavigationEntryChanged(
    const content::EntryChangedDetails& change_details) {
  // A page's state (its scroll position, its form fields), sent by its
  // renderer about once a second while it changes.
  HistoryChanged();
}

void Tab::NavigationListPruned(const content::PrunedDetails& pruned_details) {
  HistoryChanged();
}

void Tab::NavigationEntriesDeleted() {
  HistoryChanged();
}

void Tab::HistoryChanged() {
  if (history_pending_ || !owner_) {
    return;
  }
  history_pending_ = true;
  base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
      FROM_HERE,
      base::BindOnce(&Tab::EmitHistory, weak_factory_.GetWeakPtr()));
}

void Tab::EmitHistory() {
  history_pending_ = false;
  owner_->OnTabEvent(this, base::DictValue().Set("type", "tab.history"));
}

void Tab::DidStopLoading() {
  ScheduleRasterRelease();
  Changed();
  owner_->OnTabStoppedLoading(this);
}

void Tab::DidStartNavigation(content::NavigationHandle* navigation) {
  if (!navigation->IsInPrimaryMainFrame() || navigation->IsSameDocument()) {
    return;
  }
  ++navigations_;
  navigating_.insert(navigation->GetNavigationId());
  Changed();
}

void Tab::DidFinishNavigation(content::NavigationHandle* navigation) {
  const bool committed = navigation->IsInPrimaryMainFrame() &&
                         !navigation->IsSameDocument() &&
                         navigation->HasCommitted();
  if (committed) {
    ++commits_;
    replaced_ = navigation->DidReplaceEntry() ||
                (navigation->GetPageTransition() &
                 ui::PAGE_TRANSITION_CLIENT_REDIRECT);
  }
  if (navigating_.erase(navigation->GetNavigationId()) || committed) {
    Changed();
  }
}

void Tab::DOMContentLoaded(content::RenderFrameHost* render_frame_host) {
  if (render_frame_host == contents_->GetPrimaryMainFrame()) {
    Changed();  // dom_ready
  }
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
  redraw_after_copy_.Stop();
  release_raster_.Stop();
  FinishPresentation(false);
  // A renderer swap or back/forward restore can change compositor hosts.
  ApplyRasterPolicy();
  had_user_edits_ = false;  // the new document's own
  // A new page: the old one's menu goes (Chrome closes its context menu).
  if (menu_) {
    menu_->Dismiss();
  }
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

}  // namespace airframe
