#ifndef TEWAZA_BROWSER_TAB_HANDLE_H_
#define TEWAZA_BROWSER_TAB_HANDLE_H_

#include <memory>
#include <string>
#include <vector>

#include "base/memory/raw_ptr.h"
#include "base/memory/weak_ptr.h"
#include "tewaza/browser/tab.h"
#include "tewaza/public/tewaza.h"
#include "ui/gfx/geometry/rect.h"
#include "url/gurl.h"

// The C API's tab handle is the TabHandle (below).
struct tewaza_tab_s {
 protected:
  tewaza_tab_s() = default;
  ~tewaza_tab_s() = default;
};

namespace content {
class WebContents;
}  // namespace content

namespace tewaza {

class CaptureHandle;
class PersonInput;
class ProfileHandle;

// A URL as the C API takes one: "example.com" is https://example.com/ (as
// the server's tab.new and tab.navigate); anything with a scheme is kept;
// null is about:blank. Invalid if it isn't a URL.
GURL UrlFromUserText(const char* text);

// A tab opened through the C API, or by a page in one: what public/tewaza.h
// calls tewaza_tab_t. Its profile's handle owns it (ProfileHandle::AddTab);
// it owns its Tab until the tab closes, and lives on until its tab.closed
// event returned.
//
// TODO(split): the Engine's tabs (engine.cc) are Tabs it owns itself, with
// no handle. The two kinds share nothing but Tab.
class TabHandle : public tewaza_tab_s, public Tab::Owner {
 public:
  // `window`: the window frame the page is told; empty: the install's.
  TabHandle(ProfileHandle* profile,
            TabHandle* opener,
            std::unique_ptr<content::WebContents> contents,
            const gfx::Rect& window,
            void* userdata);
  TabHandle(const TabHandle&) = delete;
  TabHandle& operator=(const TabHandle&) = delete;
  ~TabHandle() override;

  static TabHandle* From(tewaza_tab_t* tab) {
    return static_cast<TabHandle*>(tab);
  }
  tewaza_tab_t* handle() { return this; }

  // Null once it closed.
  Tab* tab() { return tab_.get(); }
  ProfileHandle* profile() { return profile_; }
  // The tab that opened it, while that one's handle lives.
  TabHandle* opener() { return opener_.get(); }
  void* userdata() const { return userdata_; }
  void set_userdata(void* userdata) { userdata_ = userdata; }

  // tewaza_tab_navigate: false if `url` isn't a URL.
  bool Navigate(const char* url);
  // tewaza_tab_go.
  void Go(tewaza_nav_e nav);
  // TabState as JSON; once closed, the last one.
  std::string StateJson();
  // tewaza_tab_window; zeros once closed.
  tewaza_window_t Window();
  // tewaza_tab_set_window_bounds.
  void SetWindowBounds(const tewaza_rect_t& bounds);
  // tewaza_tab_screenshot.
  void Screenshot(const tewaza_image_options_t& options,
                  tewaza_image_cb done,
                  void* userdata);
  // tewaza_tab_close.
  void Close(bool as_person);
  // tewaza_tab_answer.
  void Answer(uint64_t prompt_id,
              const char* answer,
              tewaza_reply_cb reply,
              void* userdata);
  // Closes it now: the Tab goes, tab.closed follows, then the handle.
  void CloseNow(Tab::CloseReason reason);
  // tewaza_tab_capture_start: null if the tab closed or `config` is
  // wrong. While a capture runs, tab.hand and tab.cursor come.
  CaptureHandle* StartCapture(const tewaza_capture_config_t& config);
  // tewaza_capture_stop. It goes soon (not from inside a frame callback).
  void StopCapture(CaptureHandle* capture);
  // tewaza_tab_person_input: false if `json` isn't a person's event or
  // the tab closed.
  bool PersonInput(const char* json);
  // tewaza_tab_set_paused.
  void SetPaused(bool paused);

  // Tab::Owner:
  void OnTabChanged(Tab* tab) override;
  void OnTabColorsChanged(Tab* tab) override;
  void OnTabHandMoved(Tab* tab, double x, double y, bool pressed) override;
  void OnTabCursorChanged(Tab* tab) override;
  void OnTabPromptOpened(Tab* tab, base::DictValue prompt) override;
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
  std::unique_ptr<tewaza::PersonInput> person_;
  base::WeakPtrFactory<TabHandle> weak_factory_{this};
};

}  // namespace tewaza

#endif  // TEWAZA_BROWSER_TAB_HANDLE_H_
