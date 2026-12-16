#include "airside/browser/profile_handle.h"

#include <algorithm>
#include <climits>
#include <optional>
#include <utility>
#include <vector>

#include "base/files/file_util.h"
#include "base/functional/bind.h"
#include "base/json/json_reader.h"
#include "base/memory/ptr_util.h"
#include "base/strings/string_number_conversions.h"
#include "base/strings/string_util.h"
#include "base/task/bind_post_task.h"
#include "base/task/sequenced_task_runner.h"
#include "base/task/thread_pool.h"
#include "base/time/time.h"
#include "base/compiler_specific.h"
#include "base/containers/span.h"
#include "content/public/browser/dom_storage_context.h"
#include "content/public/browser/session_storage_namespace_handle.h"
#include "content/public/browser/storage_partition.h"
#include "content/public/browser/web_contents.h"
#include "services/network/public/mojom/cookie_manager.mojom.h"
#include "third_party/blink/public/common/renderer_preferences/renderer_preferences.h"
#include "services/network/public/mojom/network_context.mojom.h"
#include "airside/app/paths.h"
#include "airside/browser/app.h"
#include "airside/browser/c_api.h"
#include "airside/browser/install.h"
#include "airside/browser/profile.h"
#include "airside/browser/profile_fetch.h"
#include "airside/browser/proxy/proxy_spec.h"
#include "airside/browser/tab.h"
#include "airside/browser/tab_handle.h"
#include "airside/browser/tab_history.h"
#include "airside/browser/tab_window_state.h"
#include "url/gurl.h"

