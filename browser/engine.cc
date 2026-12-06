#include "tewaza/browser/engine.h"

#include "tewaza/browser/exit_location.h"
#include "tewaza/browser/browser_import.h"
#include "tewaza/browser/exit_screen.h"
#include "base/barrier_closure.h"
#include "content/public/browser/storage_partition.h"
#include "base/memory/ref_counted.h"
#include "services/network/public/mojom/cookie_manager.mojom.h"
#include "base/rand_util.h"
#include "base/strings/string_number_conversions.h"
#include "base/strings/string_util.h"
#include "base/strings/string_split.h"

#include <set>

#include "base/files/file_enumerator.h"

#include "tewaza/browser/dialogs.h"

#include "build/build_config.h"
#if BUILDFLAG(IS_MAC)
#include <libproc.h>
#endif
#include <sys/resource.h>
#include <unistd.h>

#include <algorithm>
#include <tuple>

#include "base/base64.h"
#include "base/files/file_util.h"
#include "base/json/json_reader.h"
#include "base/json/json_writer.h"
#include "base/strings/string_number_conversions.h"
#include "base/strings/utf_string_conversions.h"
#include "base/task/sequenced_task_runner.h"
#include "base/task/thread_pool.h"
#include "base/files/important_file_writer.h"
#include "content/public/browser/browser_child_process_host.h"
#include "content/public/browser/browser_child_process_host_iterator.h"
#include "content/public/browser/child_process_data.h"
#include "content/public/browser/navigation_controller.h"
#include "content/public/browser/page_navigator.h"
#include "content/public/browser/render_process_host.h"
#include "content/public/browser/web_contents.h"
#include "content/public/common/process_type.h"
#include "tewaza/browser/input/driver.h"
#include "tewaza/browser/profile.h"
#include "tewaza/common/version.h"
#include "url/gurl.h"
#include "url/url_constants.h"

namespace tewaza {

namespace {

constexpr char kDefaultProfileId[] = "p_default";

Engine::Error BadRequest(std::string message) {
  return {"bad_request", std::move(message)};
}

Engine::Error NotFound(std::string what) {
  return {"not_found", std::move(what) + " not found"};
}

// "example.com" -> "https://example.com/"; anything with a scheme is kept.
GURL ParseUserUrl(const std::string& text) {
  GURL url(text);
  if (url.is_valid() && url.has_scheme()) {
    return url;
  }
  return GURL("https://" + text);
}

double ToJsTime(base::Time t) {
  return t.InSecondsFSinceUnixEpoch();
}

#if BUILDFLAG(IS_LINUX)
// Private footprint in bytes, as memory_instrumentation counts it on Linux
// (os_metrics_linux.cc): anonymous resident memory plus swap, from
// /proc/<pid>/status.
int64_t Footprint(base::ProcessId pid) {
  std::string status;
  if (pid <= 0 || !base::ReadFileToString(
                      base::FilePath("/proc/" + base::NumberToString(pid) + "/status"),
                      &status)) {
    return 0;
  }
  int64_t kb = 0;
  for (std::string_view line : base::SplitStringPiece(
           status, "\n", base::TRIM_WHITESPACE, base::SPLIT_WANT_NONEMPTY)) {
    for (std::string_view key : {"RssAnon:", "VmSwap:"}) {
      if (base::StartsWith(line, key)) {
        int64_t value = 0;
        std::string_view rest = base::TrimWhitespaceASCII(line.substr(key.size()),
                                                         base::TRIM_ALL);
        if (base::StringToInt64(rest.substr(0, rest.find(' ')), &value)) {
          kb += value;
        }
      }
    }
  }
  return kb * 1024;
}
#else
// Physical footprint in bytes (what Activity Monitor shows as "Memory").
int64_t Footprint(base::ProcessId pid) {
  rusage_info_v4 info = {};
  if (pid <= 0 ||
      proc_pid_rusage(pid, RUSAGE_INFO_V4,
                      reinterpret_cast<rusage_info_t*>(&info)) != 0) {
    return 0;
  }
  return static_cast<int64_t>(info.ri_phys_footprint);
}
#endif

base::Value OrNull(const std::string& s) {
  return s.empty() ? base::Value() : base::Value(s);
}

}  // namespace

Engine::Engine(const base::FilePath& home) : home_(home) {
  LoadProfiles();
}

Engine::~Engine() {
  stats_timer_.Stop();
  thumb_timer_.Stop();
  tabs_.clear();  // WebContents must go before their profiles.
  temporary_profiles_.clear();
  profiles_.clear();
}

// ---- API ---------------------------------------------------------------------

void Engine::Call(const std::string& method,
                  const base::DictValue& params,
                  ResultCallback callback) {
  Result result = base::unexpected(Error{"unsupported", "unknown method " + method});
  if (method == "server.version") {
    base::DictValue v;
    v.Set("version", kVersion);
    v.Set("api", kApiVersion);
    result = base::Value(std::move(v));
  } else if (method == "server.stats") {
    result = base::Value(Stats());
  } else if (method == "server.methods") {
    result = Methods();
  } else if (method == "server.quit") {
    base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
        FROM_HERE, base::BindOnce(&Engine::Quit, weak_factory_.GetWeakPtr()));
    result = base::Value(base::DictValue());
  } else if (method == "session.list") {
    base::ListValue list;
    for (const auto& id : session_order_) {
      list.Append(SessionJson(sessions_.at(id)));
    }
    result = base::Value(std::move(list));
  } else if (method == "session.new") {
    SessionNewLocated(params, std::move(callback));
    return;
  } else if (method == "session.close") {
    result = SessionClose(params);
  } else if (method == "session.rename") {
    result = SessionRename(params);
  } else if (method == "session.link") {
    result = SessionLink(params);
  } else if (method == "profile.list") {
    base::ListValue list;
    for (const auto& id : profile_order_) {
      list.Append(ProfileJson(*profiles_.at(id)));
    }
    result = base::Value(std::move(list));
  } else if (method == "profile.create") {
    ProfileCreateLocated(params, std::move(callback));
    return;
  } else if (method == "profile.set_proxy") {
    result = ProfileSetProxy(params);
  } else if (method == "profile.delete") {
    result = ProfileDelete(params);
  } else if (method == "tab.list") {
    result = TabList(params);
  } else if (method == "tab.new") {
    result = TabNew(params);
  } else if (method == "tab.close") {
    result = TabClose(params);
  } else if (method == "tab.navigate") {
    result = TabNavigate(params);
  } else if (method == "tab.open_window") {
    result = TabWindow(params, /*open=*/true);
  } else if (method == "tab.close_window") {
    result = TabWindow(params, /*open=*/false);
  } else if (method == "tab.permission") {
    result = TabPermission(params);
  } else if (method == "tab.open_popup") {
    result = TabOpenPopup(params);
  } else if (method == "tab.dialog") {
    result = TabDialog(params);
  } else if (method == "browsers.list") {
    BrowsersList(std::move(callback));
    return;
  } else if (method == "profile.import") {
    ProfileImport(params, std::move(callback));
    return;
  } else if (method == "profile.reimport") {
    ProfileReimport(params, std::move(callback));
    return;
  } else if (method == "tab.control") {
    result = TabControl(params);
  } else if (method.starts_with("input.") || method == "tab.eval") {
    Input(method, params, std::move(callback));
    return;
  } else if (method == "tab.screenshot") {
    Screenshot(params, std::move(callback));
    return;
  } else if (method == "tab.show") {
    TabShow(params, std::move(callback));
    return;
  } else if (method == "show.list") {
    base::ListValue list;
    for (const auto& [id, showing] : showings_) {
      list.Append(ShowJson(showing));
    }
    result = base::Value(std::move(list));
  } else if (method == "show.open") {
    result = ShowChange(params, "opened");
  } else if (method == "show.done") {
    result = ShowChange(params, "done");
  } else if (method == "show.dismiss") {
    result = ShowChange(params, "dismissed");
  }
  std::move(callback).Run(std::move(result));
}

