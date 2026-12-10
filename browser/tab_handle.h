#ifndef AIRSIDE_BROWSER_TAB_HANDLE_H_
#define AIRSIDE_BROWSER_TAB_HANDLE_H_

#include <memory>
#include <string>
#include <vector>

#include "base/memory/raw_ptr.h"
#include "base/memory/weak_ptr.h"
#include "airside/browser/tab.h"
#include "airside/public/airframe.h"
#include "ui/gfx/geometry/rect.h"
#include "url/gurl.h"

// The C API's tab handle is the TabHandle (below).
struct airframe_tab_s {
 protected:
  airframe_tab_s() = default;
  ~airframe_tab_s() = default;
};

namespace content {
class WebContents;
}  // namespace content

namespace airframe {

class CaptureHandle;
class PersonInput;
class ProfileHandle;

// A URL as the C API takes one: "example.com" is https://example.com/ (as
// the server's tab.new and tab.navigate); anything with a scheme is kept;
// null is about:blank. Invalid if it isn't a URL.
GURL UrlFromUserText(const char* text);

// A tab opened through the C API, or by a page in one: what public/airframe.h
// calls airframe_tab_t. Its profile's handle owns it (ProfileHandle::AddTab);
// it owns its Tab until the tab closes, and lives on until its tab.closed
// event returned.
class TabHandle : public airframe_tab_s, public Tab::Owner {
 public:
  // `window`: the window frame the page is told; empty: the install's.
  // `restore`: a history for the tab, put in when it loads (Tab's).
  TabHandle(ProfileHandle* profile,
            TabHandle* opener,
            std::unique_ptr<content::WebContents> contents,
            const gfx::Rect& window,
            void* userdata,
            std::unique_ptr<RestoredHistory> restore = nullptr);
  TabHandle(const TabHandle&) = delete;
  TabHandle& operator=(const TabHandle&) = delete;
  ~TabHandle() override;

  static TabHandle* From(airframe_tab_t* tab) {
    return static_cast<TabHandle*>(tab);
  }
  airframe_tab_t* handle() { return this; }

  // Null once it closed.
  Tab* tab() { return tab_.get(); }
  ProfileHandle* profile() { return profile_; }
  // The tab that opened it, while that one's handle lives.
  TabHandle* opener() { return opener_.get(); }
  void* userdata() const { return userdata_; }
  void set_userdata(void* userdata) { userdata_ = userdata; }

  // airframe_tab_load: a restored tab's page loads (Tab::Load).
  void Load();
  // airframe_tab_discard: null if discarded, else why not.
  const char* Discard();
  // airframe_tab_history (tab_history.h); empty once closed.
  std::vector<uint8_t> History();
  // airframe_tab_navigate: false if `url` isn't a URL.
  bool Navigate(const char* url);
  // airframe_tab_go.
  void Go(airframe_nav_e nav);
  bool GoToEntry(int entry_id);
  // TabState as JSON; once closed, the last one.
  std::string StateJson();
  // airframe_tab_window; zeros once closed.
  airframe_window_t Window();
  // airframe_tab_set_window_bounds.
  void SetWindowBounds(const airframe_rect_t& bounds);
  // airframe_tab_set_page_size.
  void SetPageSize(int width, int height);
  // airframe_tab_screenshot.
  void Screenshot(const airframe_image_options_t& options,
                  airframe_image_cb done,
                  void* userdata);
  // airframe_tab_close.
  void Close(bool as_person);
  // airframe_tab_answer.
  void Answer(uint64_t prompt_id,
              const char* answer,
              airframe_reply_cb reply,
              void* userdata);
  // Closes it now: the Tab goes, tab.closed follows, then the handle.
  void CloseNow(Tab::CloseReason reason);
  // airframe_tab_capture_start: null if the tab closed or `config` is
  // wrong. While a capture runs, tab.hand and tab.cursor come.
  CaptureHandle* StartCapture(const airframe_capture_config_t& config);
  // airframe_capture_stop. It goes soon (not from inside a frame callback).
  void StopCapture(CaptureHandle* capture);
  // airframe_tab_person_input: false if `json` isn't a person's event or
  // the tab closed.
  bool PersonInput(const char* json);
  // airframe_tab_set_paused.
  void SetPaused(bool paused);

  // Tab::Owner:
  void OnTabChanged(Tab* tab) override;
  void OnTabColorsChanged(Tab* tab) override;
  void OnTabHandMoved(Tab* tab, double x, double y, bool pressed) override;
  void OnTabCursorChanged(Tab* tab) override;
  void OnTabPromptOpened(Tab* tab, base::DictValue prompt) override;
  void OnTabCopied(Tab* tab, base::DictValue copy) override;
  void OnTabEvent(Tab* tab, base::DictValue event) override;
  void OnTabPromptClosed(Tab* tab,
                         int id,
                         const std::string& kind,
                         const char* reason) override;
  content::WebContents* OnTabOpensUrl(
      Tab* opener,
      const content::OpenURLParams& params) override;
  content::WebContents* OnTabOpensContents(
      Tab* opener,
      std::unique_ptr<content::WebContents> contents,
      const GURL& url,
      WindowOpenDisposition disposition,
      bool user_gesture) override;
  void OnTabWantsClose(Tab* tab, Tab::CloseReason reason) override;
  void OnTabSuggestsClose(Tab* tab) override;
  TabHandle* AsTabHandle() override;

 private:
  // tab.opened for `opened`, which this tab's page opened.
  void EmitOpened(TabHandle* opened,
                  const GURL& url,
                  WindowOpenDisposition disposition,
                  bool user_gesture);
  // tab.updated, soon, if TabState changed by then (changes come in bursts).
  void ScheduleStateCheck();
  void CheckState();
  // Its captures end (frame NULL), before tab.closed.
  void EndCaptures();
  // tab.cursor, while a capture runs.
  void EmitCursor();

  const raw_ptr<ProfileHandle> profile_;
  const base::WeakPtr<TabHandle> opener_;
  raw_ptr<void> userdata_;
  std::unique_ptr<Tab> tab_;
  // The TabState last emitted (JSON).
  std::string state_;
  bool state_check_pending_ = false;
  // Running captures; tab.hand and tab.cursor come while there are any.
  std::vector<std::unique_ptr<CaptureHandle>> captures_;
  // The person's input from viewers, made on first use.
  std::unique_ptr<airframe::PersonInput> person_;
  base::WeakPtrFactory<TabHandle> weak_factory_{this};
};

}  // namespace airframe

#endif  // AIRSIDE_BROWSER_TAB_HANDLE_H_