namespace airframe {

namespace {

// Temporary profiles' folders are never reused while the app runs (state
// keyed by a profile's path, such as the passkey mock's, would carry over).
int g_next_temporary = 1;

base::FilePath NewTemporaryFolder() {
  const base::FilePath dir = TemporaryProfilesDir();
  for (;; ++g_next_temporary) {
    const base::FilePath path =
        dir.Append("Profile " + base::NumberToString(g_next_temporary));
    if (!base::PathExists(path)) {
      ++g_next_temporary;
      return path;
    }
  }
}

// The same folder, or one inside the other.
bool Overlap(const base::FilePath& a, const base::FilePath& b) {
  return a == b || a.IsParent(b) || b.IsParent(a);
}

base::FilePath Canonical(const base::FilePath& path) {
  const base::FilePath real = base::MakeAbsoluteFilePath(path);
  return real.empty() ? path : real;
}

// The folders the lib keeps for itself: temporary profiles.
std::vector<base::FilePath> ReservedFolders() {
  return {TemporaryProfilesDir()};
}

bool IsRegion(const std::string& region) {
  return region.size() <= 64 && std::ranges::all_of(region, [](char c) {
           return base::IsAsciiAlphaNumeric(c) || c == '_' || c == '-' ||
                  c == '@' || c == '=' || c == ';';
         });
}

// An Install from the C API: types and ranges only (public/airframe.h).
std::optional<Install> ParseInstall(const char* json, std::string* error) {
  std::optional<base::DictValue> dict =
      base::JSONReader::ReadDict(json, base::JSON_PARSE_RFC);
  if (!dict) {
    *error = "install: a JSON object";
    return std::nullopt;
  }
  for (const char* key :
       {"timezone", "locale", "languages", "region"}) {
    const base::Value* value = dict->Find(key);
    if (value && !value->is_string() && !value->is_none()) {
      *error = std::string("install.") + key + ": a string";
      return std::nullopt;
    }
  }
  struct Range {
    const char* key;
    int max;
  };
  for (const Range& range : {Range{"cores", 256}, Range{"memory_gb", 1024}}) {
    const base::Value* value = dict->Find(range.key);
    if (value && !value->is_none() &&
        (!value->is_int() || value->GetInt() < 0 ||
         value->GetInt() > range.max)) {
      *error = std::string("install.") + range.key + ": 0 to " +
               base::NumberToString(range.max);
      return std::nullopt;
    }
  }
  if (const base::Value* window = dict->Find("window");
      window && !window->is_none()) {
    const base::DictValue* rect = window->GetIfDict();
    bool ok = rect != nullptr;
    for (const char* key : {"x", "y", "width", "height"}) {
      ok = ok && rect->FindInt(key).has_value();
    }
    if (!ok || *rect->FindInt("width") <= 0 || *rect->FindInt("height") <= 0) {
      *error = "install.window: {x, y, width, height}, a size above 0";
      return std::nullopt;
    }
  }
  if (const std::string* languages = dict->FindString("languages");
      languages && (!base::IsStringASCII(*languages) ||
                    std::ranges::any_of(*languages, [](char c) {
                      return c < 0x20 || c == 0x7f;
                    }))) {
    *error = "install.languages: e.g. ja,en-US;q=0.9,en;q=0.8";
    return std::nullopt;
  }
  if (const std::string* region = dict->FindString("region");
      region && !IsRegion(*region)) {
    *error = "install.region: e.g. ja_JP";
    return std::nullopt;
  }
  std::optional<Install> install =
      Install::FromDict(*dict, error);
  if (!install) {
    *error = "install." + *error;
  }
  return install;
}

}  // namespace

struct ProfileHandle::PendingFetch {
  std::unique_ptr<ProfileFetch> fetch;
  airframe_reply_cb reply;
  raw_ptr<void> userdata;
};

base::FilePath TemporaryProfilesDir() {
  return GetHomeDir().Append("Temporary");
}

ProfileHandle::ProfileHandle(std::unique_ptr<Profile> profile, bool temporary)
    : profile_(std::move(profile)),
      path_(profile_->GetPath()),
      cache_(profile_->CacheDir()),
      temporary_(temporary),
      install_(profile_->install()) {
  profile_->SetDownloadEvents(base::BindRepeating(
      &ProfileHandle::OnDownloadEvent, weak_factory_.GetWeakPtr()));
  if (!temporary_) {
    // After the host restored its tabs (as it does when it opens it): the
    // sessionStorage of tabs that didn't come back goes, as Chrome's does
    // after its session restore.
    base::SequencedTaskRunner::GetCurrentDefault()->PostDelayedTask(
        FROM_HERE,
        base::BindOnce(&ProfileHandle::DeleteStaleSessionData,
                       weak_factory_.GetWeakPtr()),
        base::Seconds(30));
  }
}

void ProfileHandle::OnDownloadEvent(content::WebContents* contents,
                                    base::DictValue event) {
  // The tab it came from, if it's still a C API tab.
  Tab* tab = Tab::FromWebContents(contents);
  TabHandle* from = tab ? tab->owner()->AsTabHandle() : nullptr;
  App::Get()->Emit(handle(), from ? from->handle() : nullptr, event);
}

void ProfileHandle::Download(uint64_t download_id,
                             const char* path,
                             bool cancel,
                             airframe_reply_cb reply,
                             void* userdata) {
  App* app = App::Get();
  Downloads* downloads = closing_ ? nullptr : profile_->downloads();
  base::expected<void, Downloads::Error> result = base::unexpected(
      Downloads::Error{"not_found", "no such download in this profile"});
  if (downloads && download_id > 0 &&
      download_id <= static_cast<uint64_t>(INT_MAX)) {
    const int id = static_cast<int>(download_id);
    result = cancel ? downloads->Cancel(id)
                    : downloads->Save(id, base::FilePath::FromUTF8Unsafe(
                                              path ? path : ""));
  }
  if (!reply) {
    return;
  }
  if (result.has_value()) {
    app->Reply(reply, userdata, true, "{}");
  } else {
    app->Reply(reply, userdata, false,
               ErrorJson(result.error().code, result.error().message));
  }
}

ProfileHandle::~ProfileHandle() {
  fetches_.clear();
  // Their pages go before their profile.
  tabs_.clear();
  if (!profile_) {
    return;
  }
  // The app is quitting with it open.
  profile_.reset();
  if (temporary_) {
    base::ThreadPool::PostTask(
        FROM_HERE,
        {base::MayBlock(), base::TaskShutdownBehavior::BLOCK_SHUTDOWN},
        base::BindOnce(
            [](base::FilePath path, base::FilePath cache) {
              base::DeletePathRecursively(path);
              base::DeletePathRecursively(cache);
            },
            path_, cache_));
  }
}

// static
std::unique_ptr<ProfileHandle> ProfileHandle::Open(
    const airframe_profile_config_t& config,
    std::string* error) {
  std::optional<Install> install;
  if (config.install) {
    install = ParseInstall(config.install, error);
    if (!install) {
      *error = ErrorJson("bad_request", *error);
      return nullptr;
    }
  }
  std::optional<ProxySpec> proxy;
  if (config.proxy && *config.proxy) {
    proxy = ProxySpec::Parse(config.proxy);
    if (!proxy) {
      *error = ErrorJson("bad_request",
                         "proxy: socks5://user:pass@host:port or http://...");
      return nullptr;
    }
  }
  const bool temporary = !config.path;
  base::FilePath path;
  if (temporary) {
    path = NewTemporaryFolder();
  } else {
    path = base::FilePath(config.path);
    if (!path.IsAbsolute() || path.ReferencesParent()) {
      *error = ErrorJson("bad_request", "path: an absolute path");
      return nullptr;
    }
    for (const base::FilePath& reserved : ReservedFolders()) {
      if (Overlap(path, reserved)) {
        *error = ErrorJson("bad_request",
                           "path: " + reserved.value() + " is the lib's own");
        return nullptr;
      }
    }
  }
  if (!base::CreateDirectory(path) || !base::PathIsWritable(path)) {
    *error = ErrorJson("failed", "can't write to " + path.value());
    return nullptr;
  }
  // Compared as they really are (symlinks, /tmp and /private/tmp...).
  const base::FilePath real = Canonical(path);
  if (!temporary) {
    for (const base::FilePath& reserved : ReservedFolders()) {
      if (Overlap(real, Canonical(reserved))) {
        *error = ErrorJson("bad_request",
                           "path: " + reserved.value() + " is the lib's own");
        return nullptr;
      }
    }
  }
  for (Profile* open : Profile::All()) {
    if (Overlap(real, Canonical(open->GetPath()))) {
      *error = ErrorJson("busy", "a profile is open in " +
                                     open->GetPath().value() + " already");
      return nullptr;
    }
  }
  auto profile = std::make_unique<Profile>(path, temporary);
  // Before anything uses the network or starts a renderer.
  if (install) {
    profile->SetInstall(std::move(*install));
  }
  profile->SetProxy(std::move(proxy));
  return base::WrapUnique(new ProfileHandle(std::move(profile), temporary));
}

bool ProfileHandle::SetRegion(const char* json) {
  if (closing_ || !json) {
    return false;
  }
  std::string error;
  auto incoming = ParseInstall(json, &error);
  if (!incoming) {
    return false;
  }
  install_.locale = incoming->locale;
  install_.languages = incoming->languages;
  install_.timezone = incoming->timezone;
  install_.region = incoming->region;
  profile_->SetInstall(install_);
  for (const auto& handle : tabs_) {
    if (Tab* tab = handle->tab()) {
      tab->contents()->GetMutableRendererPrefs()->accept_languages =
          install_.AcceptLanguages();
      tab->contents()->SyncRendererPrefs();
    }
  }
  return true;
}

bool ProfileHandle::SetProxy(const char* proxy) {
  if (closing_) {
    return false;
  }
  std::optional<ProxySpec> spec;
  if (proxy && *proxy) {
    spec = ProxySpec::Parse(proxy);
    if (!spec) {
      return false;
    }
  }
  profile_->SetProxy(std::move(spec));
  for (const auto& tab : tabs_) {
    if (Tab* open = tab->tab()) {
      open->OnProxyChanged();
    }
  }
  return true;
}

void ProfileHandle::Fetch(const char* request,
                          airframe_reply_cb reply,
                          void* userdata) {
  if (closing_) {
    App::Get()->Reply(reply, userdata, false,
                      ErrorJson("closed", "the profile is closing"));
    return;
  }
  std::string error;
  std::unique_ptr<ProfileFetch> fetch =
      ProfileFetch::Create(profile_.get(), request ? request : "", &error);
  if (!fetch) {
    App::Get()->Reply(reply, userdata, false, ErrorJson("bad_request", error));
    return;
  }
  ProfileFetch* raw = fetch.get();
  fetches_[raw] = base::WrapUnique(
      new PendingFetch{std::move(fetch), reply, userdata});
  raw->Start(base::BindOnce(&ProfileHandle::OnFetched,
                            weak_factory_.GetWeakPtr(), raw));
}

void ProfileHandle::OnFetched(ProfileFetch* fetch, bool ok, std::string json) {
  auto it = fetches_.find(fetch);
  if (it == fetches_.end()) {
    return;
  }
  // Goes at the end of this, with the fetch whose callback this is.
  std::unique_ptr<PendingFetch> pending = std::move(it->second);
  fetches_.erase(it);
  App::Get()->Reply(pending->reply, pending->userdata, ok, std::move(json));
}

TabHandle* ProfileHandle::NewTab(const airframe_tab_config_t& config) {
  if (closing_) {
    return nullptr;
  }
  gfx::Rect window;
  if (config.window) {
    window = gfx::Rect(config.window->x, config.window->y,
                       config.window->width, config.window->height);
    if (window.IsEmpty()) {
      return nullptr;
    }
  }
  if (config.page_width > 0 && config.page_height > 0) {
    // The page that size from the start, as a script resizing the window
    // the tab would open with.
    if (window.IsEmpty()) {
      window = profile_->install().window;
    }
    if (window.IsEmpty()) {
      window = ChromeDefaultWindowBounds();
    }
    window = WindowForPage(window,
                           gfx::Size(config.page_width, config.page_height),
                           kChromeTopInset);
  }
  if (config.history && config.history_len > 0) {
    return RestoreTab(config, window);
  }
  const GURL url = UrlFromUserText(config.url);
  if (!url.is_valid()) {
    return nullptr;
  }
  content::WebContents::CreateParams create(profile_.get());
  TabHandle* tab = AddTab(/*opener=*/nullptr,
                          content::WebContents::Create(create), window,
                          config.userdata);
  tab->tab()->Navigate(url);
  return tab;
}

TabHandle* ProfileHandle::RestoreTab(const airframe_tab_config_t& config,
                                     const gfx::Rect& window) {
  // SAFETY: the host gives `history_len` bytes at `history`.
  std::optional<RestoredHistory> history = DecodeTabHistory(
      UNSAFE_BUFFERS(base::span(config.history, config.history_len)),
      profile_.get());
  if (!history) {
    return nullptr;
  }
  if (history->entries.empty()) {
    // It never left its first blank page: a new tab, as Chrome has none
    // to restore.
    airframe_tab_config_t blank = config;
    blank.history = nullptr;
    blank.history_len = 0;
    blank.url = nullptr;
    return NewTab(blank);
  }
  // As Chrome's CreateRestoredTab: no renderer until it loads, and its
  // sessionStorage back; its entries go in when it loads (Tab::Load).
  // Not made hidden, unlike Chrome's background tabs: every tab here is
  // visible (its view too, which takes the person's and agent's input).
  content::WebContents::CreateParams create(profile_.get());
  create.desired_renderer_state =
      content::WebContents::CreateParams::kNoRendererProcess;
  std::unique_ptr<content::WebContents> contents;
  if (!history->session_storage_id.empty() && !temporary_) {
    scoped_refptr<content::SessionStorageNamespaceHandle> storage =
        profile_->GetDefaultStoragePartition()
            ->GetDOMStorageContext()
            ->RecreateSessionStorage(history->session_storage_id);
    contents = content::WebContents::CreateWithSessionStorage(
        create, content::CreateMapWithDefaultSessionStorageNamespace(
                    profile_.get(), storage));
  } else {
    contents = content::WebContents::Create(create);
  }
  return AddTab(/*opener=*/nullptr, std::move(contents), window,
                config.userdata,
                std::make_unique<RestoredHistory>(std::move(*history)));
}

void ProfileHandle::DeleteStaleSessionData() {
  if (profile_ && !closing_) {
    profile_->GetDefaultStoragePartition()->DeleteStaleSessionData();
  }
}

TabHandle* ProfileHandle::AddTab(TabHandle* opener,
                                 std::unique_ptr<content::WebContents> contents,
                                 const gfx::Rect& window,
                                 void* userdata,
                                 std::unique_ptr<RestoredHistory> restore) {
  tabs_.push_back(std::make_unique<TabHandle>(
      this, opener, std::move(contents), window, userdata,
      std::move(restore)));
  return tabs_.back().get();
}

void ProfileHandle::RemoveTab(TabHandle* tab) {
  std::erase_if(tabs_, [&](const auto& open) { return open.get() == tab; });
}

void ProfileHandle::Close(bool erase) {
  if (closing_) {
    return;
  }
  closing_ = true;
  erase = erase || temporary_;
  // Its tabs first: their tab.closed events come before profile.closed.
  std::vector<TabHandle*> open;
  for (const auto& tab : tabs_) {
    open.push_back(tab.get());
  }
  for (TabHandle* tab : open) {
    tab->CloseNow(Tab::CloseReason::kProfile);
  }
  // Its fetches end here: their network goes with the profile.
  for (auto& [raw, pending] : fetches_) {
    App::Get()->Reply(pending->reply, pending->userdata, false,
                      ErrorJson("closed", "the profile closed"));
  }
  fetches_.clear();
  if (erase) {
    OnFlushed(/*erase=*/true);
    return;
  }
  // Its cookies to disk first, as App::Quit does (3 s at most): they're
  // otherwise committed every 30 s.
  const base::RepeatingClosure flushed = base::BindPostTask(
      base::SequencedTaskRunner::GetCurrentDefault(),
      base::BindRepeating(&ProfileHandle::OnFlushed,
                          weak_factory_.GetWeakPtr(), /*erase=*/false));
  base::SequencedTaskRunner::GetCurrentDefault()->PostDelayedTask(
      FROM_HERE, flushed, base::Seconds(3));
  profile_->GetDefaultStoragePartition()
      ->GetCookieManagerForBrowserProcess()
      ->FlushCookieStore(base::BindOnce(
          [](base::RepeatingClosure done) { done.Run(); }, flushed));
}

void ProfileHandle::OnFlushed(bool erase) {
  if (!profile_) {
    return;  // done already
  }
  profile_.reset();
  if (!erase) {
    OnErased(/*erased=*/false);
    return;
  }
  Erase(/*passes=*/2);
}

void ProfileHandle::Erase(int passes) {
  if (passes == 0) {
    OnErased(/*erased=*/true);
    return;
  }
  // The network service closes the profile's network context after the
  // profile is gone, and writes a few files as it does (Network Persistent
  // State, the Reporting and NEL journal), with no signal when it's done:
  // so the folder is erased once now and once again a little later.
  base::ThreadPool::PostDelayedTask(
      FROM_HERE,
      {base::MayBlock(), base::TaskShutdownBehavior::BLOCK_SHUTDOWN},
      base::BindOnce(
          [](base::FilePath path, base::FilePath cache,
             base::OnceClosure next) {
            base::DeletePathRecursively(path);
            base::DeletePathRecursively(cache);
            std::move(next).Run();
          },
          path_, cache_,
          base::BindPostTaskToCurrentDefault(base::BindOnce(
              &ProfileHandle::Erase, weak_factory_.GetWeakPtr(), passes - 1))),
      passes == 2 ? base::TimeDelta() : base::Seconds(2));
}

void ProfileHandle::OnErased(bool erased) {
  App* app = App::Get();
  app->Emit(handle(), /*tab=*/nullptr,
            base::DictValue().Set("type", "profile.closed").Set("erased", erased),
            base::BindOnce(&App::RemoveProfile, app->AsWeakPtr(),
                           base::Unretained(this)));
}

}  // namespace airframe