base::Value Engine::Methods() const {
  struct M {
    const char* name;
    const char* params;
    const char* doc;
  };
  static constexpr M kMethods[] = {
      {"server.version", "", "Engine and API version."},
      {"server.stats", "", "Tab/session counts and memory by process type."},
      {"server.methods", "", "This list."},
      {"server.quit", "", "Stop the server."},
      {"session.list", "", "All sessions."},
      {"session.new", "name, profile?, proxy?, install?",
       "Start a session; no profile = temporary. proxy (temporary only): "
       "socks5://user:pass@host:port or http://..."},
      {"session.close", "id", "Close a session and its tabs."},
      {"session.rename", "id, name", "Rename a session."},
      {"session.link", "id, profile|null", "Link a session to a profile."},
      {"profile.list", "", "All profiles."},
      {"profile.create", "name, proxy?, install?",
       "Create a profile: a new Chrome install. install: {timezone, locale, "
       "languages, cores, memory_gb}, the rest generated."},
      {"browsers.list", "",
       "The Chromium browsers on this Mac with profiles (Chrome, Dia, Arc, Helium, "
       "Brave, Edge...), and whether each is running."},
      {"profile.import", "browser, profile, name?",
       "Copy a browser's profile (cookies, site storage) into a new profile. It "
       "can be open (quit it for a complete copy); macOS asks once for its cookie key."},
      {"profile.reimport", "id",
       "Copy an imported profile again from its browser (its sessions closed)."},
      {"profile.set_proxy", "id, proxy|null",
       "Set or clear a saved profile's proxy (applies to new connections)."},
      {"profile.delete", "id", "Delete a profile and its data."},
      {"tab.list", "session_id?", "Tabs, optionally of one session."},
      {"tab.new", "session_id, url", "Open a tab in a session."},
      {"tab.close", "id", "Close a tab."},
      {"tab.navigate", "id, url", "Load a URL like the address bar."},
      {"tab.open_window", "id", "Show the tab in a real window."},
      {"tab.close_window", "id", "Send the tab back to the background."},
      {"tab.permission", "tab, decision",
       "Answer the tab's permission prompt as a person: allow, allow_once "
       "(when Chrome offers \"Allow this time\"), block, dismiss."},
      {"tab.open_popup", "tab, id",
       "Open a pop-up Chrome's blocker held back (the tab's blocked_popups), "
       "as a person does from the \"Pop-ups blocked\" bubble."},
      {"tab.dialog", "tab, accept?, text?, files?, username?, password?, remember?",
       "Answer the tab's dialog (alert, confirm, prompt, beforeunload, file, "
       "upload, auth): accept (default true) or cancel; text for prompt(); "
       "files (absolute paths) for a file chooser; username and password to "
       "sign in; remember for \"Always allow\" (protocol)."},
      {"input.click", "tab, target, count?, hold_ms?, button?, when?, person?",
       "Move the hand to the target and click (target: \"x,y\" or \"css=...\")."},
      {"input.hover", "tab, target, person?", "Move the hand onto the target."},
      {"input.type", "tab, text, person?", "Type into the focused element."},
      {"input.press", "tab, keys, person?", "A key or chord: Enter, Meta+a, Shift+Tab."},
      {"input.scroll", "tab, dy, dx?, at?, person?", "Two-finger trackpad scroll."},
      {"input.drag", "tab, from, to, hold_ms?, person?", "Press, move, release."},
      {"input.pinch", "tab, scale, at?, person?", "Two-finger trackpad pinch zoom."},
      {"input.draw", "tab, points, person?",
       "A freehand stroke, button held, through [[x, y], ...]."},
      {"tab.eval", "tab, js", "Run JavaScript in an isolated world (invisible to the page)."},
      {"tab.control", "tab, paused",
       "Pause the agent (the person at the window takes the page; input waits) "
       "or resume it."},
      {"tab.screenshot", "tab", "PNG of the viewport (base64)."},
      {"tab.show", "tab, message, wait?",
       "Show the tab to the user (a card on screen) and wait until they're "
       "done with it: {\"outcome\": \"done\"|\"dismissed\"}."},
      {"show.list", "", "Tabs being shown to the user."},
      {"show.open", "id", "The user opened the shown tab (its window opens)."},
      {"show.done", "id", "The user is done; the caller continues."},
      {"show.dismiss", "id", "The user dismissed the card."},
  };
  base::ListValue list;
  for (const M& m : kMethods) {
    base::DictValue d;
    d.Set("name", m.name);
    d.Set("params", m.params);
    d.Set("doc", m.doc);
    list.Append(std::move(d));
  }
  return base::Value(std::move(list));
}

base::DictValue Engine::State() const {
  base::DictValue server;
  server.Set("version", kVersion);
  server.Set("api", kApiVersion);
  base::ListValue sessions, tabs, profiles;
  for (const auto& id : session_order_) {
    const Session& s = sessions_.at(id);
    sessions.Append(SessionJson(s));
    for (const auto& tab_id : s.tab_ids) {
      tabs.Append(tabs_.at(tab_id)->ToJson());
    }
  }
  for (const auto& id : profile_order_) {
    profiles.Append(ProfileJson(*profiles_.at(id)));
  }
  base::ListValue shows;
  for (const auto& [id, showing] : showings_) {
    shows.Append(ShowJson(showing));
  }
  base::DictValue state;
  state.Set("shows", std::move(shows));
  state.Set("server", std::move(server));
  state.Set("sessions", std::move(sessions));
  state.Set("tabs", std::move(tabs));
  state.Set("profiles", std::move(profiles));
  state.Set("stats", Stats());
  return state;
}

Engine::Result Engine::SessionNew(const base::DictValue& params) {
  const std::string* name = params.FindString("name");
  if (!name || name->empty()) {
    return base::unexpected(BadRequest("name is required"));
  }
  std::string profile_id;
  if (const std::string* p = params.FindString("profile")) {
    if (!profiles_.contains(*p)) {
      return base::unexpected(NotFound("profile " + *p));
    }
    profile_id = *p;
  }
  std::optional<ProxySpec> proxy;
  if (const std::string* url = params.FindString("proxy"); url && !url->empty()) {
    if (!profile_id.empty()) {
      return base::unexpected(
          BadRequest("a saved profile has its own proxy (profile.set_proxy)"));
    }
    proxy = ProxySpec::Parse(*url);
    if (!proxy) {
      return base::unexpected(BadRequest(
          "proxy: socks5://user:pass@host:port or http://user:pass@host:port"));
    }
  }
  // A temporary profile is a new Chrome install: what's given, the rest new.
  Install install = NewInstall(std::string(), std::string());
  if (const base::DictValue* given = params.FindDict("install")) {
    if (!profile_id.empty()) {
      return base::unexpected(
          BadRequest("a saved profile has its own install"));
    }
    std::string error;
    std::optional<Install> parsed = Install::FromDict(*given, &error);
    if (!parsed) {
      return base::unexpected(BadRequest(error));
    }
    install.Override(*parsed, *given);
  }
  Session session;
  session.id = "s_" + base::NumberToString(next_id_++);
  session.proxy = proxy;
  session.install = install;
  session.name = *name;
  session.profile_id = profile_id;
  session.created = session.last_active = base::Time::Now();
  const std::string id = session.id;
  sessions_.emplace(id, std::move(session));
  session_order_.insert(session_order_.begin(), id);
  base::DictValue json = SessionJson(sessions_.at(id));
  base::DictValue event;
  event.Set("type", "session.created");
  event.Set("session", json.Clone());
  Emit(std::move(event));
  return base::Value(std::move(json));
}

namespace {

// Exits to try for one whose device runs this machine's OS: about 1 in 25
// of a residential pool are Apple devices (measured on Apify's), so this
// finds one almost always.
constexpr int kExitAttempts = 120;

}  // namespace

void Engine::LocateExit(std::string profile_id,
                        std::string proxy_template,
                        int attempts_left,
                        base::OnceCallback<void(std::optional<ExitLocation>)> done) {
  Profile* profile = FindAnyProfile(profile_id);
  if (!profile) {
    std::move(done).Run(std::nullopt);
    return;
  }
  LookUpExitLocation(
      profile,
      base::BindOnce(
          [](base::WeakPtr<Engine> self, std::string profile_id,
             std::string proxy_template, int attempts_left,
             base::OnceCallback<void(std::optional<ExitLocation>)> done,
             std::optional<ExitLocation> location) {
            Profile* profile = self ? self->FindAnyProfile(profile_id) : nullptr;
            const bool can_rotate =
                profile && proxy_template.find(kSessionToken) != std::string::npos &&
                attempts_left > 1;
            if (location && (ExitOsMatchesBrowser(location->os) || !can_rotate)) {
              std::move(done).Run(std::move(location));
              return;
            }
            if (!can_rotate) {
              std::move(done).Run(std::move(location));
              return;
            }
            // That exit's device runs another OS (or didn't answer): the
            // next one.
            profile->SetProxy(ProxySpec::Parse(FillSessionToken(proxy_template)));
            self->LocateExit(profile_id, proxy_template, attempts_left - 1,
                             std::move(done));
          },
          weak_factory_.GetWeakPtr(), profile_id, proxy_template,
          attempts_left, std::move(done)));
}

