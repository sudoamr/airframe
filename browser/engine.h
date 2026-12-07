#ifndef TEWAZA_BROWSER_ENGINE_H_
#define TEWAZA_BROWSER_ENGINE_H_

#include <map>
#include <memory>
#include <string>
#include <vector>

#include "base/memory/raw_ptr.h"
#include "base/functional/callback.h"
#include "base/memory/weak_ptr.h"
#include "base/observer_list.h"
#include "base/time/time.h"
#include "base/timer/timer.h"
#include "base/types/expected.h"
#include "base/values.h"
#include "tewaza/browser/tab.h"

namespace content {
struct OpenURLParams;
class WebContents;
}  // namespace content

namespace tewaza {

class Profile;

// What the server API (docs/api.md) still talks to for tabs, tools, shows
// and stats; runs on the browser UI thread. TODO(split): sessions and
// profiles are the server's now (server/sessions.h); this goes too, with
// task 11.
class Engine : public Tab::Owner {
 public:
  struct Error {
    std::string code;  // bad_request, not_found, unsupported, internal
    std::string message;
  };
  using Result = base::expected<base::Value, Error>;
  using ResultCallback = base::OnceCallback<void(Result)>;

  class Observer : public base::CheckedObserver {
   public:
    // One event of docs/api.md, e.g. {"type": "tab.updated", "tab": {...}}.
    virtual void OnEvent(const base::DictValue& event) = 0;
  };

  // TODO(split): the server's sessions, which the Engine's tabs belong to
  // (through the legacy adapter, legacy/legacy_server.cc).
  class Sessions {
   public:
    virtual ~Sessions() = default;
    virtual bool HasSession(const std::string& id) = 0;
    // Newest first.
    virtual std::vector<std::string> SessionIds() = 0;
    // The profile the session's new tabs open in (opened if needed). Null,
    // with `error`, if it can't.
    virtual Profile* ProfileForNewTab(const std::string& session_id,
                                      std::string* error) = 0;
    // A new id ("t_12"): ids are the server's.
    virtual std::string NewId(const std::string& prefix) = 0;
    // A tab of the session opened or closed (session.updated).
    virtual void OnTabsChanged(const std::string& session_id) = 0;
    // A tab of the session changed (it was active).
    virtual void OnActive(const std::string& session_id) = 0;
  };

  explicit Engine(Sessions* sessions);
  Engine(const Engine&) = delete;
  Engine& operator=(const Engine&) = delete;
  ~Engine() override;

  // server.quit: quits the app (App::Quit).
  void Quit();

  // Runs one API method.
  void Call(const std::string& method,
            const base::DictValue& params,
            ResultCallback callback);
  // The "hello" snapshot.
  base::DictValue State() const;
  // The tab's favicon as PNG, if it has one.
  std::optional<std::vector<uint8_t>> Favicon(const std::string& tab_id);
  void CaptureThumbnail(const std::string& tab_id,
                        int width,
                        Tab::ThumbnailCallback callback);

  // TODO(split): for the server's sessions. The session's tabs, in order.
  std::vector<std::string> TabIds(const std::string& session_id) const;
  // Closes the session's tabs now.
  void CloseSessionTabs(const std::string& session_id);
  // Closes every tab open in `profile` now.
  void CloseProfileTabs(Profile* profile);

  void AddObserver(Observer* observer);
  void RemoveObserver(Observer* observer);

  // Tab::Owner, for its tabs:
  void OnTabChanged(Tab* tab) override;
  void OnTabStoppedLoading(Tab* tab) override;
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

 private:
  // Methods.
  Result TabList(const base::DictValue& params);
  Result TabNew(const base::DictValue& params);
  Result TabClose(const base::DictValue& params);
  Result TabNavigate(const base::DictValue& params);
  Result TabWindow(const base::DictValue& params, bool open);
  Result TabDialog(const base::DictValue& params);
  Result TabControl(const base::DictValue& params);
  static std::string DescribeInput(const std::string& method,
                                   const base::DictValue& params);
  Result TabOpenPopup(const base::DictValue& params);
  Result TabPermission(const base::DictValue& params);
  // The agent's tools (tools.h: input.*, tab.eval, tab.screenshot), on
  // the tab `params` names.
  void Input(const std::string& method,
             const base::DictValue& params,
             ResultCallback callback);
  base::Value Methods() const;

  // Showing a tab to the user (tab.show): Tewaza Desktop puts a small card on
  // screen; the user opens the tab, does what the message asks and says
  // Done (or dismisses the card). The caller waits for that.
  struct Showing {
    std::string id;
    std::string tab_id;
    std::string message;
    std::string state;  // "waiting", "opened", "done", "dismissed"
    double created = 0;
    std::vector<ResultCallback> waiters;
  };
  void TabShow(const base::DictValue& params, ResultCallback callback);
  Result ShowChange(const base::DictValue& params, const std::string& state);
  void EmitShow(const Showing& showing, bool created);
  base::DictValue ShowJson(const Showing& showing) const;

  // Helpers.
  void CloseTabSoon(const std::string& tab_id);
  // Closes the tab soon if its session has other tabs.
  void CloseTabIfNotAlone(const std::string& tab_id);
  Tab* AddTab(const std::string& session_id,
              std::unique_ptr<content::WebContents> contents);
  void CloseTab(const std::string& tab_id);
  base::DictValue Stats() const;
  void Emit(base::DictValue event);
  void EmitStats();
  void EmitThumbs();
  void EmitThumb(Tab* tab);
  Tab* FindTab(const std::string& id);

 public:
  Tab* GetTab(const std::string& id) { return FindTab(id); }

 private:

  const raw_ptr<Sessions> sessions_;
  std::map<std::string, std::unique_ptr<Tab>> tabs_;
  // Each session's tabs, in order, by session id.
  std::map<std::string, std::vector<std::string>> session_tabs_;
  std::map<std::string, Showing> showings_;  // open ones, by id
  base::ObserverList<Observer> observers_;
  base::RepeatingTimer stats_timer_;
  base::RepeatingTimer thumb_timer_;
  base::WeakPtrFactory<Engine> weak_factory_{this};
};

}  // namespace tewaza

#endif  // TEWAZA_BROWSER_ENGINE_H_
