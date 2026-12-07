#ifndef TEWAZA_BROWSER_TAB_H_
#define TEWAZA_BROWSER_TAB_H_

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
#include "base/observer_list.h"
#include "base/observer_list_types.h"
#include "base/types/expected.h"
#include "base/values.h"
#include "content/public/browser/web_contents_delegate.h"
#include "content/public/browser/web_contents_observer.h"
#include "ui/base/window_open_disposition.h"
#include "ui/gfx/geometry/rect.h"
#include "ui/gfx/geometry/size.h"
#include "url/gurl.h"

class SkBitmap;

namespace ui {
class Cursor;
}  // namespace ui

namespace tewaza {

class Dialog;
class Driver;
class PermissionAsk;
class TabHandle;
class TabModel;
class TabWindow;
struct DialogAnswer;

// One page. Lives in the background with no window; it keeps rendering at its
// virtual window size, so pages see a visible tab. tab.open_window shows it in
// a real window, where the user's own mouse and keyboard reach it directly.
class Tab : public content::WebContentsDelegate,
            public content::WebContentsObserver {
 public:
  using ThumbnailCallback =
      base::OnceCallback<void(std::optional<std::vector<uint8_t>> jpeg)>;

  // Why a tab closes (the C API's tab.closed reasons).
  enum class CloseReason { kHost, kPage, kKeyboard, kProfile };

  // Who holds the tab: the Engine (the socket API), or the tab's C API
  // handle (tab_handle.h). It owns the Tab.
  class Owner {
   public:
    // Anything in ToJson() or State() may have changed.
    virtual void OnTabChanged(Tab* tab) = 0;
    // The page's colors changed (State()'s background and theme_color).
    virtual void OnTabColorsChanged(Tab* tab) {}
    virtual void OnTabStoppedLoading(Tab* tab) {}
    // The agent's hand moved (HandMoved).
    virtual void OnTabHandMoved(Tab* tab, double x, double y, bool pressed) {}
    // The page's cursor changed (cursor()).
    virtual void OnTabCursorChanged(Tab* tab) {}
    // A prompt opened (its Prompt JSON, Prompts()), or closed: "answered"
    // (AnswerPrompt, AnswerDialog) or "page" (the page went on without it).
    virtual void OnTabPromptOpened(Tab* tab, base::DictValue prompt) {}
    virtual void OnTabPromptClosed(Tab* tab,
                                   int id,
                                   const std::string& kind,
                                   const char* reason) {}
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
  // the profile's install's, else Chrome's default.
  Tab(Owner* owner,
      std::string id,
      std::string session_id,
      std::unique_ptr<content::WebContents> contents,
      const gfx::Rect& window = gfx::Rect());
  Tab(const Tab&) = delete;
  Tab& operator=(const Tab&) = delete;
  ~Tab() override;

  // The Tab showing `contents`, if any.
  static Tab* FromWebContents(content::WebContents* contents);

  base::WeakPtr<Tab> GetWeakPtr() { return weak_factory_.GetWeakPtr(); }

  // Someone watching the tab live (a terminal view, tab_stream.h).
  class Viewer : public base::CheckedObserver {
   public:
    // Anything in ToJson() may have changed.
    virtual void OnTabChanged() = 0;
    // The agent's hand moved (HandMoved).
    virtual void OnHandMoved(double x, double y, bool pressed) = 0;
    // The page's cursor changed (cursor()).
    virtual void OnCursorChanged() {}
  };
  void AddViewer(Viewer* viewer) { viewers_.AddObserver(viewer); }
  void RemoveViewer(Viewer* viewer) { viewers_.RemoveObserver(viewer); }
  // Resizes the window so the page is `size` DIP, as a person resizing
  // Chrome's window does (a terminal view fitting its pane).
  void SetPageSize(const gfx::Size& size);
  gfx::Size page_size() const;
  // How Chrome's components see this tab (tabs::TabInterface).
  TabModel* model() const { return model_.get(); }
  Owner* owner() const { return owner_; }
  const std::string& id() const { return id_; }
  const std::string& session_id() const { return session_id_; }
  content::WebContents* contents() const { return contents_.get(); }
  bool window_open() const { return window_open_; }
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

  void Navigate(const GURL& url);
  void OpenWindow();
  void CloseWindow();
  // While the tab is shown to the user: a message in its window with a Done
  // button; `done` runs when they press it or close the window.
  // Who has the page: the agent (input commands) or the person at the tab's
  // window, who has it while they've paused the agent or while a request
  // (tab.show) is up. The agent's input waits while the person has it, and
  // the window lets only the agent's hand touch the page otherwise.
  enum class Control { kAgent, kPerson };
  Control control() const;
  bool paused() const { return paused_; }
  // The person's Pause / Resume (the window's button, Esc, tab.control).
  void SetPaused(bool paused);
  // Runs `run` once the agent has the page (now if it has).
  void WhenAgentHasPage(base::OnceClosure run);
  // What the agent is doing ("Typing “hello”"), shown over the page; empty:
  // nothing.
  void SetActivity(const std::string& text);
  // The agent's hand moved to `point` (CSS px in the viewport): its cursor
  // over the page while the person watches.
  void HandMoved(double x, double y, bool pressed);

  void SetRequest(const std::string& message, base::OnceClosure done);
  void ClearRequest();
  void FinishRequest();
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
  // Closes the tab if its session has other tabs (Chrome closes a new tab
  // that only opened another app).
  void CloseIfNotAlone();
  // Answers the open dialog; false if there is none.
  bool AnswerDialog(const DialogAnswer& answer);

  // Prompts (public/tewaza.h): what the page waits on a person for, held
  // here instead of shown. The open ones, as Prompt JSON: the dialog (not
  // the queued ones: they open when it closes), the permission prompt and
  // each blocked pop-up. Their ids are unique in the app.
  base::ListValue Prompts() const;
  struct PromptError {
    std::string code;  // public/tewaza.h's: not_found, bad_request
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
  // JPEG of the last frame, `width` px wide. nullopt if nothing rendered yet.
  void CaptureThumbnail(int width, ThumbnailCallback callback);
  base::DictValue ToJson() const;
  // The C API's TabState (public/tewaza.h).
  base::DictValue State() const;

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
  void DidChangeThemeColor() override;
  void OnBackgroundColorChanged() override;
  void DidChangeCursor(const ui::Cursor& cursor) override;
  void DidStopLoading() override;
  void DidGetUserInteraction(const blink::WebInputEvent& event) override;
  void OnVisibilityChanged(content::Visibility visibility) override;
  void DidUpdateFaviconURL(
      content::RenderFrameHost* render_frame_host,
      const std::vector<blink::mojom::FaviconURLPtr>& candidates,
      blink::mojom::FaviconUpdateReason reason) override;
  void PrimaryPageChanged(content::Page& page) override;

 private:
  void Changed();
  // The open prompts now, by id, with their JSON.
  std::vector<std::pair<int, base::DictValue>> CurrentPrompts() const;
  // Tells the owner which prompts opened and closed since the last time.
  void SyncPrompts();

  const raw_ptr<Owner> owner_;
  const std::string id_;
  std::string session_id_;
  std::unique_ptr<content::WebContents> contents_;
  // Keeps the renderer producing frames while no window shows the tab.
  base::ScopedClosureRunner keep_rendering_;
  std::unique_ptr<TabWindow> window_;  // always present; shown on request
  bool window_open_ = false;
  base::OnceClosure request_done_;
  void ControlChanged();
  bool paused_ = false;
  std::string activity_;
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
  base::ObserverList<Viewer> viewers_;
  std::unique_ptr<TabModel> model_;
  std::unique_ptr<Dialog> dialog_;
  raw_ptr<PermissionAsk> permission_ask_ = nullptr;
  bool fullscreen_ = false;
  std::string cursor_ = "default";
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

}  // namespace tewaza

#endif  // TEWAZA_BROWSER_TAB_H_
