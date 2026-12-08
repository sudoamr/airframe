#include "airside/server/profiles.h"

#include <algorithm>
#include <utility>

#include "base/files/file_enumerator.h"
#include "base/files/file_util.h"
#include "base/functional/bind.h"
#include "base/json/json_reader.h"
#include "base/json/json_writer.h"
#include "base/logging.h"
#include "base/strings/string_number_conversions.h"
#include "base/task/thread_pool.h"
#include "base/time/time.h"
#include "airside/server/browser_import.h"
#include "airside/server/exits.h"
#include "airside/server/installs.h"
#include "airside/server/lib_json.h"
#include "airside/server/proxy_url.h"

namespace airside::server {

namespace {

constexpr char kDefaultProfileId[] = "p_default";
// Exits to try for one whose device runs this machine's OS: about 1 in 25
// of a residential pool are Apple devices (measured on Apify's), so this
// finds one almost always.
constexpr int kExitAttempts = 120;

// A proxy as the API shows it: without its password.
base::Value ProxyJson(const std::optional<std::string>& proxy) {
  std::optional<ProxyUrl> url =
      proxy ? ProxyUrl::Parse(*proxy) : std::nullopt;
  return url ? base::Value(url->ToUrl(/*with_password=*/false))
             : base::Value();
}

bool HasPassword(const std::optional<std::string>& proxy) {
  std::optional<ProxyUrl> url =
      proxy ? ProxyUrl::Parse(*proxy) : std::nullopt;
  return url && !url->password.empty();
}

// What an imported profile is: the browser it came from ran on this Mac,
// as itself, so sites know that account with this machine's hardware, the
// browser's languages and window, and the Mac's appearance.
base::DictValue ImportedInstall(const ImportResult& result) {
  base::DictValue install;
  install.Set("languages", result.accept_languages);
  install.Set("appearance", HostAppearance());
  if (result.window_width > 0 && result.window_height > 0) {
    install.Set("window", base::DictValue()
                              .Set("x", result.window_x)
                              .Set("y", result.window_y)
                              .Set("width", result.window_width)
                              .Set("height", result.window_height));
  }
  return install;
}

// An install as the API shows it: every field, empty / 0 = this machine's
// own value (as the lib's Install::ToDict).
base::DictValue NormalizedInstall(const base::DictValue* install) {
  base::DictValue empty;
  const base::DictValue& from = install ? *install : empty;
  auto text = [&](const char* key) {
    const std::string* value = from.FindString(key);
    return value ? *value : std::string();
  };
  base::DictValue d;
  d.Set("timezone", text("timezone"));
  d.Set("locale", text("locale"));
  d.Set("languages", text("languages"));
  const std::string appearance = text("appearance");
  d.Set("appearance", appearance.empty() ? "light" : appearance);
  d.Set("region", text("region"));
  d.Set("cores", from.FindInt("cores").value_or(0));
  d.Set("memory_gb", from.FindInt("memory_gb").value_or(0));
  const base::DictValue* window = from.FindDict("window");
  const std::optional<int> x = window ? window->FindInt("x") : std::nullopt;
  const std::optional<int> y = window ? window->FindInt("y") : std::nullopt;
  const std::optional<int> width =
      window ? window->FindInt("width") : std::nullopt;
  const std::optional<int> height =
      window ? window->FindInt("height") : std::nullopt;
  if (x && y && width && height && *width > 0 && *height > 0) {
    d.Set("window", base::DictValue()
                        .Set("x", *x)
                        .Set("y", *y)
                        .Set("width", *width)
                        .Set("height", *height));
  } else {
    d.Set("window", base::Value());
  }
  return d;
}

std::optional<base::DictValue> ReadJsonFile(const base::FilePath& path,
                                            bool* exists) {
  std::string json;
  *exists = base::ReadFileToString(path, &json);
  if (!*exists) {
    return std::nullopt;
  }
  return base::JSONReader::ReadDict(json, base::JSON_PARSE_RFC);
}

// What an older server kept in a profile's own prefs (its Preferences
// file, "tewaza.*": the name before Airside): the install, the proxy and
// where it was imported from.
// Read once, when profiles.json doesn't have them yet.
struct SavedInFolder {
  base::DictValue install;
  std::optional<std::string> proxy;
  base::Value imported_from;
};

SavedInFolder ReadFolderPrefs(const base::FilePath& folder) {
  SavedInFolder saved;
  bool exists = false;
  std::optional<base::DictValue> prefs =
      ReadJsonFile(folder.Append("Preferences"), &exists);
  const base::DictValue* old = prefs ? prefs->FindDict("tewaza") : nullptr;
  if (!old) {
    saved.install = NormalizedInstall(nullptr);
    return saved;
  }
  saved.install = NormalizedInstall(old->FindDict("install"));
  if (const std::string* proxy = old->FindString("proxy")) {
    if (std::optional<ProxyUrl> url = ProxyUrl::Parse(*proxy)) {
      saved.proxy = url->ToUrl(/*with_password=*/true);
    }
  }
  if (const base::DictValue* from = old->FindDict("imported_from");
      from && !from->empty()) {
    saved.imported_from = base::Value(from->Clone());
  }
  return saved;
}

}  // namespace

struct Profiles::NewParams {
  std::string name;
  bool temporary = false;
  base::DictValue install;
  std::optional<std::string> proxy;
  base::Value exit;
  // False: it has a proxy whose exit couldn't be located.
  bool located = true;
};

struct Profiles::Probe {
  raw_ptr<airframe_profile_t> handle;
};

Profiles::Profiles(airframe_app_t* app,
                   const base::FilePath& home,
                   std::string safe_storage_password,
                   EmitCallback emit)
    : app_(app),
      home_(home),
      safe_storage_password_(std::move(safe_storage_password)),
      emit_(std::move(emit)),
      file_runner_(base::ThreadPool::CreateSequencedTaskRunner(
          {base::MayBlock(), base::TaskShutdownBehavior::BLOCK_SHUTDOWN})),
      secrets_(home, file_runner_),
      profiles_writer_(home.Append("profiles.json"),
                       file_runner_,
                       base::Seconds(2)) {
  Load();
}

Profiles::~Profiles() {
  WillQuit();
}

void Profiles::WillQuit() {
  if (profiles_writer_.HasPendingWrite()) {
    profiles_writer_.DoScheduledWrite();
  }
}

// ---- Methods ------------------------------------------------------------

// static
bool Profiles::Handles(const std::string& method) {
  return method.starts_with("profile.") || method == "browsers.list";
}

void Profiles::Call(const std::string& method,
                    const base::DictValue& params,
                    ResultCallback callback) {
  Result result =
      base::unexpected(Error{"unsupported", "unknown method " + method});
  if (method == "profile.list") {
    result = base::Value(ProfileList());
  } else if (method == "profile.create") {
    ProfileCreate(params.Clone(), std::move(callback));
    return;
  } else if (method == "profile.rename") {
    result = ProfileRename(params);
  } else if (method == "profile.set_proxy") {
    result = ProfileSetProxy(params);
  } else if (method == "profile.close") {
    result = ProfileClose(params);
  } else if (method == "profile.delete") {
    result = ProfileDelete(params);
  } else if (method == "profile.import") {
    ProfileImport(params, std::move(callback));
    return;
  } else if (method == "profile.reimport") {
    ProfileReimport(params, std::move(callback));
    return;
  } else if (method == "browsers.list") {
    base::ThreadPool::PostTaskAndReplyWithResult(
        FROM_HERE, {base::MayBlock(), base::TaskPriority::USER_VISIBLE},
        base::BindOnce([] { return BrowsersJson(FindBrowsers()); }),
        base::BindOnce(
            [](ResultCallback callback, base::Value list) {
              std::move(callback).Run(std::move(list));
            },
            std::move(callback)));
    return;
  }
  std::move(callback).Run(std::move(result));
}

base::ListValue Profiles::ProfileList() const {
  base::ListValue list;
  for (const auto& id : profile_order_) {
    list.Append(ProfileJson(*profiles_.at(id)));
  }
  return list;
}

void Profiles::ProfileCreate(base::DictValue params, ResultCallback callback) {
  if (const base::DictValue* from = params.FindDict("from")) {
    // Another browser's profile: its copy, made now if there's none yet.
    if (params.FindBool("temporary").value_or(false) ||
        params.Find("proxy") || params.Find("install")) {
      std::move(callback).Run(base::unexpected(
          BadRequest("a browser profile's copy is saved, with the browser's "
                     "own install and no proxy")));
      return;
    }
    base::DictValue browser_profile = from->Clone();
    if (const std::string* name = params.FindString("name")) {
      browser_profile.Set("name", *name);
    }
    ProfileFromBrowser(
        browser_profile,
        base::BindOnce(
            [](base::WeakPtr<Profiles> self, ResultCallback callback,
               base::expected<std::string, Error> id) {
              if (!self) {
                return;
              }
              if (!id.has_value()) {
                std::move(callback).Run(base::unexpected(id.error()));
                return;
              }
              std::move(callback).Run(
                  base::Value(self->ProfileJson(*self->Find(*id))));
            },
            weak_factory_.GetWeakPtr(), std::move(callback)));
    return;
  }
  Prepare(std::move(params),
          base::BindOnce(&Profiles::MakeProfile, weak_factory_.GetWeakPtr(),
                         std::move(callback)));
}

void Profiles::Prepare(
    base::DictValue params,
    base::OnceCallback<void(base::expected<NewParams, Error>)> done) {
  NewParams made;
  made.temporary = params.FindBool("temporary").value_or(false);
  if (const base::Value* name = params.Find("name");
      name && !name->is_none()) {
    if (!name->is_string() || name->GetString().empty()) {
      std::move(done).Run(base::unexpected(BadRequest("name: a text")));
      return;
    }
    made.name = name->GetString();
  }
  const std::string* proxy = params.FindString("proxy");
  if (proxy && !proxy->empty()) {
    std::optional<ProxyUrl> url = ProxyUrl::Parse(*proxy);
    if (!url) {
      std::move(done).Run(base::unexpected(
          BadRequest("proxy: socks5://user:pass@host:port or "
                     "http://user:pass@host:port")));
      return;
    }
    made.proxy = url->ToUrl(/*with_password=*/true);
  }
  // A new Chrome install: what's given, the rest generated.
  const base::DictValue* given = params.FindDict("install");
  std::string error;
  std::optional<base::DictValue> install = NewInstall(app_, given, &error);
  if (!install) {
    std::move(done).Run(base::unexpected(BadRequest(error)));
    return;
  }
  made.install = NormalizedInstall(&*install);
  if (!made.proxy) {
    std::move(done).Run(std::move(made));
    return;
  }
  // A {session} proxy: first an exit whose device runs this machine's OS,
  // tried through a probe (a temporary profile of its own: each try is a
  // fetch with its own proxy).
  if (proxy->find(kSessionToken) != std::string::npos &&
      !params.FindBool("screened").value_or(false)) {
    airframe_string_t open_error = {};
    auto probe = std::make_unique<Probe>();
    airframe_profile_config_t config = {};
    probe->handle = airframe_profile_open(app_, &config, &open_error);
    if (!probe->handle) {
      std::move(done).Run(base::unexpected(
          LibError(open_error, "couldn't open a profile to try exits")));
      return;
    }
    const std::string proxy_template = *proxy;
    airframe_profile_t* handle = probe->handle;
    ScreenExits(handle, proxy_template, kExitAttempts,
                base::BindOnce(&Profiles::OnScreened,
                               weak_factory_.GetWeakPtr(), std::move(params),
                               std::move(probe), std::move(done)));
    return;
  }
  // Given a time zone and a language, the install doesn't follow the exit:
  // no need to know where it is.
  if (given && given->Find("timezone") && given->Find("locale")) {
    std::move(done).Run(std::move(made));
    return;
  }
  // Where the exit is, through a probe: a temporary profile of its own,
  // so the real one opens with the install that follows from it.
  airframe_profile_config_t config = {};
  config.proxy = made.proxy->c_str();
  airframe_string_t open_error = {};
  auto probe = std::make_unique<Probe>();
  probe->handle = airframe_profile_open(app_, &config, &open_error);
  if (!probe->handle) {
    std::move(done).Run(base::unexpected(
        LibError(open_error, "couldn't open a profile with that proxy")));
    return;
  }
  airframe_profile_t* handle = probe->handle;
  LocateExit(handle,
             base::BindOnce(&Profiles::OnLocated, weak_factory_.GetWeakPtr(),
                            std::move(params), std::move(made),
                            std::move(probe), std::move(done)));
}

void Profiles::OnScreened(
    base::DictValue params,
    std::unique_ptr<Probe> probe,
    base::OnceCallback<void(base::expected<NewParams, Error>)> done,
    std::optional<std::string> exit) {
  // Fetches still trying exits end with it.
  CloseProfileHandle(probe->handle, /*erase=*/true, base::OnceClosure());
  const std::string proxy_template = *params.FindString("proxy");
  params.Set("proxy", exit ? *exit : FillSessionToken(proxy_template));
  params.Set("proxy_template", proxy_template);
  params.Set("screened", true);
  Prepare(std::move(params), std::move(done));
}

void Profiles::OnLocated(
    base::DictValue params,
    NewParams made,
    std::unique_ptr<Probe> probe,
    base::OnceCallback<void(base::expected<NewParams, Error>)> done,
    std::optional<base::DictValue> exit) {
  CloseProfileHandle(probe->handle, /*erase=*/true, base::OnceClosure());
  if (!exit) {
    if (!made.temporary) {
      // A saved profile is made anyway, with this machine's time zone and
      // language (MakeProfile warns).
      made.located = false;
      std::move(done).Run(std::move(made));
      return;
    }
    const int retries = params.FindInt("screen_retries").value_or(0);
    const std::string* proxy_template = params.FindString("proxy_template");
    if (params.FindBool("screened").value_or(false) && proxy_template &&
        retries < 2) {
      // The screened exit went away (residential devices come and go):
      // screen again.
      params.Set("proxy", *proxy_template);
      params.Set("screened", false);
      params.Set("screen_retries", retries + 1);
      Prepare(std::move(params), std::move(done));
      return;
    }
    std::move(done).Run(base::unexpected(Error{
        "proxy",
        "couldn't locate the proxy's exit (is the proxy working?); "
        "give install.timezone and install.locale to skip this"}));
    return;
  }
  // A person whose traffic leaves there: their clock and their Chrome's
  // language are that place's, and so is their OS's region format.
  const base::DictValue* given = params.FindDict("install");
  const std::string* country = exit->FindString("country");
  const std::string* timezone = exit->FindString("timezone");
  const std::string where = country ? *country : std::string();
  if (!given || !given->Find("timezone")) {
    made.install.Set("timezone", timezone ? *timezone : std::string());
  }
  if (!given || !given->Find("locale")) {
    made.install.Set("locale", TakeString(airframe_chrome_locale_for_country(
                                   app_, where.c_str())));
    made.install.Set("languages", "");
  }
  if (!given || !given->Find("region")) {
    std::string locale = *made.install.FindString("locale");
    if (locale.empty()) {
      locale = "en-US";
    }
    made.install.Set("region", TakeString(airframe_region_for(
                                   app_, locale.c_str(), where.c_str())));
  }
  made.exit = base::Value(std::move(*exit));
  std::move(done).Run(std::move(made));
}

void Profiles::MakeProfile(ResultCallback callback,
                           base::expected<NewParams, Error> made) {
  if (!made.has_value()) {
    std::move(callback).Run(base::unexpected(std::move(made.error())));
    return;
  }
  auto profile = std::make_unique<Profile>();
  profile->id = NewId("p_");
  profile->temporary = made->temporary;
  if (!profile->temporary) {
    profile->dir = NextProfileDir();
  }
  if (!made->name.empty()) {
    profile->name = made->name;
  } else {
    // As Chrome names its folders: "Profile 3".
    profile->name = profile->temporary ? "Temporary" : profile->dir;
  }
  profile->install = std::move(made->install);
  profile->proxy = made->proxy;
  profile->exit = std::move(made->exit);
  const std::string id = profile->id;
  const bool temporary = profile->temporary;
  if (!temporary) {
    // A temporary profile's password stays in memory, with it.
    StoreProxy(id, profile->proxy, /*had=*/false);
  }
  base::DictValue json = ProfileJson(*profile);
  profiles_.emplace(id, std::move(profile));
  profile_order_.push_back(id);
  if (!temporary) {
    SaveProfiles();
  }
  Emit(base::DictValue()
           .Set("type", "profile.created")
           .Set("profile", json.Clone()));
  if (!made->located) {
    json.Set("warning",
             "couldn't locate the proxy's exit: the install keeps this "
             "machine's time zone and language");
  }
  std::move(callback).Run(base::Value(std::move(json)));
}

Result Profiles::ProfileRename(const base::DictValue& params) {
  const std::string* id = params.FindString("id");
  const std::string* name = params.FindString("name");
  Profile* profile = id ? Find(*id) : nullptr;
  if (!profile) {
    return base::unexpected(NotFound("profile"));
  }
  if (!name || name->empty()) {
    return base::unexpected(BadRequest("name is required"));
  }
  profile->name = *name;
  if (!profile->temporary) {
    SaveProfiles();
  }
  EmitUpdated(*profile);
  return base::Value(ProfileJson(*profile));
}

Result Profiles::ProfileSetProxy(const base::DictValue& params) {
  const std::string* id = params.FindString("id");
  Profile* profile = id ? Find(*id) : nullptr;
  if (!profile) {
    return base::unexpected(NotFound("profile"));
  }
  std::optional<std::string> proxy;
  if (const std::string* url = params.FindString("proxy");
      url && !url->empty()) {
    std::optional<ProxyUrl> parsed = ProxyUrl::Parse(*url);
    if (!parsed) {
      return base::unexpected(BadRequest("invalid proxy"));
    }
    proxy = parsed->ToUrl(/*with_password=*/true);
  }
  if (!profile->temporary) {
    StoreProxy(profile->id, proxy,
               HasPassword(profile->proxy) || profile->proxy_unread);
  }
  profile->proxy = proxy;
  profile->proxy_unread = false;
  if (profile->handle) {
    airframe_profile_set_proxy(profile->handle,
                             proxy ? proxy->c_str() : nullptr);
  }
  if (!profile->temporary) {
    SaveProfiles();
  }
  EmitUpdated(*profile);
  return base::Value(ProfileJson(*profile));
}

Result Profiles::ProfileClose(const base::DictValue& params) {
  const std::string* id = params.FindString("id");
  Profile* profile = id ? Find(*id) : nullptr;
  if (!profile) {
    return base::unexpected(NotFound("profile"));
  }
  if (profile->temporary) {
    // Erased with its tabs.
    Delete(*id);
  } else if (profile->handle) {
    tabs_->CloseProfileTabs(profile->handle);
  }
  return base::Value(base::DictValue());
}

Result Profiles::ProfileDelete(const base::DictValue& params) {
  const std::string* id = params.FindString("id");
  Profile* profile = id ? Find(*id) : nullptr;
  if (!profile) {
    return base::unexpected(NotFound("profile"));
  }
  if (!profile->temporary &&
      std::ranges::count_if(profiles_, [](const auto& entry) {
        return !entry.second->temporary;
      }) == 1) {
    return base::unexpected(
        BadRequest("the last saved profile can't be deleted"));
  }
  Delete(*id);
  return base::Value(base::DictValue());
}

void Profiles::Delete(const std::string& id) {
  Profile* profile = Find(id);
  if (!profile || profile->going) {
    return;
  }
  profile->going = true;
  const std::string profile_id = id;
  if (profile->handle) {
    tabs_->CloseProfileTabs(profile->handle);
  }
  if (!profile->temporary) {
    StoreProxy(profile_id, std::nullopt,
               HasPassword(profile->proxy) || profile->proxy_unread);
  }
  if (profile->temporary) {
    // The lib erases its folder.
    if (profile->handle) {
      CloseProfileHandle(profile->handle, /*erase=*/true,
                         base::OnceClosure());
    }
  } else {
    // Its folder stays taken until it's erased.
    const std::string dir = profile->dir;
    busy_dirs_.insert(dir);
    EraseFolder(profile->handle, dir,
                base::BindOnce(
                    [](base::WeakPtr<Profiles> self, std::string dir) {
                      if (self) {
                        self->busy_dirs_.erase(dir);
                      }
                    },
                    weak_factory_.GetWeakPtr(), dir));
  }
  const bool temporary = profile->temporary;
  profiles_.erase(profile_id);
  std::erase(profile_order_, profile_id);
  if (!temporary) {
    SaveProfiles();
  }
  Emit(base::DictValue().Set("type", "profile.deleted").Set("id", profile_id));
  if (on_profile_gone_) {
    on_profile_gone_.Run(profile_id);
  }
}

// ---- Import -----------------------------------------------------------------

void Profiles::ProfileImport(const base::DictValue& params,
                             ResultCallback callback) {
  const std::string* browser = params.FindString("browser");
  const std::string* browser_profile = params.FindString("profile");
  const KnownBrowser* known = browser ? FindKnownBrowser(*browser) : nullptr;
  const std::optional<std::string> browser_name =
      known ? std::optional<std::string>(known->name) : std::nullopt;
  if (browser && !known) {
    std::move(callback).Run(base::unexpected(
        BadRequest("no browser \"" + *browser + "\" here (browsers.list)")));
    return;
  }
  if (!browser_name || !browser_profile || browser_profile->empty()) {
    std::move(callback).Run(base::unexpected(
        BadRequest("browser (browsers.list id) and profile (its dir)")));
    return;
  }
  std::string name;
  if (const std::string* given = params.FindString("name");
      given && !given->empty()) {
    name = *given;
  } else {
    name = *browser_name + " " + *browser_profile;
  }
  const std::string id = NewId("p_");
  const std::string dir = NextProfileDir();
  busy_dirs_.insert(dir);  // while it copies
  ImportInto(id, name, dir, *browser, *browser_profile, std::move(callback));
}

void Profiles::ProfileReimport(const base::DictValue& params,
                               ResultCallback callback) {
  const std::string* id = params.FindString("id");
  Profile* profile = id ? Find(*id) : nullptr;
  if (!profile) {
    std::move(callback).Run(base::unexpected(NotFound("profile")));
    return;
  }
  const base::DictValue* from = profile->imported_from.GetIfDict();
  const std::string* browser = from ? from->FindString("browser") : nullptr;
  const std::string* browser_profile =
      from ? from->FindString("profile") : nullptr;
  if (!browser || !browser_profile) {
    std::move(callback).Run(base::unexpected(
        BadRequest("this profile wasn't imported from a browser")));
    return;
  }
  if (!profile->tab_ids.empty()) {
    std::move(callback).Run(base::unexpected(
        Error{"busy", "close its tabs first (profile.close)"}));
    return;
  }
  const std::string profile_id = *id;
  const std::string name = profile->name;
  const std::string dir = profile->dir;
  const std::string from_browser = *browser;
  const std::string from_profile = *browser_profile;
  airframe_profile_t* handle = profile->handle;
  profiles_.erase(profile_id);
  std::erase(profile_order_, profile_id);
  SaveProfiles();
  // Fresh from the browser: the old copy goes first.
  busy_dirs_.insert(dir);
  EraseFolder(handle, dir,
              base::BindOnce(&Profiles::ImportInto, weak_factory_.GetWeakPtr(),
                             profile_id, name, dir, from_browser, from_profile,
                             std::move(callback)));
}

void Profiles::ProfileFromBrowser(const base::DictValue& browser_profile,
                                  IdCallback done) {
  const std::string* browser = browser_profile.FindString("browser");
  const std::string* dir = browser_profile.FindString("profile");
  if (browser && !FindKnownBrowser(*browser)) {
    std::move(done).Run(base::unexpected(
        BadRequest("no browser \"" + *browser + "\" here (browsers.list)")));
    return;
  }
  if (!browser || !dir || dir->empty()) {
    std::move(done).Run(base::unexpected(BadRequest(
        "a browser profile: {\"browser\" (browsers.list id), \"profile\" "
        "(its dir)}")));
    return;
  }
  for (const auto& id : profile_order_) {
    const base::DictValue* from = profiles_.at(id)->imported_from.GetIfDict();
    const std::string* from_browser =
        from ? from->FindString("browser") : nullptr;
    const std::string* from_profile =
        from ? from->FindString("profile") : nullptr;
    if (from_browser && from_profile && *from_browser == *browser &&
        *from_profile == *dir) {
      std::move(done).Run(id);
      return;
    }
  }
  // Not copied yet: copy it once, however many ask meanwhile.
  const std::string key = *browser + "/" + *dir;
  std::vector<IdCallback>& waiting = importing_[key];
  waiting.push_back(std::move(done));
  if (waiting.size() > 1) {
    return;
  }
  const std::string* name = browser_profile.FindString("name");
  const std::string id = NewId("p_");
  const std::string folder = NextProfileDir();
  busy_dirs_.insert(folder);  // while it copies
  ImportInto(
      id, name ? *name : std::string(), folder, *browser, *dir,
      base::BindOnce(
          [](base::WeakPtr<Profiles> self, std::string key, std::string id,
             Result result) {
            if (!self) {
              return;
            }
            std::vector<IdCallback> waiting =
                std::move(self->importing_[key]);
            self->importing_.erase(key);
            for (IdCallback& done : waiting) {
              if (result.has_value()) {
                std::move(done).Run(id);
              } else {
                std::move(done).Run(base::unexpected(result.error()));
              }
            }
          },
          weak_factory_.GetWeakPtr(), key, id));
}

void Profiles::ImportInto(std::string id,
                          std::string name,
                          std::string dir,
                          std::string browser,
                          std::string browser_profile,
                          ResultCallback callback) {
  const base::FilePath path = ChromeDir().Append(dir);
  base::ThreadPool::PostTaskAndReplyWithResult(
      FROM_HERE, {base::MayBlock(), base::TaskPriority::USER_VISIBLE},
      base::BindOnce(&ImportBrowserProfile, browser, browser_profile, path,
                     safe_storage_password_),
      base::BindOnce(
          [](base::WeakPtr<Profiles> self, std::string id, std::string name,
             std::string dir, base::FilePath path, std::string browser,
             std::string browser_profile, ResultCallback callback,
             base::expected<ImportResult, std::string> result) {
            if (!self) {
              return;
            }
            if (!result.has_value()) {
              // What it copied goes; the folder is free once it has.
              base::ThreadPool::PostTaskAndReply(
                  FROM_HERE, {base::MayBlock()},
                  base::BindOnce(
                      base::IgnoreResult(&base::DeletePathRecursively), path),
                  base::BindOnce(
                      [](base::WeakPtr<Profiles> self, std::string dir) {
                        if (self) {
                          self->busy_dirs_.erase(dir);
                        }
                      },
                      self, dir));
              std::move(callback).Run(
                  base::unexpected(Error{"import", result.error()}));
              return;
            }
            self->busy_dirs_.erase(dir);
            const KnownBrowser* known = FindKnownBrowser(browser);
            const std::string browser_name = known ? known->name : browser;
            auto profile = std::make_unique<Profile>();
            profile->id = id;
            if (!name.empty()) {
              profile->name = name;
            } else {
              // As the person knows it: "Dia – Work".
              profile->name =
                  browser_name + " – " +
                  (result->profile_name.empty() ? browser_profile
                                                : result->profile_name);
            }
            profile->dir = dir;
            const base::DictValue install = ImportedInstall(*result);
            profile->install = NormalizedInstall(&install);
            profile->imported_from = base::Value(
                base::DictValue()
                    .Set("browser", browser)
                    .Set("browser_name", browser_name)
                    .Set("profile", browser_profile)
                    .Set("cookies", result->cookies)
                    .Set("browser_was_running", result->browser_was_running)
                    .Set("stores_skipped", result->stores_skipped)
                    .Set("at",
                         base::Time::Now().InMillisecondsFSinceUnixEpoch()));
            base::DictValue json = self->ProfileJson(*profile);
            self->profiles_.emplace(id, std::move(profile));
            self->profile_order_.push_back(id);
            self->SaveProfiles();
            self->Emit(base::DictValue()
                           .Set("type", "profile.created")
                           .Set("profile", json.Clone()));
            std::move(callback).Run(base::Value(std::move(json)));
          },
          weak_factory_.GetWeakPtr(), id, name, dir, path, browser,
          browser_profile, std::move(callback)));
}

// ---- Profiles through the lib ------------------------------------------

airframe_profile_t* Profiles::OpenProfile(Profile& profile, std::string* error) {
  if (profile.handle) {
    return profile.handle;
  }
  const std::string install =
      base::WriteJson(profile.install).value_or("{}");
  airframe_profile_config_t config = {};
  // A temporary profile: a folder the lib makes, erased when it closes
  // (or at the next start).
  const std::string path =
      profile.temporary ? std::string()
                        : ChromeDir().Append(profile.dir).value();
  config.path = profile.temporary ? nullptr : path.c_str();
  config.install = install.c_str();
  config.proxy = profile.proxy ? profile.proxy->c_str() : nullptr;
  airframe_string_t open_error = {};
  profile.handle = airframe_profile_open(app_, &config, &open_error);
  if (!profile.handle) {
    *error = LibError(open_error, "couldn't open the profile").message;
    LOG(ERROR) << "profile " << profile.id << ": " << *error;
  }
  return profile.handle;
}

void Profiles::EraseFolder(airframe_profile_t* handle,
                           const std::string& dir,
                           base::OnceClosure done) {
  const base::FilePath path = ChromeDir().Append(dir);
  if (!handle && base::PathExists(path)) {
    // The lib erases a profile's folder and its cache: open it to.
    const std::string path_string = path.value();
    airframe_profile_config_t config = {};
    config.path = path_string.c_str();
    airframe_string_t open_error = {};
    handle = airframe_profile_open(app_, &config, &open_error);
    if (!handle) {
      LOG(ERROR) << "erasing " << dir << ": "
                 << LibError(open_error, "couldn't open it").message;
      base::ThreadPool::PostTaskAndReply(
          FROM_HERE, {base::MayBlock()},
          base::BindOnce(base::IgnoreResult(&base::DeletePathRecursively),
                         path),
          std::move(done));
      return;
    }
  }
  if (!handle) {
    std::move(done).Run();  // never opened: nothing on disk
    return;
  }
  CloseProfileHandle(handle, /*erase=*/true, std::move(done));
}

void Profiles::CloseProfileHandle(airframe_profile_t* handle,
                                  bool erase,
                                  base::OnceClosure done) {
  // Its tabs close first, so they're gone from their profile at once (the
  // lib would close them too, with tab.closed "profile", later).
  tabs_->CloseProfileTabs(handle);
  closing_[handle] = std::move(done);
  erase ? airframe_profile_delete(handle) : airframe_profile_close(handle);
}

void Profiles::OnLibEvent(airframe_profile_t* profile,
                          const base::DictValue& event) {
  const std::string* type = event.FindString("type");
  if (!profile || !type || *type != "profile.closed") {
    return;
  }
  auto it = closing_.find(profile);
  if (it == closing_.end()) {
    return;
  }
  base::OnceClosure done = std::move(it->second);
  closing_.erase(it);
  if (done) {
    std::move(done).Run();
  }
}

// ---- For the tabs (tabs.h) ----------------------------------------------

void Profiles::Resolve(
    const base::Value* profile,
    base::OnceCallback<void(base::expected<std::string, Error>, bool made)>
        done) {
  if (profile && profile->is_string()) {
    if (!Has(profile->GetString())) {
      std::move(done).Run(
          base::unexpected(NotFound("profile " + profile->GetString())),
          false);
      return;
    }
    std::move(done).Run(profile->GetString(), false);
    return;
  }
  const base::DictValue* dict = profile ? profile->GetIfDict() : nullptr;
  if (!dict) {
    std::move(done).Run(
        base::unexpected(BadRequest(
            "profile: a profile id, a browser profile {\"browser\", "
            "\"profile\"}, or {\"temporary\": true, \"proxy\"?, "
            "\"install\"?}")),
        false);
    return;
  }
  if (dict->FindBool("temporary").value_or(false)) {
    base::DictValue params = dict->Clone();
    Prepare(std::move(params),
            base::BindOnce(
                &Profiles::MakeProfile, weak_factory_.GetWeakPtr(),
                base::BindOnce(
                    [](base::OnceCallback<void(
                           base::expected<std::string, Error>, bool)> done,
                       Result result) {
                      if (!result.has_value()) {
                        std::move(done).Run(base::unexpected(result.error()),
                                            false);
                        return;
                      }
                      const std::string* id =
                          result->GetDict().FindString("id");
                      std::move(done).Run(*id, true);
                    },
                    std::move(done))));
    return;
  }
  // Another browser's profile: its copy, made now if there's none yet.
  ProfileFromBrowser(
      *dict, base::BindOnce(
                 [](base::OnceCallback<void(base::expected<std::string, Error>,
                                            bool)> done,
                    base::expected<std::string, Error> id) {
                   std::move(done).Run(std::move(id), false);
                 },
                 std::move(done)));
}

bool Profiles::Has(const std::string& id) const {
  const Profile* profile = Find(id);
  return profile && !profile->going;
}

std::vector<std::string> Profiles::Ids() const {
  return profile_order_;
}

airframe_profile_t* Profiles::ProfileForNewTab(const std::string& id,
                                             std::string* error) {
  Profile* profile = Find(id);
  if (!profile || profile->going) {
    *error = "profile not found";
    return nullptr;
  }
  return OpenProfile(*profile, error);
}

void Profiles::DropIfUnused(const std::string& id) {
  const Profile* profile = Find(id);
  if (profile && profile->temporary && profile->tab_ids.empty()) {
    Delete(id);
  }
}

std::string Profiles::NewId(std::string_view prefix) {
  // Ids are never reused: the counter is saved (soon).
  profiles_writer_.ScheduleWrite(&serializer_);
  return std::string(prefix) + base::NumberToString(next_id_++);
}

std::vector<std::string> Profiles::TabIds(const std::string& id) const {
  const Profile* profile = Find(id);
  return profile ? profile->tab_ids : std::vector<std::string>();
}

void Profiles::AddTab(const std::string& id, const std::string& tab_id) {
  if (Profile* profile = Find(id)) {
    profile->tab_ids.push_back(tab_id);
    EmitUpdated(*profile);
  }
}

void Profiles::RemoveTab(const std::string& id, const std::string& tab_id) {
  Profile* profile = Find(id);
  if (!profile) {
    return;
  }
  std::erase(profile->tab_ids, tab_id);
  if (profile->going) {
    return;
  }
  if (profile->temporary && profile->tab_ids.empty()) {
    Delete(id);  // its last tab closed
    return;
  }
  EmitUpdated(*profile);
}

void Profiles::MoveTab(const std::string& id,
                       const std::string& tab_id,
                       int index) {
  Profile* profile = Find(id);
  if (!profile) {
    return;
  }
  std::vector<std::string>& tabs = profile->tab_ids;
  auto it = std::ranges::find(tabs, tab_id);
  if (it == tabs.end()) {
    return;
  }
  tabs.erase(it);
  const int at = std::clamp(index, 0, static_cast<int>(tabs.size()));
  tabs.insert(tabs.begin() + at, tab_id);
  EmitUpdated(*profile);
}

std::string Profiles::IdOf(airframe_profile_t* handle) const {
  for (const auto& [id, profile] : profiles_) {
    if (handle && profile->handle == handle) {
      return id;
    }
  }
  return std::string();
}

// ---- Saving ---------------------------------------------------------------

base::FilePath Profiles::ChromeDir() const {
  // Chrome's is ~/Library/Application Support/Google/Chrome; this one has
  // the same shape (and length).
  return home_.Append("Chrome");
}

std::string Profiles::NextProfileDir() {
  // The lowest free name: a person's Chrome has "Default" and a few
  // "Profile N", not hundreds.
  std::set<std::string> used = busy_dirs_;
  for (const auto& [id, profile] : profiles_) {
    if (!profile->temporary) {
      used.insert(profile->dir);
    }
  }
  ++profiles_created_;
  if (!used.contains("Default")) {
    return "Default";
  }
  for (int n = 1;; ++n) {
    std::string dir = "Profile " + base::NumberToString(n);
    if (!used.contains(dir)) {
      return dir;
    }
  }
}

void Profiles::SeeId(const std::string& id) {
  const size_t underscore = id.find('_');
  int n = 0;
  if (underscore != std::string::npos &&
      base::StringToInt(std::string_view(id).substr(underscore + 1), &n)) {
    next_id_ = std::max(next_id_, n + 1);
  }
}

// Runs once, from runtime.ready: small reads on the loop's thread, as the
// Engine did before the loop started.
void Profiles::Load() {
  LoadProfiles();
  DropSessions();
}

void Profiles::LoadProfiles() {
  bool exists = false;
  std::optional<base::DictValue> saved =
      ReadJsonFile(home_.Append("profiles.json"), &exists);
  if (exists && !saved) {
    LOG(ERROR) << "profiles.json can't be read; its folders are kept";
  }
  struct Pending {
    std::string id;
    std::string name;
    std::string dir;
    raw_ptr<const base::DictValue> entry;
  };
  std::vector<Pending> pending;
  if (saved) {
    if (const base::ListValue* list = saved->FindList("profiles")) {
      for (const base::Value& item : *list) {
        const base::DictValue* d = item.GetIfDict();
        const std::string* id = d ? d->FindString("id") : nullptr;
        const std::string* name = d ? d->FindString("name") : nullptr;
        if (!id || !name ||
            std::ranges::any_of(pending,
                                [&](const Pending& p) { return p.id == *id; })) {
          continue;
        }
        const std::string* dir = d->FindString("dir");
        pending.push_back({*id, *name, dir ? *dir : std::string(), d});
      }
    }
    next_id_ = std::max(next_id_, saved->FindInt("next_id").value_or(1));
    profiles_created_ = saved->FindInt("profiles_created").value_or(0);
  }
  for (const Pending& p : pending) {
    if (!p.dir.empty()) {
      busy_dirs_.insert(p.dir);  // taken, while the others are placed
    }
  }
  std::set<std::string> kept;
  for (Pending& p : pending) {
    if (p.dir.empty()) {
      // Before Chrome-like folders: move <home>/Profiles/<id> in.
      p.dir = NextProfileDir();
      busy_dirs_.insert(p.dir);
      const base::FilePath old_path = home_.Append("Profiles").Append(p.id);
      base::CreateDirectory(ChromeDir());
      if (base::PathExists(old_path)) {
        base::Move(old_path, ChromeDir().Append(p.dir));
      }
    }
    kept.insert(p.dir);
    auto profile = std::make_unique<Profile>();
    profile->id = p.id;
    profile->name = p.name;
    profile->dir = p.dir;
    bool migrate = false;
    if (const base::DictValue* install = p.entry->FindDict("install")) {
      profile->install = NormalizedInstall(install);
      profile->proxy =
          LoadProxy(*p.entry, p.id, &profile->proxy_unread, &migrate);
      if (const base::DictValue* from = p.entry->FindDict("imported_from")) {
        profile->imported_from = base::Value(from->Clone());
      }
      if (const base::DictValue* exit = p.entry->FindDict("exit")) {
        profile->exit = base::Value(exit->Clone());
      }
    } else {
      // Saved by the Engine: what it kept in the folder's prefs, once.
      SavedInFolder in_folder = ReadFolderPrefs(ChromeDir().Append(p.dir));
      profile->install = std::move(in_folder.install);
      profile->proxy = std::move(in_folder.proxy);
      profile->imported_from = std::move(in_folder.imported_from);
      migrate = HasPassword(profile->proxy);
    }
    if (migrate) {
      // Its password leaves the file (SaveProfiles, below) for Secrets.
      StoreProxy(p.id, profile->proxy, /*had=*/false);
    }
    SeeId(p.id);
    profile_order_.push_back(p.id);
    profiles_.emplace(p.id, std::move(profile));
  }
  busy_dirs_.clear();
  if (profiles_.empty()) {
    auto profile = std::make_unique<Profile>();
    profile->id = kDefaultProfileId;
    profile->name = "Default";
    profile->dir = NextProfileDir();
    profile->install = NormalizedInstall(nullptr);
    kept.insert(profile->dir);
    profile_order_.push_back(profile->id);
    profiles_.emplace(profile->id, std::move(profile));
  }
  // Folders no saved profile has: temporary ones an older server left
  // there. Only when the list was read: never guess.
  if (saved) {
    base::FileEnumerator folders(ChromeDir(), /*recursive=*/false,
                                 base::FileEnumerator::DIRECTORIES);
    for (base::FilePath f = folders.Next(); !f.empty(); f = folders.Next()) {
      if (!kept.contains(f.BaseName().value())) {
        LOG(WARNING) << "removing a profile folder no profile has: "
                     << f.value();
        base::DeletePathRecursively(f);
      }
    }
  }
  base::DeleteFile(home_.Append("Profiles"));  // only if empty
  SaveProfiles();
}

void Profiles::DropSessions() {
  const base::FilePath path = home_.Append("sessions.json");
  bool exists = false;
  std::optional<base::DictValue> saved = ReadJsonFile(path, &exists);
  if (!exists) {
    return;
  }
  // Tabs belong to profiles now. A session linked to a profile leaves it
  // as it is; a temporary session's install and proxy go with it.
  if (saved) {
    next_id_ = std::max(next_id_, saved->FindInt("next_id").value_or(1));
    if (const base::ListValue* list = saved->FindList("sessions")) {
      for (const base::Value& item : *list) {
        const base::DictValue* d = item.GetIfDict();
        const std::string* id = d ? d->FindString("id") : nullptr;
        if (!id) {
          continue;
        }
        SeeId(*id);
        if (d->FindBool("proxy_password").value_or(false)) {
          secrets_.Delete(*id);
        }
      }
    }
  }
  LOG(WARNING) << "sessions are gone (tabs belong to profiles): removing "
               << path.value();
  // The id counter is in profiles.json first, then the file goes.
  SaveProfiles();
  file_runner_->PostTask(
      FROM_HERE,
      base::BindOnce(base::IgnoreResult(&base::DeleteFile), path));
}

std::optional<std::string> Profiles::LoadProxy(const base::DictValue& saved,
                                               const std::string& key,
                                               bool* unread,
                                               bool* migrate) {
  const std::string* proxy = saved.FindString("proxy");
  std::optional<ProxyUrl> url =
      proxy ? ProxyUrl::Parse(*proxy) : std::nullopt;
  if (!url) {
    return std::nullopt;
  }
  if (!url->password.empty()) {
    *migrate = true;  // written before passwords left the file
    return url->ToUrl(/*with_password=*/true);
  }
  if (!saved.FindBool("proxy_password").value_or(false)) {
    return *proxy;
  }
  std::optional<std::string> whole = secrets_.Get(key);
  std::optional<ProxyUrl> whole_url =
      whole ? ProxyUrl::Parse(*whole) : std::nullopt;
  if (!whole_url) {
    LOG(ERROR) << key << ": its proxy's password can't be read";
    *unread = true;
    return *proxy;
  }
  return whole_url->ToUrl(/*with_password=*/true);
}

// static
void Profiles::SaveProxy(base::DictValue& d,
                         const std::optional<std::string>& proxy,
                         bool unread) {
  d.Set("proxy", ProxyJson(proxy));
  d.Set("proxy_password", HasPassword(proxy) || unread);
}

void Profiles::StoreProxy(const std::string& key,
                          const std::optional<std::string>& proxy,
                          bool had) {
  if (HasPassword(proxy)) {
    secrets_.Set(key, *proxy);
  } else if (had) {
    secrets_.Delete(key);
  }
}

void Profiles::SaveProfiles() {
  profiles_writer_.WriteNow(ProfilesJson());
}

std::optional<std::string> Profiles::Serializer::SerializeData() {
  return profiles_->ProfilesJson();
}

std::string Profiles::ProfilesJson() {
  // Saved profiles only: temporary ones go when the server stops.
  base::ListValue list;
  for (const auto& id : profile_order_) {
    const Profile& p = *profiles_.at(id);
    if (p.temporary) {
      continue;
    }
    base::DictValue d;
    d.Set("id", p.id);
    d.Set("name", p.name);
    d.Set("dir", p.dir);
    d.Set("install", p.install.Clone());
    SaveProxy(d, p.proxy, p.proxy_unread);
    d.Set("imported_from", p.imported_from.Clone());
    d.Set("exit", p.exit.Clone());
    list.Append(std::move(d));
  }
  base::DictValue root;
  root.Set("profiles", std::move(list));
  root.Set("next_id", next_id_);
  root.Set("profiles_created", profiles_created_);
  return base::WriteJson(root).value_or("{}");
}

// ---- JSON, events ---------------------------------------------------------

base::DictValue Profiles::ProfileJson(const Profile& p) const {
  base::DictValue d;
  d.Set("id", p.id);
  d.Set("name", p.name);
  d.Set("temporary", p.temporary);
  d.Set("proxy", ProxyJson(p.proxy));
  d.Set("install", p.install.Clone());
  d.Set("imported_from", p.imported_from.Clone());
  d.Set("exit", p.exit.Clone());
  base::ListValue tab_ids;
  for (const auto& id : p.tab_ids) {
    tab_ids.Append(id);
  }
  d.Set("tab_ids", std::move(tab_ids));
  return d;
}

void Profiles::EmitUpdated(const Profile& profile) {
  Emit(base::DictValue()
           .Set("type", "profile.updated")
           .Set("profile", ProfileJson(profile)));
}

void Profiles::Emit(base::DictValue event) {
  emit_.Run(std::move(event));
}

Profiles::Profile* Profiles::Find(const std::string& id) {
  auto it = profiles_.find(id);
  return it == profiles_.end() ? nullptr : it->second.get();
}

const Profiles::Profile* Profiles::Find(const std::string& id) const {
  auto it = profiles_.find(id);
  return it == profiles_.end() ? nullptr : it->second.get();
}

}  // namespace airside::server
