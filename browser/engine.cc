#include "tewaza/browser/engine.h"

#include <algorithm>
#include <tuple>

#include "base/files/file_path.h"
#include "base/strings/utf_string_conversions.h"
#include "base/task/sequenced_task_runner.h"
#include "content/public/browser/navigation_controller.h"
#include "content/public/browser/page_navigator.h"
#include "content/public/browser/web_contents.h"
#include "tewaza/browser/app.h"
#include "tewaza/browser/dialogs.h"
#include "tewaza/browser/memory.h"
#include "tewaza/browser/profile.h"
#include "tewaza/browser/tools.h"
#include "tewaza/common/version.h"
#include "url/gurl.h"
#include "url/url_constants.h"

namespace tewaza {

namespace {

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

}  // namespace

Engine::Engine(Sessions* sessions) : sessions_(sessions) {}

Engine::~Engine() {
  stats_timer_.Stop();
  thumb_timer_.Stop();
  tabs_.clear();  // WebContents must go before their profiles.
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
  } else if (method == "tab.control") {
    result = TabControl(params);
  } else if (IsTool(method)) {
    Input(method, params, std::move(callback));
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
      {"tab.control", "tab, paused",
       "Pause the agent (the person at the window takes the page; input waits) "
       "or resume it."},
      // The tools (tools.cc) go here, with `tab` added to their params.
      {nullptr, nullptr, nullptr},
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
    if (!m.name) {
      for (base::Value& tool : ToolList()) {
        base::DictValue& d = tool.GetDict();
        const std::string params = *d.FindString("params");
        d.Set("params", params.empty() ? "tab" : "tab, " + params);
        list.Append(std::move(tool));
      }
      continue;
    }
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
  // The server adds its sessions and profiles (server/router.cc).
  base::ListValue tabs;
  for (const auto& id : sessions_->SessionIds()) {
    for (const auto& tab_id : TabIds(id)) {
      tabs.Append(tabs_.at(tab_id)->ToJson());
    }
  }
  base::ListValue shows;
  for (const auto& [id, showing] : showings_) {
    shows.Append(ShowJson(showing));
  }
  base::DictValue state;
  state.Set("shows", std::move(shows));
  state.Set("server", std::move(server));
  state.Set("tabs", std::move(tabs));
  state.Set("stats", Stats());
  return state;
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

Engine::Result Engine::TabList(const base::DictValue& params) {
  base::ListValue list;
  const std::string* session_id = params.FindString("session_id");
  for (const auto& id : sessions_->SessionIds()) {
    if (session_id && id != *session_id) {
      continue;
    }
    for (const auto& tab_id : TabIds(id)) {
      list.Append(tabs_.at(tab_id)->ToJson());
    }
  }
  return base::Value(std::move(list));
}

Engine::Result Engine::TabNew(const base::DictValue& params) {
  const std::string* session_id = params.FindString("session_id");
  if (!session_id || !sessions_->HasSession(*session_id)) {
    return base::unexpected(NotFound("session"));
  }
  const std::string* url_text = params.FindString("url");
  const GURL url = url_text ? ParseUserUrl(*url_text) : GURL(url::kAboutBlankURL);
  if (!url.is_valid()) {
    return base::unexpected(BadRequest("invalid url"));
  }
  std::string error;
  Profile* profile = sessions_->ProfileForNewTab(*session_id, &error);
  if (!profile) {
    return base::unexpected(Error{"failed", error});
  }
  content::WebContents::CreateParams create(profile);
  Tab* tab = AddTab(*session_id, content::WebContents::Create(create));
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
  base::DictValue args = params.Clone();
  args.Remove("tab");
  // What it's doing, for the person watching, while it does it.
  const std::string activity = DescribeInput(method, params);
  base::OnceClosure started;
  if (!activity.empty()) {
    started = base::BindOnce(
        [](base::WeakPtr<Engine> self, std::string tab_id, std::string activity) {
          if (Tab* tab = self ? self->FindTab(tab_id) : nullptr) {
            tab->SetActivity(activity);
          }
        },
        weak_factory_.GetWeakPtr(), *tab_id, activity);
  }
  CallTool(
      tab, method, std::move(args),
      base::BindOnce(
          [](base::WeakPtr<Engine> self, std::string tab_id, bool described,
             ResultCallback callback, ToolResult result) {
            if (Tab* tab = self && described ? self->FindTab(tab_id) : nullptr) {
              tab->SetActivity(std::string());
            }
            if (result.has_value()) {
              std::move(callback).Run(std::move(result).value());
              return;
            }
            // The server's own words for how to answer a dialog.
            std::string message = std::move(result.error().message);
            if (Tab* tab = self ? self->FindTab(tab_id) : nullptr;
                tab && tab->dialog() && result.error().code == "dialog") {
              message = DialogInTheWay(*tab->dialog(), "tab.dialog");
            }
            std::move(callback).Run(base::unexpected(
                Error{result.error().code, std::move(message)}));
          },
          weak_factory_.GetWeakPtr(), *tab_id, !activity.empty(),
          std::move(callback)),
      std::move(started));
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

Tab* Engine::AddTab(const std::string& session_id,
                    std::unique_ptr<content::WebContents> contents) {
  const std::string id = sessions_->NewId("t_");
  auto tab = std::make_unique<Tab>(this, id, session_id, std::move(contents));
  Tab* raw = tab.get();
  tabs_.emplace(id, std::move(tab));
  session_tabs_[session_id].push_back(id);
  base::DictValue event;
  event.Set("type", "tab.created");
  event.Set("tab", raw->ToJson());
  Emit(std::move(event));
  sessions_->OnTabsChanged(session_id);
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
  if (auto list = session_tabs_.find(session_id);
      list != session_tabs_.end()) {
    std::erase(list->second, tab_id);
    if (list->second.empty()) {
      session_tabs_.erase(list);
    }
  }
  sessions_->OnTabsChanged(session_id);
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
  showing.id = sessions_->NewId("s_");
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
  if (tab && TabIds(tab->session_id()).size() > 1) {
    CloseTabSoon(tab_id);
  }
}

content::WebContents* Engine::OnTabOpensUrl(
    Tab* opener,
    const content::OpenURLParams& params) {
  if (!sessions_->HasSession(opener->session_id())) {
    return nullptr;
  }
  content::WebContents::CreateParams create(
      opener->contents()->GetBrowserContext());
  Tab* tab =
      AddTab(opener->session_id(), content::WebContents::Create(create));
  tab->contents()->GetController().LoadURLWithParams(
      content::NavigationController::LoadURLParams(params));
  return tab->contents();
}

content::WebContents* Engine::OnTabOpensContents(
    Tab* opener,
    std::unique_ptr<content::WebContents> contents,
    const GURL& url,
    WindowOpenDisposition disposition,
    bool user_gesture) {
  if (!sessions_->HasSession(opener->session_id())) {
    return nullptr;
  }
  return AddTab(opener->session_id(), std::move(contents))->contents();
}

void Engine::OnTabChanged(Tab* tab) {
  sessions_->OnActive(tab->session_id());
  base::DictValue event;
  event.Set("type", "tab.updated");
  event.Set("tab", tab->ToJson());
  Emit(std::move(event));
}

void Engine::OnTabWantsClose(Tab* tab, Tab::CloseReason reason) {
  CloseTabSoon(tab->id());
}

void Engine::OnTabSuggestsClose(Tab* tab) {
  CloseTabIfNotAlone(tab->id());
}

void Engine::OnTabStoppedLoading(Tab* tab) {
  EmitThumb(tab);
}

void Engine::EmitThumb(Tab* tab) {
  base::DictValue event;
  event.Set("type", "tab.thumb");
  event.Set("id", tab->id());
  Emit(std::move(event));
}

void Engine::Quit() {
  // TODO(split): server.quit becomes the server's tewaza_app_quit.
  App::Get()->Quit();
}

// ---- json, events --------------------------------------------------------------

base::DictValue Engine::Stats() const {
  base::DictValue stats;
  stats.Set("tabs", static_cast<int>(tabs_.size()));
  stats.Set("sessions", static_cast<int>(sessions_->SessionIds().size()));
  stats.Set("memory", MemoryFootprint());
  return stats;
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
    EmitThumb(tab.get());
  }
}

std::vector<std::string> Engine::TabIds(const std::string& session_id) const {
  auto it = session_tabs_.find(session_id);
  return it == session_tabs_.end() ? std::vector<std::string>() : it->second;
}

void Engine::CloseSessionTabs(const std::string& session_id) {
  for (const auto& tab_id : TabIds(session_id)) {
    CloseTab(tab_id);
  }
}

void Engine::CloseProfileTabs(Profile* profile) {
  std::vector<std::string> doomed;
  for (const auto& [tab_id, tab] : tabs_) {
    if (tab->contents()->GetBrowserContext() == profile) {
      doomed.push_back(tab_id);
    }
  }
  for (const auto& tab_id : doomed) {
    CloseTab(tab_id);
  }
}

Tab* Engine::FindTab(const std::string& id) {
  auto it = tabs_.find(id);
  return it == tabs_.end() ? nullptr : it->second.get();
}

}  // namespace tewaza
