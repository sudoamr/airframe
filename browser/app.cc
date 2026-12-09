#include "airside/browser/app.h"

#include <utility>
#include <vector>

#include "base/barrier_closure.h"
#include "base/check.h"
#include "base/files/file_util.h"
#include "base/functional/bind.h"
#include "base/json/json_writer.h"
#include "base/task/bind_post_task.h"
#include "base/version_info/version_info.h"
#include "content/public/browser/storage_partition.h"
#include "services/network/public/mojom/cookie_manager.mojom.h"
#include "airside/app/paths.h"
#include "airside/browser/c_api.h"
#include "airside/browser/memory.h"
#include "airside/browser/profile.h"
#include "airside/browser/profile_handle.h"
#include "airside/common/version.h"
#include "url/gurl.h"

namespace airframe {

namespace {

App* g_app = nullptr;

}  // namespace

App::App(const airframe_runtime_t& runtime)
    : runtime_(runtime),
      task_runner_(base::SequencedTaskRunner::GetCurrentDefault()) {
  CHECK(!g_app);
  g_app = this;
  weak_this_ = weak_factory_.GetWeakPtr();
  // Temporary profiles a crash left behind (before the loop runs, while
  // blocking is fine).
  base::DeletePathRecursively(TemporaryProfilesDir());
  base::DeletePathRecursively(Profile::CacheDirFor(TemporaryProfilesDir()));
}

App::~App() {
  profiles_.clear();
  g_app = nullptr;
}

// static
App* App::Get() {
  return g_app;
}

void App::Start(base::OnceClosure quit_loop) {
  quit_loop_ = std::move(quit_loop);
  task_runner_->PostTask(FROM_HERE,
                         base::BindOnce(&App::RunReady, weak_this_));
}

void App::RunReady() {
  if (!quitting_ && runtime_.ready) {
    runtime_.ready(runtime_.userdata, handle());
  }
}

void App::Quit() {
  if (quitting_) {
    return;
  }
  quitting_ = true;
  // Always from a task (never inside airframe_app_quit), and only once
  // (FinishQuit).
  const base::RepeatingClosure finish = base::BindPostTask(
      task_runner_, base::BindRepeating(&App::FinishQuit, weak_this_));
  task_runner_->PostDelayedTask(FROM_HERE, finish, base::Seconds(3));
  const std::vector<Profile*> profiles = Profile::All();
  const base::RepeatingClosure one_flushed =
      base::BarrierClosure(profiles.size(), finish);
  for (Profile* profile : profiles) {
    profile->GetDefaultStoragePartition()
        ->GetCookieManagerForBrowserProcess()
        ->FlushCookieStore(base::BindOnce(
            [](base::RepeatingClosure done) { done.Run(); }, one_flushed));
  }
}

void App::FinishQuit() {
  if (!quit_loop_) {
    return;  // done already
  }
  if (runtime_.will_quit) {
    runtime_.will_quit(runtime_.userdata, handle());
  }
  std::move(quit_loop_).Run();
}

void App::Post(base::TimeDelta delay, void (*fn)(void*), void* userdata) {
  task_runner_->PostDelayedTask(
      FROM_HERE, base::BindOnce(&App::RunPosted, weak_this_, fn, userdata),
      delay);
}

void App::RunPosted(void (*fn)(void*), void* userdata) {
  if (!quitting_) {
    fn(userdata);
  }
}

void App::Emit(airframe_profile_t* profile,
               airframe_tab_t* tab,
               const base::DictValue& event,
               base::OnceClosure after) {
  // As void*: Bind can't tell whether pointers to the opaque handle types
  // may be held.
  task_runner_->PostTask(
      FROM_HERE,
      base::BindOnce(&App::RunEvent, weak_this_, static_cast<void*>(profile),
                     static_cast<void*>(tab),
                     base::WriteJson(event).value_or("{}"), std::move(after)));
}

void App::RunEvent(void* profile,
                   void* tab,
                   const std::string& json,
                   base::OnceClosure after) {
  if (runtime_.event) {
    runtime_.event(runtime_.userdata, handle(),
                   static_cast<airframe_profile_t*>(profile),
                   static_cast<airframe_tab_t*>(tab), json.c_str());
  }
  if (after) {
    std::move(after).Run();
  }
}

void App::Reply(airframe_reply_cb reply,
                void* userdata,
                bool ok,
                std::string json) {
  if (!reply) {
    return;
  }
  task_runner_->PostTask(FROM_HERE,
                         base::BindOnce(&App::RunReply, weak_this_, reply,
                                        userdata, ok, std::move(json)));
}

void App::RunReply(airframe_reply_cb reply,
                   void* userdata,
                   bool ok,
                   const std::string& json) {
  reply(userdata, ok, json.c_str());
}

void App::Queue(base::OnceClosure run) {
  task_runner_->PostTask(
      FROM_HERE,
      base::BindOnce(
          [](base::WeakPtr<App> app, base::OnceClosure run) {
            if (app) {
              std::move(run).Run();
            }
          },
          weak_this_, std::move(run)));
}

void App::AddProfile(std::unique_ptr<ProfileHandle> profile) {
  profiles_.push_back(std::move(profile));
}

void App::RemoveProfile(ProfileHandle* profile) {
  std::erase_if(profiles_,
                [&](const auto& open) { return open.get() == profile; });
}

bool App::OpenExternal(const GURL& url, airframe_tab_t* tab) {
  if (!runtime_.open_external) {
    return false;
  }
  // The tab's handle stays valid until its tab.closed event returns, which
  // is queued after this.
  task_runner_->PostTask(
      FROM_HERE, base::BindOnce(&App::RunOpenExternal, weak_this_, url.spec(),
                                static_cast<void*>(tab)));
  return true;
}

void App::RunOpenExternal(const std::string& url, void* tab) {
  runtime_.open_external(runtime_.userdata, static_cast<airframe_tab_t*>(tab),
                         url.c_str());
}

}  // namespace airframe

// ---- The C API: the app ---------------------------------------------------

void airframe_app_quit(airframe_app_t* app) {
  airframe::App::From(app)->Quit();
}

void airframe_app_post(airframe_app_t* app,
                     uint32_t delay_ms,
                     void (*fn)(void* userdata),
                     void* userdata) {
  if (app && fn) {
    airframe::App::From(app)->Post(base::Milliseconds(delay_ms), fn, userdata);
  }
}

airframe_string_t airframe_version(void) {
  base::DictValue version;
  version.Set("version", airframe::kVersion);
  version.Set("build", airframe::kBuild);
  version.Set("api", AIRFRAME_API_VERSION);
  version.Set("chromium", version_info::GetVersionNumber());
  return airframe::ToCString(version);
}

airframe_string_t airframe_app_memory(airframe_app_t* app) {
  return airframe::ToCString(airframe::MemoryFootprint());
}

void airframe_string_free(airframe_string_t string) {
  delete[] string.ptr;
}

void airframe_bytes_free(airframe_bytes_t bytes) {
  delete[] bytes.ptr;
}
