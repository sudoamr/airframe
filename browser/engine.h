#ifndef TEWAZA_BROWSER_ENGINE_H_
#define TEWAZA_BROWSER_ENGINE_H_

#include <map>
#include <memory>
#include <string>
#include <vector>

#include "base/files/file_path.h"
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

#include "tewaza/browser/exit_location.h"
#include "tewaza/browser/install.h"
#include "tewaza/browser/proxy/proxy_spec.h"

namespace tewaza {

class Profile;

// What the server API (docs/api.md) talks to. Owns profiles, sessions and
// tabs; runs on the browser UI thread.
class Engine {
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

  explicit Engine(const base::FilePath& home);
  Engine(const Engine&) = delete;
  Engine& operator=(const Engine&) = delete;
  ~Engine();

  void set_quit_closure(base::OnceClosure quit) { quit_ = std::move(quit); }
  // Quits as Chrome does on a signal (chrome_browser_main_posix.cc): what's
  // pending on disk first (every profile's cookies, which are otherwise
  // committed every 30 s), then the message loop.
  void Quit();
  base::WeakPtr<Engine> AsWeakPtr() { return weak_factory_.GetWeakPtr(); }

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

  void AddObserver(Observer* observer);
  void RemoveObserver(Observer* observer);

  // From tabs.
  void OnTabChanged(Tab* tab);
  void OnTabThumbnailChanged(Tab* tab);
  content::WebContents* OpenTabFromTab(Tab* opener,
                                       const content::OpenURLParams& params);
  content::WebContents* AdoptContents(
      Tab* opener,
      std::unique_ptr<content::WebContents> contents);
  void CloseTabSoon(const std::string& tab_id);
  // Closes the tab soon if its session has other tabs.
  void CloseTabIfNotAlone(const std::string& tab_id);

 private:
  struct Session {
    std::string id;
    std::string name;
    std::string profile_id;  // empty = this session's temporary profile
    std::optional<ProxySpec> proxy;  // the temporary profile's proxy
    Install install;                 // the temporary profile's install
    std::vector<std::string> tab_ids;
    base::Time created;
    base::Time last_active;
  };

  // Methods.
  Result SessionNew(const base::DictValue& params);
  // session.new / profile.create: with a proxy, the install's time zone and
  // locale come from where the proxy's exit is (exit_location.h) unless
  // given; the answer waits for that.
  void SessionNewLocated(const base::DictValue& params, ResultCallback callback);
  void ProfileCreateLocated(const base::DictValue& params,
                            ResultCallback callback);
  // Looks up where the profile's proxy exits; with a {session} template,
  // tries fresh exits until one's device runs this machine's OS.
  void LocateExit(std::string profile_id,
                  std::string proxy_template,
                  int attempts_left,
                  base::OnceCallback<void(std::optional<ExitLocation>)> done);
  void ApplyExitLocation(Profile* profile,
                         const base::DictValue& params,
                         base::OnceCallback<void(bool located)> done);
  Result SessionClose(const base::DictValue& params);
  Result SessionRename(const base::DictValue& params);
  Result SessionLink(const base::DictValue& params);
  Result ProfileCreate(const base::DictValue& params);
  Result ProfileDelete(const base::DictValue& params);
  Result TabList(const base::DictValue& params);
  Result TabNew(const base::DictValue& params);
  Result TabClose(const base::DictValue& params);
  Result TabNavigate(const base::DictValue& params);
  Result TabWindow(const base::DictValue& params, bool open);
  Result TabDialog(const base::DictValue& params);
  Result ProfileSetProxy(const base::DictValue& params);
  Result TabControl(const base::DictValue& params);
  // Bringing a profile in from another browser on this Mac (browser_import.h).
  void BrowsersList(ResultCallback callback);
  void ProfileImport(const base::DictValue& params, ResultCallback callback);
  void ProfileReimport(const base::DictValue& params, ResultCallback callback);
  // Copies the browser profile into profile `id`'s folder `dir` (empty) and
  // makes the Tewaza profile.
  void ImportInto(std::string id, std::string name, std::string dir,
                  std::string browser, std::string browser_profile,
                  ResultCallback callback);
  static std::string DescribeInput(const std::string& method,
                                   const base::DictValue& params);
  Result TabOpenPopup(const base::DictValue& params);
  Result TabPermission(const base::DictValue& params);
  // input.* and tab.eval: run by the agent's Driver on the tab.
  void Input(const std::string& method,
             const base::DictValue& params,
             ResultCallback callback);
  void Screenshot(const base::DictValue& params, ResultCallback callback);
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
  Profile* ProfileForSession(Session& session);
  Tab* AddTab(Session& session, std::unique_ptr<content::WebContents> contents);
  void CloseTab(const std::string& tab_id);
  void DestroyTemporaryProfile(const std::string& session_id);
  void LoadProfiles();
  void SaveProfiles();
  base::DictValue SessionJson(const Session& session) const;
  base::DictValue ProfileJson(const Profile& profile) const;
  base::DictValue Stats() const;
  void Touch(Session& session);
  void Emit(base::DictValue event);
  void EmitStats();
  void EmitThumbs();
  Session* FindSession(const std::string& id);
  // A saved or temporary profile by its id.
  Profile* FindAnyProfile(const std::string& id);
  Tab* FindTab(const std::string& id);

 public:
  Tab* GetTab(const std::string& id) { return FindTab(id); }

 private:

  const base::FilePath home_;
  std::map<std::string, std::unique_ptr<Profile>> profiles_;  // by id
  // Profile folders, as in Chrome's user data dir: "Default", then
  // "Profile 1", "Profile 2"...
  base::FilePath UserDataDir() const;
  std::string NextProfileDir();
  std::map<std::string, std::string> profile_dirs_;  // by id
  int profiles_created_ = 0;
  std::vector<std::string> profile_order_;
  std::map<std::string, std::unique_ptr<Profile>> temporary_profiles_;  // by session id
  std::map<std::string, Session> sessions_;
  std::vector<std::string> session_order_;
  std::map<std::string, std::unique_ptr<Tab>> tabs_;
  std::map<std::string, Showing> showings_;  // open ones, by id
  int next_id_ = 1;
  base::ObserverList<Observer> observers_;
  base::RepeatingTimer stats_timer_;
  base::RepeatingTimer thumb_timer_;
  base::OnceClosure quit_;
  base::WeakPtrFactory<Engine> weak_factory_{this};
};

}  // namespace tewaza

#endif  // TEWAZA_BROWSER_ENGINE_H_