void Engine::ApplyExitLocation(Profile* profile,
                               const base::DictValue& params,
                               base::OnceCallback<void(bool)> done) {
  const base::DictValue* given = params.FindDict("install");
  const bool timezone_given = given && given->Find("timezone");
  const bool locale_given = given && given->Find("locale");
  const bool region_given = given && given->Find("region");
  const std::string* proxy = params.FindString("proxy");
  if (!proxy || proxy->empty()) {
    std::move(done).Run(true);
    return;
  }
  LocateExit(
      profile->id(), *proxy, /*attempts_left=*/1,
      base::BindOnce(
          [](base::WeakPtr<Engine> self, std::string profile_id,
             bool timezone_given, bool locale_given, bool region_given,
             base::OnceCallback<void(bool)> done,
             std::optional<ExitLocation> location) {
            Profile* profile = self ? self->FindAnyProfile(profile_id) : nullptr;
            if (!profile || !location) {
              std::move(done).Run(false);
              return;
            }
            profile->set_exit(*location);
            // A person whose traffic leaves there: their clock and their
            // Chrome's language are that place's.
            Install install = profile->install();
            if (!timezone_given) {
              install.timezone = location->timezone;
            }
            if (!locale_given) {
              install.locale = ChromeLocaleForCountry(location->country);
              install.languages.clear();
            }
            // The Mac's region: its person's language, where they are.
            if (!region_given) {
              install.region = MacRegion(install.Locale(), location->country);
            }
            profile->SetInstall(std::move(install));
            std::move(done).Run(true);
          },
          weak_factory_.GetWeakPtr(), profile->id(), timezone_given,
          locale_given, region_given, std::move(done)));
}

void Engine::SessionNewLocated(const base::DictValue& params,
                               ResultCallback callback) {
  // A {session} proxy: first an exit whose device runs this machine's OS.
  const std::string* proxy = params.FindString("proxy");
  if (proxy && proxy->find(kSessionToken) != std::string::npos &&
      !params.FindBool("screened").value_or(false)) {
    FindExitMatchingOs(
        *proxy, kExitAttempts,
        base::BindOnce(
            [](base::WeakPtr<Engine> self, base::DictValue params,
               ResultCallback callback, std::optional<std::string> exit) {
              if (!self) {
                return;
              }
              const std::string template_url = *params.FindString("proxy");
              params.Set("proxy", exit ? *exit : FillSessionToken(template_url));
              params.Set("proxy_template", template_url);
              params.Set("screened", true);
              self->SessionNewLocated(params, std::move(callback));
            },
            weak_factory_.GetWeakPtr(), params.Clone(), std::move(callback)));
    return;
  }
  Result created = SessionNew(params);
  if (!created.has_value() || !proxy || proxy->empty()) {
    std::move(callback).Run(std::move(created));
    return;
  }
  const std::string id = *created->GetDict().FindString("id");
  Profile* profile = ProfileForSession(sessions_.at(id));
  ApplyExitLocation(
      profile, params,
      base::BindOnce(
          [](base::WeakPtr<Engine> self, std::string id,
             base::DictValue params, std::string template_url,
             ResultCallback callback, bool located) {
            Session* session = self ? self->FindSession(id) : nullptr;
            if (!session) {
              std::move(callback).Run(
                  base::unexpected(Error{"failed", "session closed"}));
              return;
            }
            if (!located && params.FindBool("screened").value_or(false) &&
                params.FindInt("screen_retries").value_or(0) < 2) {
              // The screened exit went away (residential devices come and
              // go): screen again.
              base::DictValue close;
              close.Set("id", id);
              std::ignore = self->SessionClose(close);
              base::DictValue retry = params.Clone();
              retry.Set("proxy", template_url);
              retry.Set("screened", false);
              retry.Set("screen_retries",
                        params.FindInt("screen_retries").value_or(0) + 1);
              self->SessionNewLocated(retry, std::move(callback));
              return;
            }
            if (!located) {
              base::DictValue close;
              close.Set("id", id);
              std::ignore = self->SessionClose(close);
              std::move(callback).Run(base::unexpected(Error{
                  "proxy",
                  "couldn't locate the proxy's exit (is the proxy working?); "
                  "give install.timezone and install.locale to skip this"}));
              return;
            }
            Profile* profile = self->ProfileForSession(*session);
            session->install = profile->install();
            session->proxy = profile->proxy();
            std::move(callback).Run(base::Value(self->SessionJson(*session)));
          },
          weak_factory_.GetWeakPtr(), id, params.Clone(),
          params.FindString("proxy_template") ? *params.FindString("proxy_template")
                                              : std::string(),
          std::move(callback)));
}

void Engine::ProfileCreateLocated(const base::DictValue& params,
                                  ResultCallback callback) {
  // A {session} proxy: first an exit whose device runs this machine's OS.
  const std::string* proxy = params.FindString("proxy");
  if (proxy && proxy->find(kSessionToken) != std::string::npos &&
      !params.FindBool("screened").value_or(false)) {
    FindExitMatchingOs(
        *proxy, kExitAttempts,
        base::BindOnce(
            [](base::WeakPtr<Engine> self, base::DictValue params,
               ResultCallback callback, std::optional<std::string> exit) {
              if (!self) {
                return;
              }
              const std::string template_url = *params.FindString("proxy");
              params.Set("proxy", exit ? *exit : FillSessionToken(template_url));
              params.Set("screened", true);
              self->ProfileCreateLocated(params, std::move(callback));
            },
            weak_factory_.GetWeakPtr(), params.Clone(), std::move(callback)));
    return;
  }
  Result created = ProfileCreate(params);
  if (!created.has_value() || !proxy || proxy->empty()) {
    std::move(callback).Run(std::move(created));
    return;
  }
  const std::string id = *created->GetDict().FindString("id");
  ApplyExitLocation(
      profiles_.at(id).get(), params,
      base::BindOnce(
          [](base::WeakPtr<Engine> self, std::string id,
             ResultCallback callback, bool located) {
            Profile* profile = self ? self->FindAnyProfile(id) : nullptr;
            if (!profile) {
              std::move(callback).Run(
                  base::unexpected(Error{"failed", "profile deleted"}));
              return;
            }
            base::DictValue json = self->ProfileJson(*profile);
            if (!located) {
              json.Set("warning",
                       "couldn't locate the proxy's exit: the install keeps "
                       "this machine's time zone and language");
            }
            std::move(callback).Run(base::Value(std::move(json)));
          },
          weak_factory_.GetWeakPtr(), id, std::move(callback)));
}

Engine::Result Engine::SessionClose(const base::DictValue& params) {
  const std::string* id = params.FindString("id");
  Session* session = id ? FindSession(*id) : nullptr;
  if (!session) {
    return base::unexpected(NotFound("session"));
  }
  const std::vector<std::string> tab_ids = session->tab_ids;
  for (const auto& tab_id : tab_ids) {
    CloseTab(tab_id);
  }
  const std::string session_id = *id;
  sessions_.erase(session_id);
  std::erase(session_order_, session_id);
  DestroyTemporaryProfile(session_id);
  base::DictValue event;
  event.Set("type", "session.closed");
  event.Set("id", session_id);
  Emit(std::move(event));
  return base::Value(base::DictValue());
}