// ---- The C API: profiles --------------------------------------------------

airframe_profile_t* airframe_profile_open(airframe_app_t* app,
                                      const airframe_profile_config_t* config,
                                      airframe_string_t* error) {
  std::string why;
  std::unique_ptr<airframe::ProfileHandle> profile;
  if (!app || !config) {
    why = airframe::ErrorJson("bad_request", "app and config");
  } else {
    profile = airframe::ProfileHandle::Open(*config, &why);
  }
  if (!profile) {
    if (error) {
      *error = airframe::ToCString(why);
    }
    return nullptr;
  }
  profile->set_userdata(config->userdata);
  airframe_profile_t* handle = profile->handle();
  airframe::App::From(app)->AddProfile(std::move(profile));
  return handle;
}

void airframe_profile_close(airframe_profile_t* profile) {
  if (profile) {
    airframe::ProfileHandle::From(profile)->Close(/*erase=*/false);
  }
}

void airframe_profile_delete(airframe_profile_t* profile) {
  if (profile) {
    airframe::ProfileHandle::From(profile)->Close(/*erase=*/true);
  }
}

void* airframe_profile_userdata(airframe_profile_t* profile) {
  return profile ? airframe::ProfileHandle::From(profile)->userdata() : nullptr;
}

void airframe_profile_set_userdata(airframe_profile_t* profile, void* userdata) {
  if (profile) {
    airframe::ProfileHandle::From(profile)->set_userdata(userdata);
  }
}

