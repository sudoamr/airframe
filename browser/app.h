#ifndef TEWAZA_BROWSER_APP_H_
#define TEWAZA_BROWSER_APP_H_

#include <memory>
#include <string>
#include <vector>

#include "base/functional/callback.h"
#include "base/memory/scoped_refptr.h"
#include "base/memory/weak_ptr.h"
#include "base/task/sequenced_task_runner.h"
#include "base/time/time.h"
#include "base/values.h"
#include "tewaza/public/tewaza.h"

class GURL;

// The C API's app handle is the App (below).
struct tewaza_app_s {
 protected:
  tewaza_app_s() = default;
  ~tewaza_app_s() = default;
};

namespace tewaza {

class ProfileHandle;

// The engine in the browser process: what public/tewaza.h calls
// tewaza_app_t. One per process, made by BrowserMainParts. It runs the
// host's runtime callbacks, always from a task on the loop, never from
// inside a call into the lib.
class App : public tewaza_app_s {
 public:
  explicit App(const tewaza_runtime_t& runtime);
  App(const App&) = delete;
  App& operator=(const App&) = delete;
  ~App();

  // The process's app, or null (child processes, before the browser starts
  // and after it ends).
  static App* Get();
  static App* From(tewaza_app_t* app) { return static_cast<App*>(app); }
  tewaza_app_t* handle() { return this; }

  // The loop is about to run: runtime.ready comes from it next.
  void Start(base::OnceClosure quit_loop);

  // tewaza_app_quit, and SIGTERM / SIGINT / SIGHUP, as Chrome quits on a
  // signal (chrome_browser_main_posix.cc): every profile's cookies to disk
  // first (otherwise committed every 30 s; 3 s at most), then
  // runtime.will_quit, then the loop ends (and the tabs and profiles close
  // with it).
  void Quit();

  // tewaza_app_post: callable from any thread.
  void Post(base::TimeDelta delay, void (*fn)(void*), void* userdata);

  // Queues `event` for runtime.event; `after` runs once it returned (or
  // would have, with no runtime.event).
  void Emit(tewaza_profile_t* profile,
            tewaza_tab_t* tab,
            const base::DictValue& event,
            base::OnceClosure after = base::OnceClosure());

  // Queues a call of a tewaza_reply_cb.
  void Reply(tewaza_reply_cb reply, void* userdata, bool ok, std::string json);

  // Queues `run`, a call of one of the host's callbacks (never from inside
  // a call into the lib). Dropped if the app goes first.
  void Queue(base::OnceClosure run);

  // The profiles opened through the C API (profile_handle.h). The app owns
  // them: they close with it, if not before.
  void AddProfile(std::unique_ptr<ProfileHandle> profile);
  // After its profile.closed event returned.
  void RemoveProfile(ProfileHandle* profile);

  // Hands `url`, which `tab` opens (a C API tab, or null), to the host's
  // runtime.open_external, if it has one (it opens it where the person
  // is); false: open it on this machine.
  bool OpenExternal(const GURL& url, tewaza_tab_t* tab);

  // TODO(split): today's server, still on the lib's insides. The bridge
  // (legacy/legacy_server.h) makes it; the app owns it. Goes before the
  // tabs and profiles do.
  class LegacyServer {
   public:
    virtual ~LegacyServer() = default;
  };
  void SetLegacyServer(std::unique_ptr<LegacyServer> server);

  base::WeakPtr<App> AsWeakPtr() { return weak_factory_.GetWeakPtr(); }

 private:
  void RunReady();
  void RunPosted(void (*fn)(void*), void* userdata);
  void RunEvent(void* profile,
                void* tab,
                const std::string& json,
                base::OnceClosure after);
  void RunReply(tewaza_reply_cb reply,
                void* userdata,
                bool ok,
                const std::string& json);
  void RunOpenExternal(const std::string& url, void* tab);
  void FinishQuit();

  const tewaza_runtime_t runtime_;
  const scoped_refptr<base::SequencedTaskRunner> task_runner_;
  base::OnceClosure quit_loop_;
  bool quitting_ = false;
  std::unique_ptr<LegacyServer> legacy_server_;
  std::vector<std::unique_ptr<ProfileHandle>> profiles_;
  // Made once, on the loop's thread, so other threads can copy it.
  base::WeakPtr<App> weak_this_;
  base::WeakPtrFactory<App> weak_factory_{this};
};

}  // namespace tewaza

#endif  // TEWAZA_BROWSER_APP_H_
