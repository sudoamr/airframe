#include "tewaza/browser/app.h"

#include <string.h>

#include <string_view>
#include <utility>
#include <vector>

#include "base/barrier_closure.h"
#include "base/check.h"
#include "base/compiler_specific.h"
#include "base/functional/bind.h"
#include "base/json/json_writer.h"
#include "base/task/bind_post_task.h"
#include "base/version_info/version_info.h"
#include "content/public/browser/storage_partition.h"
#include "services/network/public/mojom/cookie_manager.mojom.h"
#include "tewaza/browser/legacy_server.h"
#include "tewaza/browser/memory.h"
#include "tewaza/browser/profile.h"
#include "tewaza/common/version.h"
#include "url/gurl.h"

namespace tewaza {

namespace {

App* g_app = nullptr;

// A copy the host frees with tewaza_string_free.
tewaza_string_t ToCString(std::string_view text) {
  char* ptr = new char[text.size() + 1];
  // SAFETY: `ptr` has text.size() + 1 chars.
  UNSAFE_BUFFERS(memcpy(ptr, text.data(), text.size());
                 ptr[text.size()] = '\0';)
  return {ptr, text.size()};
}

tewaza_string_t ToCString(const base::DictValue& dict) {
  return ToCString(base::WriteJson(dict).value_or("{}"));
}

}  // namespace

App::App(const tewaza_runtime_t& runtime)
    : runtime_(runtime),
      task_runner_(base::SequencedTaskRunner::GetCurrentDefault()) {
  CHECK(!g_app);
  g_app = this;
  weak_this_ = weak_factory_.GetWeakPtr();
}

App::~App() {
  // The server first, as it held the tabs and profiles.
  legacy_server_.reset();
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
  // Always from a task (never inside tewaza_app_quit), and only once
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

void App::Emit(tewaza_profile_t* profile,
               tewaza_tab_t* tab,
               const base::DictValue& event) {
  if (!runtime_.event) {
    return;
  }
  // As void*: Bind can't tell whether pointers to the opaque handle types
  // may be held.
  task_runner_->PostTask(
      FROM_HERE,
      base::BindOnce(&App::RunEvent, weak_this_, static_cast<void*>(profile),
                     static_cast<void*>(tab),
                     base::WriteJson(event).value_or("{}")));
}

void App::RunEvent(void* profile, void* tab, const std::string& json) {
  runtime_.event(runtime_.userdata, handle(),
                 static_cast<tewaza_profile_t*>(profile),
                 static_cast<tewaza_tab_t*>(tab), json.c_str());
}

bool App::OpenExternal(const GURL& url) {
  if (!runtime_.open_external) {
    return false;
  }
  task_runner_->PostTask(FROM_HERE, base::BindOnce(&App::RunOpenExternal,
                                                   weak_this_, url.spec()));
  return true;
}

void App::RunOpenExternal(const std::string& url) {
  // TODO(tabs): the tab's handle, once tabs have one.
  runtime_.open_external(runtime_.userdata, /*tab=*/nullptr, url.c_str());
}

void App::SetLegacyServer(std::unique_ptr<LegacyServer> server) {
  CHECK(!legacy_server_);
  legacy_server_ = std::move(server);
}

}  // namespace tewaza

// ---- The C API: the app ---------------------------------------------------

void tewaza_app_quit(tewaza_app_t* app) {
  tewaza::App::From(app)->Quit();
}

void tewaza_app_post(tewaza_app_t* app,
                     uint32_t delay_ms,
                     void (*fn)(void* userdata),
                     void* userdata) {
  if (app && fn) {
    tewaza::App::From(app)->Post(base::Milliseconds(delay_ms), fn, userdata);
  }
}

tewaza_string_t tewaza_version(void) {
  base::DictValue version;
  version.Set("version", tewaza::kVersion);
  version.Set("api", TEWAZA_API_VERSION);
  version.Set("chromium", version_info::GetVersionNumber());
  return tewaza::ToCString(version);
}

tewaza_string_t tewaza_app_memory(tewaza_app_t* app) {
  return tewaza::ToCString(tewaza::MemoryFootprint());
}

void tewaza_string_free(tewaza_string_t string) {
  delete[] string.ptr;
}

void tewaza_bytes_free(tewaza_bytes_t bytes) {
  delete[] bytes.ptr;
}
