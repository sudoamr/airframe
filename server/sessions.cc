#include "tewaza/server/sessions.h"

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
#include "tewaza/server/browser_import.h"
#include "tewaza/server/exits.h"
#include "tewaza/server/installs.h"
#include "tewaza/server/lib_json.h"
#include "tewaza/server/proxy_url.h"

namespace tewaza::server {

namespace {

constexpr char kDefaultProfileId[] = "p_default";
// Exits to try for one whose device runs this machine's OS: about 1 in 25
// of a residential pool are Apple devices (measured on Apify's), so this
// finds one almost always.
constexpr int kExitAttempts = 120;

double ToJsTime(base::Time t) {
  return t.InSecondsFSinceUnixEpoch();
}

base::Value OrNull(const std::string& s) {
  return s.empty() ? base::Value() : base::Value(s);
}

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
// file, "tewaza.*"): the install, the proxy and where it was imported from.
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
  const base::DictValue* tewaza = prefs ? prefs->FindDict("tewaza") : nullptr;
  if (!tewaza) {
    saved.install = NormalizedInstall(nullptr);
    return saved;
  }
  saved.install = NormalizedInstall(tewaza->FindDict("install"));
  if (const std::string* proxy = tewaza->FindString("proxy")) {
    if (std::optional<ProxyUrl> url = ProxyUrl::Parse(*proxy)) {
      saved.proxy = url->ToUrl(/*with_password=*/true);
    }
  }
  if (const base::DictValue* from = tewaza->FindDict("imported_from");
      from && !from->empty()) {
    saved.imported_from = base::Value(from->Clone());
  }
  return saved;
}

}  // namespace

struct Sessions::NewParams {
  std::string name;
  std::string profile_id;  // session.new: the profile it's linked to
  base::DictValue install;
  std::optional<std::string> proxy;
  base::Value exit;
  // False: it has a proxy whose exit couldn't be located.
  bool located = true;
};

struct Sessions::Probe {
  raw_ptr<tewaza_profile_t> handle;
};