airframe_string_t airframe_profile_install(airframe_profile_t* profile) {
  if (!profile) {
    return airframe::ToCString(base::DictValue());
  }
  return airframe::ToCString(
      airframe::ProfileHandle::From(profile)->InstallAsSeen());
}

bool airframe_profile_set_region(airframe_profile_t* profile, const char* json) {
  return profile && airframe::ProfileHandle::From(profile)->SetRegion(json);
}

bool airframe_profile_set_proxy(airframe_profile_t* profile, const char* proxy) {
  return profile && airframe::ProfileHandle::From(profile)->SetProxy(proxy);
}

void airframe_profile_fetch(airframe_profile_t* profile,
                          const char* request,
                          airframe_reply_cb reply,
                          void* userdata) {
  if (profile) {
    airframe::ProfileHandle::From(profile)->Fetch(request, reply, userdata);
  }
}

// ---- The C API: downloads -------------------------------------------------

void airframe_download_save(airframe_profile_t* profile,
                          uint64_t download_id,
                          const char* path,
                          airframe_reply_cb reply,
                          void* userdata) {
  if (profile) {
    airframe::ProfileHandle::From(profile)->Download(download_id, path,
                                                   /*cancel=*/false, reply,
                                                   userdata);
  }
}

void airframe_download_cancel(airframe_profile_t* profile,
                            uint64_t download_id,
                            airframe_reply_cb reply,
                            void* userdata) {
  if (profile) {
    airframe::ProfileHandle::From(profile)->Download(download_id, nullptr,
                                                   /*cancel=*/true, reply,
                                                   userdata);
  }
}
