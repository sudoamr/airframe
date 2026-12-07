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
#include "tewaza/server/legacy_bridge.h"
#include "tewaza/server/proxy_url.h"

namespace tewaza::server {

namespace {

constexpr char kDefaultProfileId[] = "p_default";
// The token in a proxy URL that providers keep one exit per (docs/api.md,
// "Proxies").
constexpr char kSessionToken[] = "{session}";

Error BadRequest(std::string message) {
  return {"bad_request", std::move(message)};
}

Error NotFound(std::string what) {
  return {"not_found", std::move(what) + " not found"};
}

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

std::string TakeString(tewaza_string_t string) {
  std::string out = string.ptr ? std::string(string.ptr) : std::string();
  tewaza_string_free(string);
  return out;
}

// The message of a lib error ({"code", "message"}).
Error LibError(tewaza_string_t json, const std::string& fallback) {
  std::optional<base::DictValue> error =
      base::JSONReader::ReadDict(TakeString(json), base::JSON_PARSE_RFC);
  const std::string* code = error ? error->FindString("code") : nullptr;
  const std::string* message = error ? error->FindString("message") : nullptr;
  return {code ? *code : "failed", message ? *message : fallback};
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
                   LegacyBridge* bridge,
                   EmitCallback emit)
    : app_(app),
      home_(home),
      bridge_(bridge),
      emit_(std::move(emit)),
      profiles_writer_(home.Append("profiles.json"),
                       base::ThreadPool::CreateSequencedTaskRunner(
                           {base::MayBlock(),
                            base::TaskShutdownBehavior::BLOCK_SHUTDOWN})),
      sessions_writer_(home.Append("sessions.json"),
                       base::ThreadPool::CreateSequencedTaskRunner(
                           {base::MayBlock(),
                            base::TaskShutdownBehavior::BLOCK_SHUTDOWN}),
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
    result = SessionLink(params);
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
    bridge_->ListBrowsers(base::BindOnce(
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
  std::optional<base::DictValue> install = bridge_->NewInstall(given, &error);
  if (!install) {
    std::move(done).Run(base::unexpected(BadRequest(error)));
    return;
  }
  made.install = NormalizedInstall(&*install);
  if (!made.proxy) {
    std::move(done).Run(std::move(made));
    return;
  }
  // A {session} proxy: first an exit whose device runs this machine's OS.
  if (proxy->find(kSessionToken) != std::string::npos &&
      !params.FindBool("screened").value_or(false)) {
    const std::string proxy_template = *proxy;
    bridge_->ScreenExits(
        proxy_template,
        base::BindOnce(&Sessions::OnScreened, weak_factory_.GetWeakPtr(),
                       std::move(params), for_session, std::move(done)));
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
  bridge_->LocateExit(
      handle, base::BindOnce(&Sessions::OnLocated, weak_factory_.GetWeakPtr(),
                            std::move(params), for_session, std::move(made),
                            std::move(probe), std::move(done)));
}

void Sessions::OnScreened(
    base::DictValue params,
    bool for_session,
    base::OnceCallback<void(base::expected<NewParams, Error>)> done,
    std::optional<std::string> exit) {
  const std::string proxy_template = *params.FindString("proxy");
  params.Set("proxy",
             exit ? *exit : bridge_->FillSessionToken(proxy_template));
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
  bridge_->CloseSessionTabs(session_id);
  CloseTemporary(sessions_.at(session_id));
  sessions_.erase(session_id);
  std::erase(session_order_, session_id);
  SaveSessions();
  Emit(base::DictValue().Set("type", "session.closed").Set("id", session_id));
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

Result Sessions::SessionLink(const base::DictValue& params) {
  const std::string* id = params.FindString("id");
  Session* session = id ? FindSession(*id) : nullptr;
  if (!session) {
    return base::unexpected(NotFound("session"));
  }
  const base::Value* profile = params.Find("profile");
  if (profile && profile->is_string()) {
    if (!FindProfile(profile->GetString())) {
      return base::unexpected(NotFound("profile " + profile->GetString()));
    }
    session->profile_id = profile->GetString();
  } else {
    session->profile_id.clear();
  }
  // Tabs already open keep their profile; new tabs use the linked one.
  Touch(*session);
  return base::Value(SessionJson(*session));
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
  profile->proxy = proxy;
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
    bridge_->CloseProfileTabs(profile->handle);
  }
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

// ---- Import (TODO(split): the copy is still the lib's) -------------------

void Sessions::ProfileImport(const base::DictValue& params,
                             ResultCallback callback) {
  const std::string* browser = params.FindString("browser");
  const std::string* browser_profile = params.FindString("profile");
  const std::optional<std::string> browser_name =
      browser ? bridge_->BrowserName(*browser) : std::nullopt;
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

void Sessions::ImportInto(std::string id,
                          std::string name,
                          std::string dir,
                          std::string browser,
                          std::string browser_profile,
                          ResultCallback callback) {
  const base::FilePath path = ChromeDir().Append(dir);
  bridge_->ImportBrowserProfile(
      browser, browser_profile, path,
      base::BindOnce(
          [](base::WeakPtr<Sessions> self, std::string id, std::string name,
             std::string dir, base::FilePath path, ResultCallback callback,
             base::expected<base::DictValue, std::string> result) {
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
            auto profile = std::make_unique<Profile>();
            profile->id = id;
            profile->name = name;
            profile->dir = dir;
            profile->install = NormalizedInstall(result->FindDict("install"));
            if (base::Value* from = result->Find("imported_from")) {
              profile->imported_from = std::move(*from);
            }
            base::DictValue json = self->ProfileJson(*profile);
            self->profiles_.emplace(id, std::move(profile));
            self->profile_order_.push_back(id);
            self->SaveProfiles();
            self->Emit(base::DictValue()
                           .Set("type", "profile.created")
                           .Set("profile", json.Clone()));
            std::move(callback).Run(base::Value(std::move(json)));
          },
          weak_factory_.GetWeakPtr(), id, name, dir, path,
          std::move(callback)));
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
  // TODO(split): the Engine's tabs in it close first; the lib closes its
  // own (tab.closed "profile").
  bridge_->CloseProfileTabs(handle);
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

// ---- For the Engine's tabs (TODO(split)) --------------------------------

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

void Sessions::OnTabsChanged(const std::string& session_id) {
  if (Session* session = FindSession(session_id)) {
    Touch(*session);
  }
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
    if (const base::DictValue* install = p.entry->FindDict("install")) {
      profile->install = NormalizedInstall(install);
      if (const std::string* proxy = p.entry->FindString("proxy")) {
        profile->proxy = *proxy;
      }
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
    if (const std::string* proxy = d->FindString("proxy")) {
      session.proxy = *proxy;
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
    d.Set("proxy", p.proxy ? base::Value(*p.proxy) : base::Value());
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
    d.Set("proxy", s.proxy ? base::Value(*s.proxy) : base::Value());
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
  for (const auto& id : bridge_->TabIds(s.id)) {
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