Sessions::Sessions(tewaza_app_t* app,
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
      profiles_writer_(home.Append("profiles.json"), file_runner_),
      sessions_writer_(home.Append("sessions.json"),
                       file_runner_,
                       base::Seconds(2)) {
  Load();
}

Sessions::~Sessions() {
  WillQuit();
}

void Sessions::WillQuit() {
  if (sessions_writer_.HasPendingWrite()) {
    sessions_writer_.DoScheduledWrite();
  }
  if (profiles_writer_.HasPendingWrite()) {
    profiles_writer_.DoScheduledWrite();
  }
}

// ---- Methods ------------------------------------------------------------

// static
bool Sessions::Handles(const std::string& method) {
  return method.starts_with("session.") || method.starts_with("profile.") ||
         method == "browsers.list";
}

void Sessions::Call(const std::string& method,
                    const base::DictValue& params,
                    ResultCallback callback) {
  Result result =
      base::unexpected(Error{"unsupported", "unknown method " + method});
  if (method == "session.list") {
    result = base::Value(SessionList());
  } else if (method == "session.new") {
    SessionNew(params.Clone(), std::move(callback));
    return;
  } else if (method == "session.close") {
    result = SessionClose(params);
  } else if (method == "session.rename") {
    result = SessionRename(params);
  } else if (method == "session.link") {
    SessionLink(params.Clone(), std::move(callback));
    return;
  } else if (method == "profile.list") {
    result = base::Value(ProfileList());
  } else if (method == "profile.create") {
    ProfileCreate(params.Clone(), std::move(callback));
    return;
  } else if (method == "profile.set_proxy") {
    result = ProfileSetProxy(params);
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

base::ListValue Sessions::SessionList() const {
  base::ListValue list;
  for (const auto& id : session_order_) {
    list.Append(SessionJson(sessions_.at(id)));
  }
  return list;
}

base::ListValue Sessions::ProfileList() const {
  base::ListValue list;
  for (const auto& id : profile_order_) {
    list.Append(ProfileJson(*profiles_.at(id)));
  }
  return list;
}

void Sessions::SessionNew(base::DictValue params, ResultCallback callback) {
  if (const base::DictValue* browser_profile = params.FindDict("profile")) {
    // Another browser's profile: its copy, made now if no session used it
    // yet.
    const base::DictValue from = browser_profile->Clone();
    ProfileFromBrowser(
        from, base::BindOnce(
                  [](base::WeakPtr<Sessions> self, base::DictValue params,
                     ResultCallback callback,
                     base::expected<std::string, Error> id) {
                    if (!self) {
                      return;
                    }
                    if (!id.has_value()) {
                      std::move(callback).Run(base::unexpected(id.error()));
                      return;
                    }
                    params.Set("profile", *id);
                    self->SessionNew(std::move(params), std::move(callback));
                  },
                  weak_factory_.GetWeakPtr(), std::move(params),
                  std::move(callback)));
    return;
  }
  Prepare(std::move(params), /*for_session=*/true,
          base::BindOnce(&Sessions::MakeSession, weak_factory_.GetWeakPtr(),
                         std::move(callback)));
}

void Sessions::ProfileCreate(base::DictValue params, ResultCallback callback) {
  Prepare(std::move(params), /*for_session=*/false,
          base::BindOnce(&Sessions::MakeProfile, weak_factory_.GetWeakPtr(),
                         std::move(callback)));
}

void Sessions::Prepare(
    base::DictValue params,
    bool for_session,
    base::OnceCallback<void(base::expected<NewParams, Error>)> done) {
  NewParams made;
  const std::string* name = params.FindString("name");
  if (!name || name->empty()) {
    std::move(done).Run(base::unexpected(BadRequest("name is required")));
    return;
  }
  made.name = *name;
  if (for_session) {
    if (const std::string* profile = params.FindString("profile")) {
      if (!FindProfile(*profile)) {
        std::move(done).Run(base::unexpected(NotFound("profile " + *profile)));
        return;
      }
      made.profile_id = *profile;
    }
  }
  const std::string* proxy = params.FindString("proxy");
  if (proxy && !proxy->empty()) {
    if (!made.profile_id.empty()) {
      std::move(done).Run(base::unexpected(
          BadRequest("a saved profile has its own proxy (profile.set_proxy)")));
      return;
    }
    std::optional<ProxyUrl> url = ProxyUrl::Parse(*proxy);
    if (!url) {
      std::move(done).Run(base::unexpected(BadRequest(
          for_session ? "proxy: socks5://user:pass@host:port or "
                        "http://user:pass@host:port"
                      : "invalid proxy")));
      return;
    }
    made.proxy = url->ToUrl(/*with_password=*/true);
  }
  // A new Chrome install: what's given, the rest generated.
  const base::DictValue* given = params.FindDict("install");
  if (given && !made.profile_id.empty()) {
    std::move(done).Run(
        base::unexpected(BadRequest("a saved profile has its own install")));
    return;
  }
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
    tewaza_string_t open_error = {};
    auto probe = std::make_unique<Probe>();
    tewaza_profile_config_t config = {};
    probe->handle = tewaza_profile_open(app_, &config, &open_error);
    if (!probe->handle) {
      std::move(done).Run(base::unexpected(
          LibError(open_error, "couldn't open a profile to try exits")));
      return;
    }
    const std::string proxy_template = *proxy;
    tewaza_profile_t* handle = probe->handle;
    ScreenExits(handle, proxy_template, kExitAttempts,
                base::BindOnce(&Sessions::OnScreened,
                               weak_factory_.GetWeakPtr(), std::move(params),
                               for_session, std::move(probe), std::move(done)));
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
  tewaza_profile_config_t config = {};
  config.proxy = made.proxy->c_str();
  tewaza_string_t open_error = {};
  auto probe = std::make_unique<Probe>();
  probe->handle = tewaza_profile_open(app_, &config, &open_error);
  if (!probe->handle) {
    std::move(done).Run(base::unexpected(
        LibError(open_error, "couldn't open a profile with that proxy")));
    return;
  }
  tewaza_profile_t* handle = probe->handle;
  LocateExit(handle,
             base::BindOnce(&Sessions::OnLocated, weak_factory_.GetWeakPtr(),
                            std::move(params), for_session, std::move(made),
                            std::move(probe), std::move(done)));
}

void Sessions::OnScreened(
    base::DictValue params,
    bool for_session,
    std::unique_ptr<Probe> probe,
    base::OnceCallback<void(base::expected<NewParams, Error>)> done,
    std::optional<std::string> exit) {
  // Fetches still trying exits end with it.
  CloseProfileHandle(probe->handle, /*erase=*/true, base::OnceClosure());
  const std::string proxy_template = *params.FindString("proxy");
  params.Set("proxy", exit ? *exit : FillSessionToken(proxy_template));
  params.Set("proxy_template", proxy_template);
  params.Set("screened", true);
  Prepare(std::move(params), for_session, std::move(done));
}

void Sessions::OnLocated(
    base::DictValue params,
    bool for_session,
    NewParams made,
    std::unique_ptr<Probe> probe,
    base::OnceCallback<void(base::expected<NewParams, Error>)> done,
    std::optional<base::DictValue> exit) {
  CloseProfileHandle(probe->handle, /*erase=*/true, base::OnceClosure());
  if (!exit) {
    if (!for_session) {
      // The profile is made anyway, with this machine's time zone and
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
      Prepare(std::move(params), for_session, std::move(done));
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
    made.install.Set("locale", TakeString(tewaza_chrome_locale_for_country(
                                   app_, where.c_str())));
    made.install.Set("languages", "");
  }
  if (!given || !given->Find("region")) {
    std::string locale = *made.install.FindString("locale");
    if (locale.empty()) {
      locale = "en-US";
    }
    made.install.Set("region", TakeString(tewaza_region_for(
                                   app_, locale.c_str(), where.c_str())));
  }
  made.exit = base::Value(std::move(*exit));
  std::move(done).Run(std::move(made));
}

void Sessions::MakeSession(ResultCallback callback,
                           base::expected<NewParams, Error> made) {
  if (!made.has_value()) {
    std::move(callback).Run(base::unexpected(std::move(made.error())));
    return;
  }
  Session session;
  session.id = NewId("s_");
  session.name = made->name;
  session.profile_id = made->profile_id;
  session.install = std::move(made->install);
  session.proxy = made->proxy;
  session.exit = std::move(made->exit);
  session.created = session.last_active = base::Time::Now();
  const std::string id = session.id;
  StoreProxy(id, session.proxy, /*had=*/false);
  sessions_.emplace(id, std::move(session));
  session_order_.insert(session_order_.begin(), id);
  SaveSessions();
  base::DictValue json = SessionJson(sessions_.at(id));
  Emit(base::DictValue()
           .Set("type", "session.created")
           .Set("session", json.Clone()));
  std::move(callback).Run(base::Value(std::move(json)));
}

void Sessions::MakeProfile(ResultCallback callback,
                           base::expected<NewParams, Error> made) {
  if (!made.has_value()) {
    std::move(callback).Run(base::unexpected(std::move(made.error())));
    return;
  }
  auto profile = std::make_unique<Profile>();
  profile->id = NewId("p_");
  profile->name = made->name;
  profile->dir = NextProfileDir();
  profile->install = std::move(made->install);
  profile->proxy = made->proxy;
  profile->exit = std::move(made->exit);
  const std::string id = profile->id;
  StoreProxy(id, profile->proxy, /*had=*/false);
  base::DictValue json = ProfileJson(*profile);
  profiles_.emplace(id, std::move(profile));
  profile_order_.push_back(id);
  SaveProfiles();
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

Result Sessions::SessionClose(const base::DictValue& params) {
  const std::string* id = params.FindString("id");
  Session* session = id ? FindSession(*id) : nullptr;
  if (!session) {
    return base::unexpected(NotFound("session"));
  }
  const std::string session_id = *id;
  tabs_->CloseSessionTabs(session_id);
  CloseTemporary(sessions_.at(session_id));
  StoreProxy(session_id, std::nullopt,
             HasPassword(session->proxy) || session->proxy_unread);
  sessions_.erase(session_id);
  std::erase(session_order_, session_id);
  SaveSessions();
  Emit(base::DictValue().Set("type", "session.closed").Set("id", session_id));
  if (on_session_closed_) {
    on_session_closed_.Run(session_id);
  }
  return base::Value(base::DictValue());
}

Result Sessions::SessionRename(const base::DictValue& params) {
  const std::string* id = params.FindString("id");
  const std::string* name = params.FindString("name");
  Session* session = id ? FindSession(*id) : nullptr;
  if (!session) {
    return base::unexpected(NotFound("session"));
  }
  if (!name || name->empty()) {
    return base::unexpected(BadRequest("name is required"));
  }
  session->name = *name;
  Touch(*session);
  return base::Value(SessionJson(*session));
}

void Sessions::SessionLink(base::DictValue params, ResultCallback callback) {
  const std::string* id = params.FindString("id");
  Session* session = id ? FindSession(*id) : nullptr;
  if (!session) {
    std::move(callback).Run(base::unexpected(NotFound("session")));
    return;
  }
  if (const base::DictValue* browser_profile = params.FindDict("profile")) {
    // Another browser's profile: its copy, made now if no session used it
    // yet.
    const base::DictValue from = browser_profile->Clone();
    ProfileFromBrowser(
        from, base::BindOnce(
                  [](base::WeakPtr<Sessions> self, base::DictValue params,
                     ResultCallback callback,
                     base::expected<std::string, Error> profile_id) {
                    if (!self) {
                      return;
                    }
                    if (!profile_id.has_value()) {
                      std::move(callback).Run(
                          base::unexpected(profile_id.error()));
                      return;
                    }
                    params.Set("profile", *profile_id);
                    self->SessionLink(std::move(params), std::move(callback));
                  },
                  weak_factory_.GetWeakPtr(), std::move(params),
                  std::move(callback)));
    return;
  }
  const base::Value* profile = params.Find("profile");
  if (profile && profile->is_string()) {
    if (!FindProfile(profile->GetString())) {
      std::move(callback).Run(
          base::unexpected(NotFound("profile " + profile->GetString())));
      return;
    }
    session->profile_id = profile->GetString();
  } else {
    session->profile_id.clear();
  }
  // Tabs already open keep their profile; new tabs use the linked one.
  Touch(*session);
  std::move(callback).Run(base::Value(SessionJson(*session)));
}

Result Sessions::ProfileSetProxy(const base::DictValue& params) {
  const std::string* id = params.FindString("id");
  Profile* profile = id ? FindProfile(*id) : nullptr;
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
  StoreProxy(profile->id, proxy,
             HasPassword(profile->proxy) || profile->proxy_unread);
  profile->proxy = proxy;
  profile->proxy_unread = false;
  if (profile->handle) {
    tewaza_profile_set_proxy(profile->handle,
                             proxy ? proxy->c_str() : nullptr);
  }
  SaveProfiles();
  base::DictValue json = ProfileJson(*profile);
  Emit(base::DictValue()
           .Set("type", "profile.updated")
           .Set("profile", json.Clone()));
  return base::Value(std::move(json));
}

Result Sessions::ProfileDelete(const base::DictValue& params) {
  const std::string* id = params.FindString("id");
  Profile* profile = id ? FindProfile(*id) : nullptr;
  if (!profile) {
    return base::unexpected(NotFound("profile"));
  }
  if (profiles_.size() == 1) {
    return base::unexpected(BadRequest("the last profile can't be deleted"));
  }
  const std::string profile_id = *id;
  if (profile->handle) {
    tabs_->CloseProfileTabs(profile->handle);
  }
  StoreProxy(profile_id, std::nullopt,
             HasPassword(profile->proxy) || profile->proxy_unread);
  for (auto& [session_id, session] : sessions_) {
    if (session.profile_id == profile_id) {
      session.profile_id.clear();
      Touch(session);
    }
  }
  // Its folder stays taken until it's erased.
  const std::string dir = profile->dir;
  busy_dirs_.insert(dir);
  EraseFolder(profile->handle, dir,
              base::BindOnce(
                  [](base::WeakPtr<Sessions> self, std::string dir) {
                    if (self) {
                      self->busy_dirs_.erase(dir);
                    }
                  },
                  weak_factory_.GetWeakPtr(), dir));
  profiles_.erase(profile_id);
  std::erase(profile_order_, profile_id);
  SaveProfiles();
  Emit(base::DictValue().Set("type", "profile.deleted").Set("id", profile_id));
  return base::Value(base::DictValue());
}

// ---- Import -----------------------------------------------------------------

void Sessions::ProfileImport(const base::DictValue& params,
                             ResultCallback callback) {
  const std::string* browser = params.FindString("browser");
  const std::string* browser_profile = params.FindString("profile");
  const KnownBrowser* known = browser ? FindKnownBrowser(*browser) : nullptr;
  const std::optional<std::string> browser_name =
      known ? std::optional<std::string>(known->name) : std::nullopt;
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

void Sessions::ProfileReimport(const base::DictValue& params,
                               ResultCallback callback) {
  const std::string* id = params.FindString("id");
  Profile* profile = id ? FindProfile(*id) : nullptr;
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
  for (const auto& [session_id, session] : sessions_) {
    if (session.profile_id == *id) {
      std::move(callback).Run(base::unexpected(
          Error{"busy", "close its sessions first (" + session.name + ")"}));
      return;
    }
  }
  const std::string profile_id = *id;
  const std::string name = profile->name;
  const std::string dir = profile->dir;
  const std::string from_browser = *browser;
  const std::string from_profile = *browser_profile;
  tewaza_profile_t* handle = profile->handle;
  profiles_.erase(profile_id);
  std::erase(profile_order_, profile_id);
  SaveProfiles();
  // Fresh from the browser: the old copy goes first.
  busy_dirs_.insert(dir);
  EraseFolder(handle, dir,
              base::BindOnce(&Sessions::ImportInto, weak_factory_.GetWeakPtr(),
                             profile_id, name, dir, from_browser, from_profile,
                             std::move(callback)));
}

void Sessions::ProfileFromBrowser(const base::DictValue& browser_profile,
                                  ProfileIdCallback done) {
  const std::string* browser = browser_profile.FindString("browser");
  const std::string* dir = browser_profile.FindString("profile");
  if (!browser || !FindKnownBrowser(*browser) || !dir || dir->empty()) {
    std::move(done).Run(base::unexpected(BadRequest(
        "profile: a profile id, or a browser profile {\"browser\" "
        "(browsers.list id), \"profile\" (its dir)}")));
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
  // Not copied yet: copy it once, however many sessions ask meanwhile.
  const std::string key = *browser + "/" + *dir;
  std::vector<ProfileIdCallback>& waiting = importing_[key];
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
          [](base::WeakPtr<Sessions> self, std::string key, std::string id,
             Result result) {
            if (!self) {
              return;
            }
            std::vector<ProfileIdCallback> waiting =
                std::move(self->importing_[key]);
            self->importing_.erase(key);
            for (ProfileIdCallback& done : waiting) {
              if (result.has_value()) {
                std::move(done).Run(id);
              } else {
                std::move(done).Run(base::unexpected(result.error()));
              }
            }
          },
          weak_factory_.GetWeakPtr(), key, id));
}

void Sessions::ImportInto(std::string id,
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
          [](base::WeakPtr<Sessions> self, std::string id, std::string name,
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
                      [](base::WeakPtr<Sessions> self, std::string dir) {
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

tewaza_profile_t* Sessions::OpenProfile(Profile& profile, std::string* error) {
  if (profile.handle) {
    return profile.handle;
  }
  const std::string path = ChromeDir().Append(profile.dir).value();
  const std::string install =
      base::WriteJson(profile.install).value_or("{}");
  tewaza_profile_config_t config = {};
  config.path = path.c_str();
  config.install = install.c_str();
  config.proxy = profile.proxy ? profile.proxy->c_str() : nullptr;
  tewaza_string_t open_error = {};
  profile.handle = tewaza_profile_open(app_, &config, &open_error);
  if (!profile.handle) {
    *error = LibError(open_error, "couldn't open the profile").message;
    LOG(ERROR) << "profile " << profile.id << ": " << *error;
  }
  return profile.handle;
}

void Sessions::EraseFolder(tewaza_profile_t* handle,
                           const std::string& dir,
                           base::OnceClosure done) {
  const base::FilePath path = ChromeDir().Append(dir);
  if (!handle && base::PathExists(path)) {
    // The lib erases a profile's folder and its cache: open it to.
    const std::string path_string = path.value();
    tewaza_profile_config_t config = {};
    config.path = path_string.c_str();
    tewaza_string_t open_error = {};
    handle = tewaza_profile_open(app_, &config, &open_error);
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

void Sessions::CloseTemporary(Session& session) {
  if (!session.temporary) {
    return;
  }
  tewaza_profile_t* handle = session.temporary;
  session.temporary = nullptr;
  CloseProfileHandle(handle, /*erase=*/true, base::OnceClosure());
}

void Sessions::CloseProfileHandle(tewaza_profile_t* handle,
                                  bool erase,
                                  base::OnceClosure done) {
  // Its tabs close first, so they're gone from their sessions at once
  // (the lib would close them too, with tab.closed "profile", later).
  tabs_->CloseProfileTabs(handle);
  closing_[handle] = std::move(done);
  erase ? tewaza_profile_delete(handle) : tewaza_profile_close(handle);
}

void Sessions::OnLibEvent(tewaza_profile_t* profile,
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

bool Sessions::HasSession(const std::string& id) const {
  return sessions_.contains(id);
}

std::vector<std::string> Sessions::SessionIds() const {
  return session_order_;
}

tewaza_profile_t* Sessions::ProfileForNewTab(const std::string& session_id,
                                             std::string* error) {
  Session* session = FindSession(session_id);
  if (!session) {
    *error = "session not found";
    return nullptr;
  }
  if (!session->profile_id.empty()) {
    Profile* profile = FindProfile(session->profile_id);
    return profile ? OpenProfile(*profile, error) : nullptr;
  }
  if (!session->temporary) {
    // Its temporary profile: a folder the lib makes, erased with the
    // session (or at the next start).
    const std::string install =
        base::WriteJson(session->install).value_or("{}");
    tewaza_profile_config_t config = {};
    config.install = install.c_str();
    config.proxy = session->proxy ? session->proxy->c_str() : nullptr;
    tewaza_string_t open_error = {};
    session->temporary = tewaza_profile_open(app_, &config, &open_error);
    if (!session->temporary) {
      *error =
          LibError(open_error, "couldn't open a temporary profile").message;
      LOG(ERROR) << "session " << session_id << ": " << *error;
    }
  }
  return session->temporary;
}

std::string Sessions::NewId(std::string_view prefix) {
  return std::string(prefix) + base::NumberToString(next_id_++);
}

std::vector<std::string> Sessions::TabIds(const std::string& session_id) const {
  auto it = sessions_.find(session_id);
  return it == sessions_.end() ? std::vector<std::string>()
                               : it->second.tab_ids;
}

void Sessions::AddTab(const std::string& session_id,
                      const std::string& tab_id) {
  if (Session* session = FindSession(session_id)) {
    session->tab_ids.push_back(tab_id);
    Touch(*session);
  }
}

void Sessions::RemoveTab(const std::string& session_id,
                         const std::string& tab_id) {
  if (Session* session = FindSession(session_id)) {
    std::erase(session->tab_ids, tab_id);
    Touch(*session);
  }
}

std::string Sessions::SessionForProfile(tewaza_profile_t* profile) const {
  const Session* best = nullptr;
  for (const auto& [id, session] : sessions_) {
    if (session.temporary == profile) {
      return id;
    }
    auto it = profiles_.find(session.profile_id);
    if (it != profiles_.end() && it->second->handle == profile &&
        (!best || session.last_active > best->last_active)) {
      best = &session;
    }
  }
  return best ? best->id : std::string();
}

void Sessions::OnActive(const std::string& session_id) {
  if (Session* session = FindSession(session_id)) {
    session->last_active = base::Time::Now();
    SaveSessions();
  }
}

// ---- Saving ---------------------------------------------------------------

base::FilePath Sessions::ChromeDir() const {
  // Chrome's is ~/Library/Application Support/Google/Chrome; this one has
  // the same shape (and length).
  return home_.Append("Chrome");
}

std::string Sessions::NextProfileDir() {
  // The lowest free name: a person's Chrome has "Default" and a few
  // "Profile N", not hundreds.
  std::set<std::string> used = busy_dirs_;
  for (const auto& [id, profile] : profiles_) {
    used.insert(profile->dir);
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

void Sessions::SeeId(const std::string& id) {
  const size_t underscore = id.find('_');
  int n = 0;
  if (underscore != std::string::npos &&
      base::StringToInt(std::string_view(id).substr(underscore + 1), &n)) {
    next_id_ = std::max(next_id_, n + 1);
  }
}

// Runs once, from runtime.ready: small reads on the loop's thread, as the
// Engine did before the loop started.
void Sessions::Load() {
  LoadProfiles();
  LoadSessions();
}

void Sessions::LoadProfiles() {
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

void Sessions::LoadSessions() {
  bool exists = false;
  std::optional<base::DictValue> saved =
      ReadJsonFile(home_.Append("sessions.json"), &exists);
  if (exists && !saved) {
    LOG(ERROR) << "sessions.json can't be read; starting without sessions";
  }
  if (!saved) {
    return;
  }
  next_id_ = std::max(next_id_, saved->FindInt("next_id").value_or(1));
  const base::ListValue* list = saved->FindList("sessions");
  if (!list) {
    return;
  }
  bool migrated = false;
  for (const base::Value& item : *list) {
    const base::DictValue* d = item.GetIfDict();
    const std::string* id = d ? d->FindString("id") : nullptr;
    const std::string* name = d ? d->FindString("name") : nullptr;
    if (!id || !name || sessions_.contains(*id)) {
      continue;
    }
    Session session;
    session.id = *id;
    session.name = *name;
    // A deleted profile's sessions get temporary ones, as profile.delete
    // does.
    if (const std::string* profile = d->FindString("profile");
        profile && FindProfile(*profile)) {
      session.profile_id = *profile;
    }
    session.install = NormalizedInstall(d->FindDict("install"));
    bool migrate = false;
    session.proxy = LoadProxy(*d, session.id, &session.proxy_unread, &migrate);
    if (migrate) {
      // Its password leaves the file (SaveSessions, below) for Secrets.
      StoreProxy(session.id, session.proxy, /*had=*/false);
      migrated = true;
    }
    if (const base::DictValue* exit = d->FindDict("exit")) {
      session.exit = base::Value(exit->Clone());
    }
    const base::Time now = base::Time::Now();
    const std::optional<double> created = d->FindDouble("created");
    const std::optional<double> last_active = d->FindDouble("last_active");
    session.created =
        created ? base::Time::FromSecondsSinceUnixEpoch(*created) : now;
    session.last_active =
        last_active ? base::Time::FromSecondsSinceUnixEpoch(*last_active)
                    : session.created;
    SeeId(session.id);
    session_order_.push_back(session.id);
    sessions_.emplace(session.id, std::move(session));
  }
  if (migrated) {
    SaveSessions();
  }
}

std::optional<std::string> Sessions::LoadProxy(const base::DictValue& saved,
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
void Sessions::SaveProxy(base::DictValue& d,
                         const std::optional<std::string>& proxy,
                         bool unread) {
  d.Set("proxy", ProxyJson(proxy));
  d.Set("proxy_password", HasPassword(proxy) || unread);
}

void Sessions::StoreProxy(const std::string& key,
                          const std::optional<std::string>& proxy,
                          bool had) {
  if (HasPassword(proxy)) {
    secrets_.Set(key, *proxy);
  } else if (had) {
    secrets_.Delete(key);
  }
}

void Sessions::SaveProfiles() {
  base::ListValue list;
  for (const auto& id : profile_order_) {
    const Profile& p = *profiles_.at(id);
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
  profiles_writer_.WriteNow(base::WriteJson(root).value_or("{}"));
  // Ids are saved with the sessions too.
  SaveSessions();
}

void Sessions::SaveSessions() {
  sessions_writer_.ScheduleWrite(&sessions_serializer_);
}

std::optional<std::string> Sessions::SessionsSerializer::SerializeData() {
  return sessions_->SessionsJson();
}

std::optional<std::string> Sessions::SessionsJson() {
  base::ListValue list;
  for (const auto& id : session_order_) {
    const Session& s = sessions_.at(id);
    base::DictValue d;
    d.Set("id", s.id);
    d.Set("name", s.name);
    d.Set("profile", OrNull(s.profile_id));
    d.Set("install", s.install.Clone());
    SaveProxy(d, s.proxy, s.proxy_unread);
    d.Set("exit", s.exit.Clone());
    d.Set("created", ToJsTime(s.created));
    d.Set("last_active", ToJsTime(s.last_active));
    list.Append(std::move(d));
  }
  base::DictValue root;
  root.Set("sessions", std::move(list));
  root.Set("next_id", next_id_);
  return base::WriteJson(root);
}

// ---- JSON, events ---------------------------------------------------------

base::DictValue Sessions::SessionJson(const Session& s) const {
  const Profile* linked = nullptr;
  if (!s.profile_id.empty()) {
    linked = profiles_.at(s.profile_id).get();
  }
  base::DictValue d;
  d.Set("id", s.id);
  d.Set("name", s.name);
  d.Set("profile", OrNull(s.profile_id));
  d.Set("proxy", ProxyJson(linked ? linked->proxy : s.proxy));
  d.Set("exit", (linked ? linked->exit : s.exit).Clone());
  d.Set("install", (linked ? linked->install : s.install).Clone());
  base::ListValue tab_ids;
  for (const auto& id : s.tab_ids) {
    tab_ids.Append(id);
  }
  d.Set("tab_ids", std::move(tab_ids));
  d.Set("created", ToJsTime(s.created));
  d.Set("last_active", ToJsTime(s.last_active));
  return d;
}

base::DictValue Sessions::ProfileJson(const Profile& p) const {
  base::DictValue d;
  d.Set("id", p.id);
  d.Set("name", p.name);
  d.Set("temporary", false);
  d.Set("proxy", ProxyJson(p.proxy));
  d.Set("install", p.install.Clone());
  d.Set("imported_from", p.imported_from.Clone());
  d.Set("exit", p.exit.Clone());
  return d;
}

void Sessions::Touch(Session& session) {
  session.last_active = base::Time::Now();
  SaveSessions();
  Emit(base::DictValue()
           .Set("type", "session.updated")
           .Set("session", SessionJson(session)));
}

void Sessions::Emit(base::DictValue event) {
  emit_.Run(std::move(event));
}

Sessions::Session* Sessions::FindSession(const std::string& id) {
  auto it = sessions_.find(id);
  return it == sessions_.end() ? nullptr : &it->second;
}

Sessions::Profile* Sessions::FindProfile(const std::string& id) {
  auto it = profiles_.find(id);
  return it == profiles_.end() ? nullptr : it->second.get();
}

}  // namespace tewaza::server
