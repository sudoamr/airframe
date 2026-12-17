#ifndef AIRSIDE_BROWSER_TAB_H_
#define AIRSIDE_BROWSER_TAB_H_

#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "base/functional/callback.h"
#include "base/functional/callback_helpers.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/weak_ptr.h"
#include "base/time/time.h"
#include "base/timer/timer.h"
#include "base/types/expected.h"
#include "base/values.h"
#include "airside/browser/tab_history.h"
#include "content/public/browser/global_routing_id.h"
#include "content/public/browser/web_contents_delegate.h"
#include "content/public/browser/web_contents_observer.h"
#include "ui/base/window_open_disposition.h"
#include "ui/gfx/geometry/rect.h"
#include "ui/gfx/geometry/size.h"
#include "url/gurl.h"

class SkBitmap;

namespace ui {
class Cursor;
namespace mojom {
class TextInputState;
}  // namespace mojom
}  // namespace ui

namespace airframe {

class Dialog;
class Driver;
class Menu;
class PermissionAsk;
class TabHandle;
class TabModel;
class TabNetwork;
class TabWindow;
struct DialogAnswer;

// One page. Lives in the background in a window no one sees (TabWindow); it
// renders at that window's size until Memory Saver hides it. People
// see it elsewhere, over a capture (Airside's viewer), and their
// input comes back as a person's (PersonInput).
class Tab : public content::WebContentsDelegate,
            public content::WebContentsObserver {
 public:
  using ThumbnailCallback =
      base::OnceCallback<void(std::optional<std::vector<uint8_t>> jpeg)>;

  // Why a tab closes (the C API's tab.closed reasons).
  enum class CloseReason { kHost, kPage, kKeyboard, kProfile };

  // Who holds the tab: its C API handle (tab_handle.h), which owns it.
  class Owner {
   public:
    // Anything in State() may have changed.
    virtual void OnTabChanged(Tab* tab) = 0;
    // The page's colors changed (State()'s background and theme_color).
    virtual void OnTabColorsChanged(Tab* tab) {}
    virtual void OnTabStoppedLoading(Tab* tab) {}
    // The agent's hand moved (HandMoved).
    virtual void OnTabHandMoved(Tab* tab, double x, double y, bool pressed) {}
    // The page's cursor changed (cursor()).
    virtual void OnTabCursorChanged(Tab* tab) {}
    // A prompt opened (its Prompt JSON, Prompts()), or closed: "answered"
    // (AnswerPrompt) or "page" (the page went on without it).
    virtual void OnTabPromptOpened(Tab* tab, base::DictValue prompt) {}
    virtual void OnTabPromptClosed(Tab* tab,
                                   int id,
                                   const std::string& kind,
                                   const char* reason) {}
    // The page copied to the clipboard (clipboard.h): `copy` is
    // {"by": "person" | "agent", "text", "html", "png"} (ReadClipboard).
    virtual void OnTabCopied(Tab* tab, base::DictValue copy) {}
    // A network.* or console.message event, as the host gets it
    // (network/tab_network.h).
    virtual void OnTabEvent(Tab* tab, base::DictValue event) {}
    // The page opens a tab: one to load `params` in (⌘-click,
    // target=_blank without an opener, a blocked pop-up let through)...
    virtual content::WebContents* OnTabOpensUrl(
        Tab* opener,
        const content::OpenURLParams& params) = 0;
    // ...or one content made already (window.open, pop-ups).
    virtual content::WebContents* OnTabOpensContents(
        Tab* opener,
        std::unique_ptr<content::WebContents> contents,
        const GURL& url,
        WindowOpenDisposition disposition,
        bool user_gesture) = 0;
    // The tab wants to go; close it soon (not from inside this call).
    virtual void OnTabWantsClose(Tab* tab, CloseReason reason) = 0;
    // Chrome closes a new tab whose only navigation opened another app,
    // unless it's alone in its window.
    virtual void OnTabSuggestsClose(Tab* tab) = 0;
    // The C API handle, if the owner is one.
    virtual TabHandle* AsTabHandle();

   protected:
    virtual ~Owner() = default;
  };

  // `window`: the window frame the page is told (web coordinates); empty:
  // the profile's install's, else Chrome's default. `restore`: a history
  // to restore (tab_history.h), with `contents` made with no renderer: it
  // goes into the tab only when its page is needed (Load), as Chrome loads
  // a restored tab once it's selected. Until then the tab is empty, and
  // State() is that history's current entry. `discarded`: `contents` is a
  // discarded tab's (TabHandle::Discard), with its history and no renderer
  // until Load.
  Tab(Owner* owner,
      std::unique_ptr<content::WebContents> contents,
      const gfx::Rect& window = gfx::Rect(),
      std::unique_ptr<RestoredHistory> restore = nullptr,
      bool discarded = false);
  Tab(const Tab&) = delete;
  Tab& operator=(const Tab&) = delete;
  ~Tab() override;

  // The Tab showing `contents`, if any.
  static Tab* FromWebContents(content::WebContents* contents);

  base::WeakPtr<Tab> GetWeakPtr() { return weak_factory_.GetWeakPtr(); }

  // The page's size in DIP.
  gfx::Size page_size() const;
  // How Chrome's components see this tab (tabs::TabInterface).
  TabModel* model() const { return model_.get(); }
  TabNetwork* network() const { return network_.get(); }
  Owner* owner() const { return owner_; }
  content::WebContents* contents() const { return contents_.get(); }
  const std::vector<uint8_t>& favicon_png() const { return favicon_png_; }
  bool fullscreen() const { return fullscreen_; }
  // The page's cursor, as a CSS cursor name ("default", "pointer",
  // "text"...).
  const std::string& cursor() const { return cursor_; }

  // The window frame the page is told (screenX, screenY, outerWidth,
  // outerHeight) and how much of it is above the page (Chrome's tab strip
  // and toolbar; 0 while fullscreen).
  gfx::Rect window_frame() const;
  int window_top_inset() const;
  // Moves and resizes the window so the page is told `frame`, as a person
  // dragging Chrome's window. Ignored while fullscreen.
  void SetWindowFrame(const gfx::Rect& frame);
  // Resizes the window so the page is `size`, as a script resizing
  // Chrome's window (WindowForPage); empty: back to a new tab's window.
  // False if the window didn't change (or the page is fullscreen).
  bool SetPageSize(const gfx::Size& size);

  void Navigate(const GURL& url);
  // A restored tab's page loads now (it's shown, used, or the host asks),
  // as Chrome loads a restored tab once it's selected. Nothing if it has
  // loaded.
  void Load();
  // A warm tab retains its document, but doesn't need a visible capture.
  void SetRendering(bool rendering);
  void SetViewportOnlyRaster(bool viewport_only);
  // Keep renderer reclamation out of agent calls, including asynchronous ones.
  base::ScopedClosureRunner BeginTool();
  // Not loaded: a restored tab, or one Memory Saver discarded.
  bool loaded() const { return !restore_ && !discarded_; }
  // Memory Saver discarded it (TabHandle::Discard): it holds the old tab's
  // history with no renderer until Load.
  bool discarded() const { return discarded_; }
  // A discarded tab takes what the person saw of the old one (its favicon)
  // and who had its page.
  void AdoptFrom(const Tab& old);
  // For Memory Saver's checks (tab_discard.h).
  base::TimeTicks last_audible_change() const { return last_audible_change_; }
  bool capturing_media() const { return !capturing_frames_.empty(); }
  bool had_user_edits() const { return had_user_edits_; }
  // Text went into the page another way than keys (an input method's or
  // the emoji picker's insertText).
  void NoteTextInserted();
  // Its history (airframe_tab_history): a restored tab's own until it
  // loads.
  std::vector<uint8_t> History() const;
  // Who has the page: the agent (input commands) or the person watching it,
  // who has it while they've paused the agent (airframe_tab_set_paused: their
  // viewer's Pause, their first input, the server while it shows them the
  // tab). The agent's input waits while the person has it, and the person's
  // input (PersonInput) is held back otherwise.
  enum class Control { kAgent, kPerson };
  Control control() const;
  bool paused() const { return paused_; }
  void SetPaused(bool paused);
  // Runs `run` once the agent has the page (now if it has).
  void WhenAgentHasPage(base::OnceClosure run);
  // The agent's hand moved to `point` (CSS px in the viewport): its cursor
  // over the page for the person watching (the owner's tab.hand).
  void HandMoved(double x, double y, bool pressed);
  // What the page is waiting for a person to answer (an alert, "Leave
  // site?"...), or null. Set by Chrome's dialog managers (dialogs.h).
  Dialog* dialog() const { return dialog_.get(); }
  void SetDialog(std::unique_ptr<Dialog> dialog);
  // Shows `dialog` now, or after the dialogs before it (as Chrome queues
  // tab-modal dialogs).
  void QueueDialog(std::unique_ptr<Dialog> dialog);
  // Forgets `dialog`, shown or queued, and deletes it soon.
  void RemoveDialog(Dialog* dialog);
  // Forgets `dialog` (if it is the tab's) and deletes it soon.
  void DropDialog(Dialog* dialog);
  // Closes the tab as a person does (⌘W): the page's beforeunload may ask
  // "Leave site?" first. `reason` is what the owner is told when it goes.
  void CloseByUser(CloseReason reason = CloseReason::kKeyboard);
  // Opens a tab from this one, as a link the page opened (popups).
  content::WebContents* OpenFromHere(const content::OpenURLParams& params);
  // The list of blocked pop-ups changed.
  void PopupsChanged();
  // Opens the blocked pop-up `id` as a person does from Chrome's bubble.
  bool OpenBlockedPopup(int32_t id);
  // Closes the tab if its profile has other tabs (Chrome closes a new tab
  // that only opened another app).
  void CloseIfNotAlone();
  // Answers the open dialog; false if there is none.
  bool AnswerDialog(const DialogAnswer& answer);
  // The menu the page opened (a <select>'s, the context menu), or null.
  // Like Chrome's native menus it is modal to the tab (menus.h).
  Menu* menu() const { return menu_.get(); }
  // Holds `menu`, closing the one before.
  void ShowMenu(std::unique_ptr<Menu> menu);
  // `menu` was picked from or closed; the tab drops it (soon).
  void MenuClosed(Menu* menu);
  // The page wrote to the clipboard: the owner hears what, soon (one
  // OnTabCopied per copy, whose formats come one by one).
  void ClipboardWritten();
  // Its profile's proxy changed: WebRTC follows the new route.
  void OnProxyChanged();

  // Prompts (public/airframe.h): what the page waits on a person for, held
  // here instead of shown. The open ones, as Prompt JSON: the dialog (not
  // the queued ones: they open when it closes), the permission prompt and
  // each blocked pop-up. Their ids are unique in the app.
  base::ListValue Prompts() const;
  struct PromptError {
    std::string code;  // public/airframe.h's: not_found, bad_request
    std::string message;
  };
  // Answers open prompt `id` with `answer` (its JSON, by kind). Never
  // another one: an id that isn't open here is not_found.
  base::expected<void, PromptError> AnswerPrompt(int id,
                                                 const base::DictValue& answer);
  // The tab is going: every open prompt ends ("page") and no more come.
  void EndPrompts();
  // The permission prompt waiting for a person, or null (not modal).
  PermissionAsk* permission_ask() const { return permission_ask_; }
  void SetPermissionAsk(PermissionAsk* ask);
  void ClearPermissionAsk(PermissionAsk* ask);
  // A person's hands on this tab (created on first use), by person name.
  Driver* DriverFor(const std::string& person);
  // PNG of the whole viewport at device resolution.
  void CaptureScreenshot(ThumbnailCallback callback);
  // Pixel consumers wait for the first complete frame after raster resumes.
  void SetStreaming(bool streaming);
  void WhenPresented(base::OnceCallback<void(bool)> ready);
  using BitmapCallback = base::OnceCallback<void(const SkBitmap*)>;
  void CopySurface(const gfx::Size& out, base::TimeDelta timeout,
                   BitmapCallback callback);
  // The C API's TabState (public/airframe.h).
  base::DictValue State() const;
  // content's text input hook (set by BrowserMainParts): what the focused
  // field of `contents` (a tab's, if it is one) takes, or null if none.
  static void OnTextInputState(content::WebContents* contents,
                               const ui::mojom::TextInputState* state);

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
  void BeforeUnloadFired(content::WebContents* tab,
                         bool proceed,
                         bool* proceed_to_fire_unload) override;
  using content::WebContentsObserver::BeforeUnloadFired;
  content::JavaScriptDialogManager* GetJavaScriptDialogManager(
      content::WebContents* source) override;
  void RunFileChooser(content::RenderFrameHost* render_frame_host,
                      scoped_refptr<content::FileSelectListener> listener,
                      const blink::mojom::FileChooserParams& params) override;
  void ShowRepostFormWarningDialog(content::WebContents* source) override;
  bool HandleContextMenu(content::RenderFrameHost& render_frame_host,
                         const content::ContextMenuParams& params) override;
  void RequestMediaAccessPermission(content::WebContents* web_contents,
                                    const content::MediaStreamRequest& request,
                                    content::MediaResponseCallback callback) override;
  void EnterFullscreenModeForTab(
      content::RenderFrameHost* requesting_frame,
      const blink::mojom::FullscreenOptions& options) override;
  void ExitFullscreenModeForTab(content::WebContents* web_contents) override;
  bool IsFullscreenForTabOrPending(const content::WebContents* web_contents) override;
  bool CheckMediaAccessPermission(content::RenderFrameHost* render_frame_host,
                                  const url::Origin& security_origin,
                                  blink::mojom::MediaStreamType type) override;
  void EnumerateDirectory(content::WebContents* web_contents,
                          scoped_refptr<content::FileSelectListener> listener,
                          const base::FilePath& path) override;
  content::KeyboardEventProcessingResult PreHandleKeyboardEvent(
      content::WebContents* source,
      const input::NativeWebKeyboardEvent& event) override;
  bool HandleKeyboardEvent(content::WebContents* source,
                           const input::NativeWebKeyboardEvent& event) override;
  void LoadingStateChanged(content::WebContents* source,
                           bool should_show_loading_ui) override;
  void NavigationStateChanged(content::WebContents* source,
                              content::InvalidateTypes changed_flags) override;

  // content::WebContentsObserver:
  void TitleWasSet(content::NavigationEntry* entry) override;
  void NavigationEntryCommitted(
      const content::LoadCommittedDetails& load_details) override;
  void NavigationEntryChanged(
      const content::EntryChangedDetails& change_details) override;
  void NavigationListPruned(
      const content::PrunedDetails& pruned_details) override;
  void NavigationEntriesDeleted() override;
  void DidChangeThemeColor() override;
  void OnBackgroundColorChanged() override;
  void DidChangeCursor(const ui::Cursor& cursor) override;
  void OnFocusChangedInPage(
      const content::FocusedNodeDetails& details) override;
  void DidStopLoading() override;
  void DidStartNavigation(content::NavigationHandle* navigation) override;
  void DidFinishNavigation(content::NavigationHandle* navigation) override;
  void DOMContentLoaded(content::RenderFrameHost* render_frame_host) override;
  void DidGetUserInteraction(const blink::WebInputEvent& event) override;
  void OnAudioStateChanged(bool audible) override;
  void MediaStartedPlaying(const MediaPlayerInfo& info,
                           const content::MediaPlayerId& id) override;
  void MediaStoppedPlaying(const MediaPlayerInfo& info,
                           const content::MediaPlayerId& id,
                           MediaStoppedReason reason) override;
  void MediaPictureInPictureChanged(bool in_pip) override;
  void OnFrameIsCapturingMediaStreamChanged(
      content::RenderFrameHost* rfh,
      bool is_capturing_media_stream) override;
  void RenderFrameDeleted(content::RenderFrameHost* rfh) override;
  void OnVisibilityChanged(content::Visibility visibility) override;
  void DidUpdateFaviconURL(
      content::RenderFrameHost* render_frame_host,
      const std::vector<blink::mojom::FaviconURLPtr>& candidates,
      blink::mojom::FaviconUpdateReason reason) override;
  void PrimaryPageChanged(content::Page& page) override;
  void OnDidAddMessageToConsole(
      content::RenderFrameHost* source_frame,
      blink::mojom::ConsoleMessageLevel log_level,
      const std::u16string& message,
      int32_t line_no,
      const std::u16string& source_id,
      const std::optional<std::u16string>& untrusted_stack_trace) override;
  void PrimaryMainFrameRenderProcessGone(
      base::TerminationStatus status) override;

 private:
  void Changed();
  // Its history changed (tab_history.h): tab.history, soon (changes come
  // in bursts).
  void HistoryChanged();
  void EmitHistory();
  // WebRTC's IP handling for its profile's proxy (renderer prefs, unsynced).
  void SetWebRtcPolicy();
  // The open prompts now, by id, with their JSON.
  std::vector<std::pair<int, base::DictValue>> CurrentPrompts() const;
  // Tells the owner which prompts opened and closed since the last time.
  void SyncPrompts();

  const raw_ptr<Owner> owner_;
  std::unique_ptr<content::WebContents> contents_;
  // Keeps the renderer producing frames while no window shows the tab.
  base::ScopedClosureRunner keep_rendering_;
  struct Presentation;
  std::unique_ptr<Presentation> presentation_;
  void FinishPresentation(bool success);
  void ApplyRasterPolicy(bool defer = false);
  void ScheduleRasterRelease();
  void ReleaseRaster();
  base::OneShotTimer release_raster_;
  void EndTool();
  void ScheduleReclaim();
  void MaybeReclaim(bool sampled);
  bool CanReclaim();
  base::OneShotTimer reclaim_;
  int pending_tools_ = 0;
  bool needs_presentation_ = false;
  bool streaming_ = false;
  int pending_copies_ = 0;
  void DidCopySurface(bool cold_copy);
  void RedrawAfterCopy();
  base::OneShotTimer redraw_after_copy_;
  bool viewport_only_raster_ = false;
  // A restored tab's history until it loads (Load).
  std::unique_ptr<RestoredHistory> restore_;
  bool history_pending_ = false;
  // Memory Saver discarded its page (Discard); it loads again on use.
  bool discarded_ = false;
  base::TimeTicks last_audible_change_;
  // Frames capturing a camera, microphone or screen.
  std::set<content::GlobalRenderFrameHostId> capturing_frames_;
  // The person or agent edited the page's text (Chrome's HadUserEdits and
  // HadFormInteraction), since its document loaded.
  bool had_user_edits_ = false;
  std::unique_ptr<TabWindow> window_;  // always present; never shown
  void ControlChanged();
  bool paused_ = false;
  std::vector<base::OnceClosure> agent_waiters_;
  // The page's favicon, downloaded the way Chrome downloads favicons (the
  // page's own network context), as PNG; candidates in the page's order.
  void SetFaviconCandidates(
      const std::vector<blink::mojom::FaviconURLPtr>& candidates);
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
  std::unique_ptr<TabModel> model_;
  // Its network debugging: rules, breakpoints, held requests, bodies.
  std::unique_ptr<TabNetwork> network_;
  std::unique_ptr<Dialog> dialog_;
  std::unique_ptr<Menu> menu_;
  // A copy's report is on its way (ClipboardWritten).
  bool copy_report_pending_ = false;
  raw_ptr<PermissionAsk> permission_ask_ = nullptr;
  bool fullscreen_ = false;
  // The main frame's navigations to another document: how many started
  // (State's "navigations"), and those not finished yet.
  int navigations_ = 0;
  std::set<int64_t> navigating_;
  // The main frame's navigations to another document that committed
  // (State's "commits"), for a host's log of the pages a tab went to.
  int commits_ = 0;
  // The last of them only replaced the page before it (a script's
  // redirect, location.replace): State's "replaced".
  bool replaced_ = false;
  std::string cursor_ = "default";
  // The focused editable field, for a viewer's keyboard (TabState.focus):
  // what it takes, from its text input state (none: no field has focus),
  // and where it is, CSS px in the viewport, from the last focus change.
  std::optional<base::DictValue> text_input_;
  gfx::Rect focus_bounds_;
  // Why it goes once CloseContents comes (CloseByUser); none: the page
  // closed itself.
  std::optional<CloseReason> closing_reason_;
  std::vector<std::unique_ptr<Dialog>> queued_dialogs_;
  void ShowNextDialog();
  // The prompts the owner was last told are open (id -> kind).
  std::map<int, std::string> open_prompts_;
  // Open prompts a person answered: they close "answered".
  std::set<int> answered_prompts_;
  // The blocked pop-ups' prompt ids, by the blocker's own id.
  std::map<int32_t, int> popup_prompt_ids_;
  bool prompts_ended_ = false;
  base::WeakPtrFactory<Tab> weak_factory_{this};
};

}  // namespace airframe

#endif  // AIRSIDE_BROWSER_TAB_H_