Engine::Result Engine::SessionRename(const base::DictValue& params) {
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

Engine::Result Engine::SessionLink(const base::DictValue& params) {
  const std::string* id = params.FindString("id");
  Session* session = id ? FindSession(*id) : nullptr;
  if (!session) {
    return base::unexpected(NotFound("session"));
  }
  const base::Value* profile = params.Find("profile");
  if (profile && profile->is_string()) {
    if (!profiles_.contains(profile->GetString())) {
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

Engine::Result Engine::ProfileCreate(const base::DictValue& params) {
  const std::string* name = params.FindString("name");
  if (!name || name->empty()) {
    return base::unexpected(BadRequest("name is required"));
  }
  std::optional<ProxySpec> proxy;
  if (const std::string* url = params.FindString("proxy"); url && !url->empty()) {
    proxy = ProxySpec::Parse(*url);
    if (!proxy) {
      return base::unexpected(BadRequest("invalid proxy"));
    }
  }
  const std::string id = "p_" + base::NumberToString(next_id_++);
  const std::string dir = NextProfileDir();
  profile_dirs_[id] = dir;
  auto profile = std::make_unique<Profile>(
      id, *name, UserDataDir().Append(dir), /*temporary=*/false);
  // A saved profile is a new Chrome install too, once, kept in its prefs.
  Install install = NewInstall(std::string(), std::string());
  if (const base::DictValue* given = params.FindDict("install")) {
    std::string error;
    std::optional<Install> parsed = Install::FromDict(*given, &error);
    if (!parsed) {
      return base::unexpected(BadRequest(error));
    }
    install.Override(*parsed, *given);
  }
  profile->SetInstall(install);
  if (proxy) {
    profile->SetProxy(proxy);
  }
  base::DictValue json = ProfileJson(*profile);
  profiles_.emplace(id, std::move(profile));
  profile_order_.push_back(id);
  SaveProfiles();
  base::DictValue event;
  event.Set("type", "profile.created");
  event.Set("profile", json.Clone());
  Emit(std::move(event));
  return base::Value(std::move(json));
}

void Engine::BrowsersList(ResultCallback callback) {
  base::ThreadPool::PostTaskAndReplyWithResult(
      FROM_HERE, {base::MayBlock(), base::TaskPriority::USER_VISIBLE},
      base::BindOnce([] { return BrowsersJson(FindBrowsers()); }),
      base::BindOnce([](ResultCallback callback,
                        base::Value list) { std::move(callback).Run(std::move(list)); },
                     std::move(callback)));
}

void Engine::ProfileImport(const base::DictValue& params, ResultCallback callback) {
  const std::string* browser = params.FindString("browser");
  const std::string* profile = params.FindString("profile");
  const KnownBrowser* known = browser ? FindKnownBrowser(*browser) : nullptr;
  if (!known || !profile || profile->empty()) {
    std::move(callback).Run(
        base::unexpected(BadRequest("browser (browsers.list id) and profile (its dir)")));
    return;
  }
  std::string name;
  if (const std::string* given = params.FindString("name"); given && !given->empty()) {
    name = *given;
  } else {
    name = std::string(known->name) + " " + *profile;
  }
  const std::string id = "p_" + base::NumberToString(next_id_++);
  const std::string dir = NextProfileDir();
  profile_dirs_[id] = dir;  // reserved while it copies
  ImportInto(id, name, dir, *browser, *profile, std::move(callback));
}

void Engine::ProfileReimport(const base::DictValue& params, ResultCallback callback) {
  const std::string* id = params.FindString("id");
  auto it = id ? profiles_.find(*id) : profiles_.end();
  if (it == profiles_.end()) {
    std::move(callback).Run(base::unexpected(NotFound("profile")));
    return;
  }
  const base::DictValue* from = it->second->imported_from();
  if (!from) {
    std::move(callback).Run(
        base::unexpected(BadRequest("this profile wasn't imported from a browser")));
    return;
  }
  for (const auto& [session_id, session] : sessions_) {
    if (session.profile_id == *id) {
      std::move(callback).Run(base::unexpected(
          Error{"busy", "close its sessions first (" + session.name + ")"}));
      return;
    }
  }
  const std::string browser = *from->FindString("browser");
  const std::string browser_profile = *from->FindString("profile");
  const std::string name = it->second->name();
  const std::string dir = profile_dirs_[*id];
  const base::FilePath path = it->second->GetPath();
  const base::FilePath cache = it->second->CacheDir();
  profiles_.erase(it);
  std::erase(profile_order_, *id);
  // Fresh from the browser: the old copy goes first.
  base::ThreadPool::PostTaskAndReply(
      FROM_HERE, {base::MayBlock()},
      base::BindOnce(
          [](base::FilePath path, base::FilePath cache) {
            base::DeletePathRecursively(path);
            base::DeletePathRecursively(cache);
          },
          path, cache),
      base::BindOnce(&Engine::ImportInto, weak_factory_.GetWeakPtr(), *id, name, dir,
                     browser, browser_profile, std::move(callback)));
}

void Engine::ImportInto(std::string id, std::string name, std::string dir,
                        std::string browser, std::string browser_profile,
                        ResultCallback callback) {
  const base::FilePath path = UserDataDir().Append(dir);
  base::ThreadPool::PostTaskAndReplyWithResult(
      FROM_HERE, {base::MayBlock(), base::TaskPriority::USER_VISIBLE},
      base::BindOnce(&ImportBrowserProfile, browser, browser_profile, path, home_),
      base::BindOnce(
          [](base::WeakPtr<Engine> self, std::string id, std::string name,
             std::string browser, std::string browser_profile, base::FilePath path,
             ResultCallback callback,
             base::expected<ImportResult, std::string> result) {
            if (!self) {
              return;
            }
            if (!result.has_value()) {
              self->profile_dirs_.erase(id);
              base::ThreadPool::PostTask(
                  FROM_HERE, {base::MayBlock()},
                  base::BindOnce(base::IgnoreResult(&base::DeletePathRecursively), path));
              self->SaveProfiles();
              std::move(callback).Run(base::unexpected(Error{"import", result.error()}));
              return;
            }
            auto profile = std::make_unique<Profile>(id, name, path, /*temporary=*/false);
            // The browser it came from ran on this Mac, as itself: sites know
            // that account with this machine's hardware, the browser's
            // languages and window, the Mac's appearance.
            Install install;
            install.languages = result->install.accept_languages;
            install.window = result->install.window;
            install.appearance = HostAppearance();
            profile->SetInstall(std::move(install));
            const KnownBrowser* known = FindKnownBrowser(browser);
            profile->SetImportedFrom(base::DictValue()
                                         .Set("browser", browser)
                                         .Set("browser_name", known ? known->name : browser)
                                         .Set("profile", browser_profile)
                                         .Set("cookies", result->cookies)
                                         .Set("browser_was_running", result->browser_was_running)
                                         .Set("stores_skipped", result->stores_skipped)
                                         .Set("at", base::Time::Now().InMillisecondsFSinceUnixEpoch()));
            base::DictValue json = self->ProfileJson(*profile);
            self->profiles_.emplace(id, std::move(profile));
            self->profile_order_.push_back(id);
            self->SaveProfiles();
            base::DictValue event;
            event.Set("type", "profile.created");
            event.Set("profile", json.Clone());
            self->Emit(std::move(event));
            std::move(callback).Run(base::Value(std::move(json)));
          },
          weak_factory_.GetWeakPtr(), id, name, browser, browser_profile, path,
          std::move(callback)));
}

Engine::Result Engine::TabControl(const base::DictValue& params) {
  const std::string* tab_id = params.FindString("tab");
  Tab* tab = tab_id ? FindTab(*tab_id) : nullptr;
  if (!tab) {
    return base::unexpected(NotFound("tab"));
  }
  const std::optional<bool> paused = params.FindBool("paused");
  if (!paused) {
    return base::unexpected(BadRequest("paused: true (the person takes the page) or false"));
  }
  tab->SetPaused(*paused);
  return base::Value(tab->ToJson());
}

Engine::Result Engine::ProfileSetProxy(const base::DictValue& params) {
  const std::string* id = params.FindString("id");
  if (!id || !profiles_.contains(*id)) {
    return base::unexpected(NotFound("profile"));
  }
  std::optional<ProxySpec> proxy;
  if (const std::string* url = params.FindString("proxy"); url && !url->empty()) {
    proxy = ProxySpec::Parse(*url);
    if (!proxy) {
      return base::unexpected(BadRequest("invalid proxy"));
    }
  }
  Profile* profile = profiles_.at(*id).get();
  profile->SetProxy(proxy);
  base::DictValue json = ProfileJson(*profile);
  base::DictValue event;
  event.Set("type", "profile.updated");
  event.Set("profile", json.Clone());
  Emit(std::move(event));
  return base::Value(std::move(json));
}

Engine::Result Engine::ProfileDelete(const base::DictValue& params) {
  const std::string* id = params.FindString("id");
  if (!id || !profiles_.contains(*id)) {
    return base::unexpected(NotFound("profile"));
  }
  if (profiles_.size() == 1) {
    return base::unexpected(BadRequest("the last profile can't be deleted"));
  }
  const std::string profile_id = *id;
  Profile* profile = profiles_.at(profile_id).get();
  std::vector<std::string> doomed;
  for (const auto& [tab_id, tab] : tabs_) {
    if (tab->contents()->GetBrowserContext() == profile) {
      doomed.push_back(tab_id);
    }
  }
  for (const auto& tab_id : doomed) {
    CloseTab(tab_id);
  }
  for (auto& [session_id, session] : sessions_) {
    if (session.profile_id == profile_id) {
      session.profile_id.clear();
      Touch(session);
    }
  }
  const base::FilePath path = profile->GetPath();
  profiles_.erase(profile_id);
  profile_dirs_.erase(profile_id);
  std::erase(profile_order_, profile_id);
  SaveProfiles();
  base::ThreadPool::PostTask(
      FROM_HERE, {base::MayBlock()},
      base::BindOnce(base::IgnoreResult(&base::DeletePathRecursively), path));
  base::DictValue event;
  event.Set("type", "profile.deleted");
  event.Set("id", profile_id);
  Emit(std::move(event));
  return base::Value(base::DictValue());
}

Engine::Result Engine::TabList(const base::DictValue& params) {
  base::ListValue list;
  const std::string* session_id = params.FindString("session_id");
  for (const auto& id : session_order_) {
    if (session_id && id != *session_id) {
      continue;
    }
    for (const auto& tab_id : sessions_.at(id).tab_ids) {
      list.Append(tabs_.at(tab_id)->ToJson());
    }
  }
  return base::Value(std::move(list));
}

Engine::Result Engine::TabNew(const base::DictValue& params) {
  const std::string* session_id = params.FindString("session_id");
  Session* session = session_id ? FindSession(*session_id) : nullptr;
  if (!session) {
    return base::unexpected(NotFound("session"));
  }
  const std::string* url_text = params.FindString("url");
  const GURL url = url_text ? ParseUserUrl(*url_text) : GURL(url::kAboutBlankURL);
  if (!url.is_valid()) {
    return base::unexpected(BadRequest("invalid url"));
  }
  content::WebContents::CreateParams create(ProfileForSession(*session));
  Tab* tab = AddTab(*session, content::WebContents::Create(create));
  tab->Navigate(url);
  return base::Value(tab->ToJson());
}

Engine::Result Engine::TabClose(const base::DictValue& params) {
  const std::string* id = params.FindString("id");
  if (!id || !FindTab(*id)) {
    return base::unexpected(NotFound("tab"));
  }
  CloseTab(*id);
  return base::Value(base::DictValue());
}

Engine::Result Engine::TabNavigate(const base::DictValue& params) {
  const std::string* id = params.FindString("id");
  const std::string* url_text = params.FindString("url");
  Tab* tab = id ? FindTab(*id) : nullptr;
  if (!tab) {
    return base::unexpected(NotFound("tab"));
  }
  if (!url_text) {
    return base::unexpected(BadRequest("url is required"));
  }
  const GURL url = ParseUserUrl(*url_text);
  if (!url.is_valid()) {
    return base::unexpected(BadRequest("invalid url"));
  }
  tab->Navigate(url);
  return base::Value(tab->ToJson());
}

Engine::Result Engine::TabWindow(const base::DictValue& params, bool open) {
  const std::string* id = params.FindString("id");
  Tab* tab = id ? FindTab(*id) : nullptr;
  if (!tab) {
    return base::unexpected(NotFound("tab"));
  }
  open ? tab->OpenWindow() : tab->CloseWindow();
  return base::Value(tab->ToJson());
}

Engine::Result Engine::TabPermission(const base::DictValue& params) {
  const std::string* id = params.FindString("tab");
  Tab* tab = id ? FindTab(*id) : nullptr;
  if (!tab) {
    return base::unexpected(NotFound("tab"));
  }
  if (!tab->permission_ask()) {
    return base::unexpected(NotFound("permission prompt"));
  }
  const std::string* decision = params.FindString("decision");
  if (!decision || !tab->permission_ask()->Answer(*decision)) {
    return base::unexpected(
        BadRequest("decision: allow, allow_once (when offered), block, dismiss"));
  }
  return base::Value(base::DictValue());
}

Engine::Result Engine::TabOpenPopup(const base::DictValue& params) {
  const std::string* id = params.FindString("tab");
  Tab* tab = id ? FindTab(*id) : nullptr;
  if (!tab) {
    return base::unexpected(NotFound("tab"));
  }
  std::optional<int> popup = params.FindInt("id");
  if (!popup || !tab->OpenBlockedPopup(*popup)) {
    return base::unexpected(NotFound("blocked pop-up"));
  }
  return base::Value(base::DictValue());
}

Engine::Result Engine::TabDialog(const base::DictValue& params) {
  const std::string* id = params.FindString("tab");
  Tab* tab = id ? FindTab(*id) : nullptr;
  if (!tab) {
    return base::unexpected(NotFound("tab"));
  }
  DialogAnswer answer;
  answer.accept = params.FindBool("accept").value_or(true);
  if (const std::string* text = params.FindString("text")) {
    answer.text = base::UTF8ToUTF16(*text);
  }
  answer.remember = params.FindBool("remember").value_or(false);
  if (const std::string* username = params.FindString("username")) {
    answer.username = base::UTF8ToUTF16(*username);
  }
  if (const std::string* password = params.FindString("password")) {
    answer.password = base::UTF8ToUTF16(*password);
  }
  if (const base::ListValue* files = params.FindList("files")) {
    for (const base::Value& f : *files) {
      if (f.is_string()) {
        answer.files.push_back(base::FilePath(f.GetString()));
      }
    }
  }
  if (!tab->dialog()) {
    return base::unexpected(NotFound("dialog"));
  }
  if (std::string problem = tab->dialog()->Problem(answer); !problem.empty()) {
    return base::unexpected(BadRequest(problem));
  }
  tab->AnswerDialog(answer);
  return base::Value(base::DictValue());
}

namespace {

// A target as a person would name it: the selector, or "there".
std::string DescribeTarget(const std::string* target) {
  if (!target || target->empty()) {
    return std::string();
  }
  if (target->starts_with("css=")) {
    std::string css = target->substr(4);
    if (css.size() > 40) {
      css = css.substr(0, 39) + "…";
    }
    return " “" + css + "”";
  }
  return std::string();
}

}  // namespace

// What an input command does, in a few words for the person watching.
std::string Engine::DescribeInput(const std::string& method,
                                  const base::DictValue& params) {
  const std::string target = DescribeTarget(params.FindString("target"));
  if (method == "input.click") {
    const std::string* button = params.FindString("button");
    const int count = params.FindInt("count").value_or(1);
    return (button && *button == "right" ? "Right-clicking"
            : count >= 2                 ? "Double-clicking"
                                         : "Clicking") + target;
  }
  if (method == "input.hover") {
    return "Pointing" + (target.empty() ? std::string() : " at" + target);
  }
  if (method == "input.type") {
    const std::string* text = params.FindString("text");
    if (!text) {
      return "Typing";
    }
    std::u16string shown = base::UTF8ToUTF16(*text);
    if (shown.size() > 32) {
      shown = shown.substr(0, 31) + u"…";
    }
    return "Typing “" + base::UTF16ToUTF8(shown) + "”";
  }
  if (method == "input.press") {
    const std::string* keys = params.FindString("keys");
    return "Pressing " + (keys ? *keys : std::string());
  }
  if (method == "input.scroll") {
    return "Scrolling";
  }
  if (method == "input.drag") {
    return "Dragging";
  }
  if (method == "input.draw") {
    return "Drawing";
  }
  if (method == "input.pinch") {
    return "Zooming";
  }
  return std::string();
}

void Engine::Input(const std::string& method,
                   const base::DictValue& params,
                   ResultCallback callback) {
  const std::string* tab_id = params.FindString("tab");
  Tab* tab = tab_id ? FindTab(*tab_id) : nullptr;
  if (!tab) {
    std::move(callback).Run(base::unexpected(NotFound("tab")));
    return;
  }
  // A dialog is modal to the tab (and some stop the page's script): a person
  // answers it before touching the page again.
  if (const Dialog* dialog = tab->dialog();
      dialog && (method != "tab.eval" || dialog->blocks_page())) {
    std::move(callback).Run(base::unexpected(Error{
        "dialog", std::string("the page is showing ") +
                      (dialog->kind() == "alert" ? "an " : "a ") + dialog->kind() +
                      " dialog; answer it first (tab.dialog)"}));
    return;
  }
  // The person at the window has the page (they paused the agent, or a
  // request is up): the agent's hand waits for it. Reading doesn't.
  if (method != "tab.eval" && tab->control() == Tab::Control::kPerson) {
    tab->WhenAgentHasPage(base::BindOnce(&Engine::Input, weak_factory_.GetWeakPtr(),
                                         method, params.Clone(), std::move(callback)));
    return;
  }
  // What it's doing, for the person watching.
  const std::string activity = DescribeInput(method, params);
  if (!activity.empty()) {
    tab->SetActivity(activity);
  }
  // The simulated person behind the input: same name, same hands.
  const std::string* person = params.FindString("person");
  Driver* driver = tab->DriverFor(person && !person->empty() ? *person : "default");
  auto done = base::BindOnce(
      [](base::WeakPtr<Engine> self, std::string tab_id, bool described,
         ResultCallback callback, Driver::Result result) {
        if (Tab* tab = self && described ? self->FindTab(tab_id) : nullptr) {
          tab->SetActivity(std::string());
        }
        if (result.has_value()) {
          std::move(callback).Run(std::move(result).value());
        } else {
          std::move(callback).Run(
              base::unexpected(Error{"failed", result.error()}));
        }
      },
      weak_factory_.GetWeakPtr(), *tab_id, !activity.empty(), std::move(callback));
  auto str = [&](const char* key) {
    const std::string* s = params.FindString(key);
    return s ? *s : std::string();
  };
  if (method == "input.click") {
    const std::string* button = params.FindString("button");
    driver->Click(str("target"), params.FindInt("count").value_or(1),
                  params.FindInt("hold_ms").value_or(0),
                  button && *button == "right", str("when"), std::move(done));
  } else if (method == "input.hover") {
    driver->Hover(str("target"), std::move(done));
  } else if (method == "input.type") {
    driver->Type(base::UTF8ToUTF16(str("text")), std::move(done));
  } else if (method == "input.press") {
    driver->Press(str("keys"), std::move(done));
  } else if (method == "input.scroll") {
    driver->Scroll(params.FindDouble("dx").value_or(0),
                   params.FindDouble("dy").value_or(0), str("at"),
                   std::move(done));
  } else if (method == "input.drag") {
    driver->Drag(str("from"), str("to"), params.FindInt("hold_ms").value_or(0),
                 std::move(done));
  } else if (method == "input.pinch") {
    driver->Pinch(params.FindDouble("scale").value_or(1), str("at"), std::move(done));
  } else if (method == "input.draw") {
    std::vector<person::Point> points;
    if (const base::ListValue* list = params.FindList("points")) {
      for (const base::Value& v : *list) {
        const base::ListValue* xy = v.GetIfList();
        if (xy && xy->size() == 2) {
          points.push_back({(*xy)[0].GetIfDouble().value_or(0),
                            (*xy)[1].GetIfDouble().value_or(0)});
        }
      }
    }
    driver->Draw(points, std::move(done));
  } else if (method == "tab.eval") {
    driver->Eval(str("js"), std::move(done));
  } else {
    std::move(done).Run(base::unexpected("unknown method " + method));
  }
}

void Engine::Screenshot(const base::DictValue& params, ResultCallback callback) {
  const std::string* tab_id = params.FindString("tab");
  Tab* tab = tab_id ? FindTab(*tab_id) : nullptr;
  if (!tab) {
    std::move(callback).Run(base::unexpected(NotFound("tab")));
    return;
  }
  tab->CaptureScreenshot(base::BindOnce(
      [](ResultCallback callback, std::optional<std::vector<uint8_t>> png) {
        if (!png) {
          std::move(callback).Run(
              base::unexpected(Error{"failed", "nothing rendered yet"}));
          return;
        }
        base::DictValue d;
        d.Set("png", base::Base64Encode(*png));
        std::move(callback).Run(base::Value(std::move(d)));
      },
      std::move(callback)));
}

std::optional<std::vector<uint8_t>> Engine::Favicon(const std::string& tab_id) {
  Tab* tab = FindTab(tab_id);
  if (!tab || tab->favicon_png().empty()) {
    return std::nullopt;
  }
  return tab->favicon_png();
}

void Engine::CaptureThumbnail(const std::string& tab_id,
                              int width,
                              Tab::ThumbnailCallback callback) {
  Tab* tab = FindTab(tab_id);
  if (!tab) {
    std::move(callback).Run(std::nullopt);
    return;
  }
  tab->CaptureThumbnail(width, std::move(callback));
}

// ---- tabs ----------------------------------------------------------------------

Tab* Engine::AddTab(Session& session,
                    std::unique_ptr<content::WebContents> contents) {
  const std::string id = "t_" + base::NumberToString(next_id_++);
  auto tab = std::make_unique<Tab>(this, id, session.id, std::move(contents));
  Tab* raw = tab.get();
  tabs_.emplace(id, std::move(tab));
  session.tab_ids.push_back(id);
  base::DictValue event;
  event.Set("type", "tab.created");
  event.Set("tab", raw->ToJson());
  Emit(std::move(event));
  Touch(session);
  return raw;
}

void Engine::CloseTab(const std::string& tab_id) {
  auto it = tabs_.find(tab_id);
  if (it == tabs_.end()) {
    return;
  }
  const std::string session_id = it->second->session_id();
  tabs_.erase(it);
  // A shown tab that goes away can't be acted on any more.
  std::vector<std::string> ended;
  for (const auto& [id, showing] : showings_) {
    if (showing.tab_id == tab_id) {
      ended.push_back(id);
    }
  }
  for (const auto& id : ended) {
    base::DictValue p;
    p.Set("id", id);
    std::ignore = ShowChange(p, "dismissed");
  }
  if (Session* session = FindSession(session_id)) {
    std::erase(session->tab_ids, tab_id);
    Touch(*session);
  }
  base::DictValue event;
  event.Set("type", "tab.closed");
  event.Set("id", tab_id);
  event.Set("session_id", session_id);
  Emit(std::move(event));
}

// ---- showing tabs to the user ---------------------------------------------------

base::DictValue Engine::ShowJson(const Showing& s) const {
  base::DictValue d;
  d.Set("id", s.id);
  d.Set("tab_id", s.tab_id);
  d.Set("message", s.message);
  d.Set("state", s.state);
  d.Set("created", s.created);
  return d;
}

void Engine::EmitShow(const Showing& showing, bool created) {
  base::DictValue event;
  event.Set("type", created ? "show.created" : "show.updated");
  event.Set("show", ShowJson(showing));
  Emit(std::move(event));
}

void Engine::TabShow(const base::DictValue& params, ResultCallback callback) {
  const std::string* tab_id = params.FindString("tab");
  if (!tab_id || !FindTab(*tab_id)) {
    std::move(callback).Run(base::unexpected(NotFound("tab")));
    return;
  }
  const std::string* message = params.FindString("message");
  Showing showing;
  showing.id = "s_" + base::NumberToString(next_id_++);
  showing.tab_id = *tab_id;
  showing.message = message ? *message : std::string();
  showing.state = "waiting";
  showing.created = base::Time::Now().InSecondsFSinceUnixEpoch();
  const bool wait = params.FindBool("wait").value_or(true);
  if (!wait) {
    std::move(callback).Run(base::Value(ShowJson(showing)));
  } else {
    showing.waiters.push_back(std::move(callback));
  }
  const std::string id = showing.id;
  auto [it, inserted] = showings_.emplace(id, std::move(showing));
  EmitShow(it->second, /*created=*/true);
}

Engine::Result Engine::ShowChange(const base::DictValue& params,
                                  const std::string& state) {
  const std::string* id = params.FindString("id");
  auto it = id ? showings_.find(*id) : showings_.end();
  if (it == showings_.end()) {
    return base::unexpected(NotFound("show"));
  }
  Showing& showing = it->second;
  const bool was_opened = showing.state == "opened";
  showing.state = state;
  Tab* tab = FindTab(showing.tab_id);
  if (state == "opened") {
    if (tab) {
      tab->SetRequest(
          showing.message,
          base::BindOnce(
              [](base::WeakPtr<Engine> self, std::string id) {
                if (self) {
                  base::DictValue p;
                  p.Set("id", id);
                  std::ignore = self->ShowChange(p, "done");
                }
              },
              weak_factory_.GetWeakPtr(), showing.id));
      tab->OpenWindow();
    }
    EmitShow(showing, /*created=*/false);
    return base::Value(ShowJson(showing));
  }
  // Done or dismissed: the window opened for it goes back to the background.
  if (tab) {
    tab->ClearRequest();
    if (was_opened) {
      tab->CloseWindow();
    }
  }
  base::DictValue result = ShowJson(showing);
  EmitShow(showing, /*created=*/false);
  std::vector<ResultCallback> waiters = std::move(showing.waiters);
  showings_.erase(it);
  for (ResultCallback& waiter : waiters) {
    base::DictValue outcome;
    outcome.Set("outcome", state);
    std::move(waiter).Run(base::Value(std::move(outcome)));
  }
  return base::Value(std::move(result));
}

void Engine::CloseTabSoon(const std::string& tab_id) {
  // A tab can't be destroyed from inside its own WebContents callback.
  base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
      FROM_HERE,
      base::BindOnce(&Engine::CloseTab, weak_factory_.GetWeakPtr(), tab_id));
}

void Engine::CloseTabIfNotAlone(const std::string& tab_id) {
  Tab* tab = FindTab(tab_id);
  Session* session = tab ? FindSession(tab->session_id()) : nullptr;
  if (session && session->tab_ids.size() > 1) {
    CloseTabSoon(tab_id);
  }
}

content::WebContents* Engine::OpenTabFromTab(
    Tab* opener,
    const content::OpenURLParams& params) {
  Session* session = FindSession(opener->session_id());
  if (!session) {
    return nullptr;
  }
  content::WebContents::CreateParams create(
      opener->contents()->GetBrowserContext());
  Tab* tab = AddTab(*session, content::WebContents::Create(create));
  tab->contents()->GetController().LoadURLWithParams(
      content::NavigationController::LoadURLParams(params));
  return tab->contents();
}

content::WebContents* Engine::AdoptContents(
    Tab* opener,
    std::unique_ptr<content::WebContents> contents) {
  Session* session = FindSession(opener->session_id());
  if (!session) {
    return nullptr;
  }
  return AddTab(*session, std::move(contents))->contents();
}

void Engine::OnTabChanged(Tab* tab) {
  if (Session* session = FindSession(tab->session_id())) {
    session->last_active = base::Time::Now();
  }
  base::DictValue event;
  event.Set("type", "tab.updated");
  event.Set("tab", tab->ToJson());
  Emit(std::move(event));
}

void Engine::OnTabThumbnailChanged(Tab* tab) {
  base::DictValue event;
  event.Set("type", "tab.thumb");
  event.Set("id", tab->id());
  Emit(std::move(event));
}

// ---- profiles --------------------------------------------------------------------

Profile* Engine::ProfileForSession(Session& session) {
  if (!session.profile_id.empty()) {
    return profiles_.at(session.profile_id).get();
  }
  auto& temp = temporary_profiles_[session.id];
  if (!temp) {
    // A folder like any other profile's, removed with the session.
    temp = std::make_unique<Profile>("tmp_" + session.id, "Temporary",
                                     UserDataDir().Append(NextProfileDir()),
                                     /*temporary=*/true);
    // Before anything uses the network.
    temp->SetInstall(session.install);
    if (session.proxy) {
      temp->SetProxy(session.proxy);
    }
    SaveProfiles();
  }
  return temp.get();
}

void Engine::Quit() {
  if (!quit_) {
    return;
  }
  std::vector<Profile*> profiles;
  for (auto& [id, profile] : profiles_) {
    profiles.push_back(profile.get());
  }
  for (auto& [id, profile] : temporary_profiles_) {
    if (profile) {
      profiles.push_back(profile.get());
    }
  }
  // Quit once every cookie store has flushed, or after 3 s regardless.
  auto quit = base::MakeRefCounted<base::RefCountedData<base::OnceClosure>>(std::move(quit_));
  auto run_once = base::BindRepeating(
      [](scoped_refptr<base::RefCountedData<base::OnceClosure>> quit) {
        if (quit->data) {
          std::move(quit->data).Run();
        }
      },
      quit);
  base::SequencedTaskRunner::GetCurrentDefault()->PostDelayedTask(
      FROM_HERE, base::BindOnce(run_once), base::Seconds(3));
  const base::RepeatingClosure one_flushed =
      base::BarrierClosure(profiles.size(), base::BindOnce(run_once));
  for (Profile* profile : profiles) {
    profile->GetDefaultStoragePartition()
        ->GetCookieManagerForBrowserProcess()
        ->FlushCookieStore(base::BindOnce([](base::RepeatingClosure done) { done.Run(); },
                                          one_flushed));
  }
}

Profile* Engine::FindAnyProfile(const std::string& id) {
  if (auto it = profiles_.find(id); it != profiles_.end()) {
    return it->second.get();
  }
  for (auto& [session_id, profile] : temporary_profiles_) {
    if (profile && profile->id() == id) {
      return profile.get();
    }
  }
  return nullptr;
}

void Engine::DestroyTemporaryProfile(const std::string& session_id) {
  auto it = temporary_profiles_.find(session_id);
  if (it == temporary_profiles_.end()) {
    return;
  }
  const base::FilePath path = it->second->GetPath();
  const base::FilePath cache = it->second->CacheDir();
  temporary_profiles_.erase(it);
  base::ThreadPool::PostTask(
      FROM_HERE, {base::MayBlock()},
      base::BindOnce(
          [](base::FilePath path, base::FilePath cache) {
            base::DeletePathRecursively(path);
            base::DeletePathRecursively(cache);
          },
          path, cache));
}

base::FilePath Engine::UserDataDir() const {
  // Chrome's is ~/Library/Application Support/Google/Chrome; this one has the
  // same shape (and length).
  return home_.Append("Chrome");
}

std::string Engine::NextProfileDir() {
  // The lowest free name: a person's Chrome has "Default" and a few
  // "Profile N", not hundreds.
  std::set<std::string> used;
  for (const auto& [id, dir] : profile_dirs_) {
    used.insert(dir);
  }
  for (const auto& [session_id, profile] : temporary_profiles_) {
    if (profile) {
      used.insert(profile->GetPath().BaseName().value());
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

// Runs during PreMainMessageLoopRun, before content forbids blocking on the UI
// thread.
void Engine::LoadProfiles() {
  std::string json;
  std::optional<base::DictValue> saved;
  struct Pending {
    std::string id, name, dir;
  };
  std::vector<Pending> pending;
  if (base::ReadFileToString(home_.Append("profiles.json"), &json)) {
    saved = base::JSONReader::ReadDict(json, base::JSON_PARSE_RFC);
  }
  if (saved) {
    if (const base::ListValue* list = saved->FindList("profiles")) {
      for (const base::Value& item : *list) {
        const base::DictValue* d = item.GetIfDict();
        const std::string* id = d ? d->FindString("id") : nullptr;
        const std::string* name = d ? d->FindString("name") : nullptr;
        if (!id || !name || profiles_.contains(*id)) {
          continue;
        }
        std::string dir;
        if (const std::string* saved_dir = d->FindString("dir")) {
          dir = *saved_dir;
        }
        pending.push_back({*id, *name, dir});
      }
    }
    if (std::optional<int> next = saved->FindInt("next_id")) {
      next_id_ = std::max(next_id_, *next);
    }
    profiles_created_ = saved->FindInt("profiles_created").value_or(0);
  }
  // Folders of saved profiles stay; temporary ones left by a crash go.
  std::set<std::string> kept;
  for (const auto& p : pending) {
    if (!p.dir.empty()) {
      kept.insert(p.dir);
    }
  }
  for (auto& p : pending) {
    if (p.dir.empty()) {
      // Before Chrome-like folders: move <home>/Profiles/<id> in.
      p.dir = NextProfileDir();
      const base::FilePath old_path = home_.Append("Profiles").Append(p.id);
      base::CreateDirectory(UserDataDir());
      if (base::PathExists(old_path)) {
        base::Move(old_path, UserDataDir().Append(p.dir));
      }
      kept.insert(p.dir);
    }
    profile_dirs_[p.id] = p.dir;
    profiles_.emplace(p.id, std::make_unique<Profile>(p.id, p.name,
                                                      UserDataDir().Append(p.dir),
                                                      /*temporary=*/false));
    profile_order_.push_back(p.id);
  }
  if (profiles_.empty()) {
    const std::string dir = NextProfileDir();
    profile_dirs_[kDefaultProfileId] = dir;
    profiles_.emplace(kDefaultProfileId,
                      std::make_unique<Profile>(kDefaultProfileId, "Default",
                                                UserDataDir().Append(dir),
                                                /*temporary=*/false));
    profile_order_.push_back(kDefaultProfileId);
  }
  base::FileEnumerator folders(UserDataDir(), /*recursive=*/false,
                               base::FileEnumerator::DIRECTORIES);
  for (base::FilePath f = folders.Next(); !f.empty(); f = folders.Next()) {
    if (!kept.contains(f.BaseName().value())) {
      base::DeletePathRecursively(f);
    }
  }
  base::DeletePathRecursively(home_.Append("Temporary"));
  base::DeleteFile(home_.Append("Profiles"));  // only if empty
  SaveProfiles();
}

void Engine::SaveProfiles() {
  base::ListValue list;
  for (const auto& id : profile_order_) {
    base::DictValue d;
    d.Set("id", id);
    d.Set("name", profiles_.at(id)->name());
    d.Set("dir", profile_dirs_[id]);
    list.Append(std::move(d));
  }
  base::DictValue root;
  root.Set("profiles", std::move(list));
  root.Set("next_id", next_id_);
  root.Set("profiles_created", profiles_created_);
  base::ThreadPool::PostTask(
      FROM_HERE, {base::MayBlock(), base::TaskShutdownBehavior::BLOCK_SHUTDOWN},
      base::BindOnce(
          [](base::FilePath home, std::string json) {
            base::CreateDirectory(home);
            base::ImportantFileWriter::WriteFileAtomically(
                home.Append("profiles.json"), json);
          },
          home_, base::WriteJson(root).value_or("{}")));
}

// ---- json, events --------------------------------------------------------------

namespace {

base::Value ExitJson(const std::optional<ExitLocation>& exit) {
  if (!exit) {
    return base::Value();
  }
  base::DictValue d;
  d.Set("ip", exit->ip);
  d.Set("country", exit->country);
  d.Set("timezone", exit->timezone);
  d.Set("os", exit->os);
  // Whether sites see the same OS in its connections as in the browser
  // (fingerprinting services flag os_mismatch otherwise).
  d.Set("os_matches", ExitOsMatchesBrowser(exit->os));
  return base::Value(std::move(d));
}

}  // namespace

base::DictValue Engine::SessionJson(const Session& s) const {
  base::DictValue d;
  d.Set("id", s.id);
  d.Set("name", s.name);
  d.Set("profile", OrNull(s.profile_id));
  const std::optional<ProxySpec>& proxy =
      s.profile_id.empty() ? s.proxy : profiles_.at(s.profile_id)->proxy();
  d.Set("proxy", proxy ? base::Value(proxy->ToUrl(false)) : base::Value());
  {
    auto it = temporary_profiles_.find(s.id);
    const Profile* p = s.profile_id.empty()
                           ? (it != temporary_profiles_.end() ? it->second.get()
                                                              : nullptr)
                           : profiles_.at(s.profile_id).get();
    d.Set("exit", ExitJson(p ? p->exit() : std::nullopt));
  }
  d.Set("install", (s.profile_id.empty() ? s.install
                                         : profiles_.at(s.profile_id)->install())
                       .ToDict());
  base::ListValue tab_ids;
  for (const auto& id : s.tab_ids) {
    tab_ids.Append(id);
  }
  d.Set("tab_ids", std::move(tab_ids));
  d.Set("created", ToJsTime(s.created));
  d.Set("last_active", ToJsTime(s.last_active));
  return d;
}

base::DictValue Engine::ProfileJson(const Profile& p) const {
  base::DictValue d;
  d.Set("id", p.id());
  d.Set("name", p.name());
  d.Set("temporary", p.temporary());
  d.Set("proxy", p.proxy() ? base::Value(p.proxy()->ToUrl(false)) : base::Value());
  d.Set("install", p.install().ToDict());
  if (const base::DictValue* from = p.imported_from()) {
    d.Set("imported_from", from->Clone());
  } else {
    d.Set("imported_from", base::Value());
  }
  d.Set("exit", ExitJson(p.exit()));
  return d;
}

base::DictValue Engine::Stats() const {
  int64_t browser = Footprint(getpid());
  int64_t renderer = 0, gpu = 0, other = 0;
  for (auto it = content::RenderProcessHost::AllHostsIterator(); !it.IsAtEnd();
       it.Advance()) {
    content::RenderProcessHost* host = it.GetCurrentValue();
    if (host->GetProcess().IsValid()) {
      renderer += Footprint(host->GetProcess().Pid());
    }
  }
  for (content::BrowserChildProcessHostIterator it; !it.Done(); ++it) {
    const content::ChildProcessData& data = it.GetData();
    content::BrowserChildProcessHost* host =
        content::BrowserChildProcessHost::FromID(data.GetChildProcessId());
    if (!host || !host->GetProcess().IsValid()) {
      continue;
    }
    const int64_t bytes = Footprint(host->GetProcess().Pid());
    (data.process_type == content::PROCESS_TYPE_GPU ? gpu : other) += bytes;
  }
  // base::Value has no int64; doubles hold byte counts exactly up to 2^53.
  base::DictValue memory;
  memory.Set("browser", static_cast<double>(browser));
  memory.Set("renderer", static_cast<double>(renderer));
  memory.Set("gpu", static_cast<double>(gpu));
  memory.Set("other", static_cast<double>(other));
  memory.Set("total", static_cast<double>(browser + renderer + gpu + other));
  base::DictValue stats;
  stats.Set("tabs", static_cast<int>(tabs_.size()));
  stats.Set("sessions", static_cast<int>(sessions_.size()));
  stats.Set("memory", std::move(memory));
  return stats;
}

void Engine::Touch(Session& session) {
  session.last_active = base::Time::Now();
  base::DictValue event;
  event.Set("type", "session.updated");
  event.Set("session", SessionJson(session));
  Emit(std::move(event));
}

void Engine::Emit(base::DictValue event) {
  for (Observer& observer : observers_) {
    observer.OnEvent(event);
  }
}

void Engine::EmitStats() {
  base::DictValue event;
  event.Set("type", "stats");
  event.Set("stats", Stats());
  Emit(std::move(event));
}

void Engine::AddObserver(Observer* observer) {
  observers_.AddObserver(observer);
  if (!stats_timer_.IsRunning()) {
    stats_timer_.Start(FROM_HERE, base::Seconds(5),
                       base::BindRepeating(&Engine::EmitStats,
                                           base::Unretained(this)));
    // Live tiles: a new thumbnail every ~2 s while someone is watching.
    thumb_timer_.Start(FROM_HERE, base::Seconds(2),
                       base::BindRepeating(&Engine::EmitThumbs,
                                           base::Unretained(this)));
  }
}

void Engine::RemoveObserver(Observer* observer) {
  observers_.RemoveObserver(observer);
  if (observers_.empty()) {
    stats_timer_.Stop();
    thumb_timer_.Stop();
  }
}

void Engine::EmitThumbs() {
  for (const auto& [id, tab] : tabs_) {
    OnTabThumbnailChanged(tab.get());
  }
}

Engine::Session* Engine::FindSession(const std::string& id) {
  auto it = sessions_.find(id);
  return it == sessions_.end() ? nullptr : &it->second;
}

Tab* Engine::FindTab(const std::string& id) {
  auto it = tabs_.find(id);
  return it == tabs_.end() ? nullptr : it->second.get();
}

}  // namespace tewaza
