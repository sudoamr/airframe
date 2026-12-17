#include "airside/server/tabs.h"

#include <stdlib.h>

#include <algorithm>
#include <optional>
#include <tuple>
#include <vector>
#include <utility>

#include "base/base64.h"
#include "base/compiler_specific.h"
#include "base/containers/span.h"
#include "base/containers/to_vector.h"
#include "base/functional/bind.h"
#include "base/json/json_writer.h"
#include "base/logging.h"
#include "base/memory/ref_counted.h"
#include "base/task/sequenced_task_runner.h"
#include "base/strings/string_number_conversions.h"
#include "base/strings/string_util.h"
#include "base/strings/utf_string_conversions.h"
#include "base/time/time.h"
#include "airside/server/lib_json.h"
#include "airside/server/vector_shot.h"
#include "url/gurl.h"
#include "url/url_constants.h"

namespace airside::server {

namespace {

// "example.com" -> "https://example.com/"; anything with a scheme is kept.
GURL ParseUserUrl(const std::string& text) {
  GURL url(text);
  if (url.is_valid() && url.has_scheme()) {
    return url;
  }
  return GURL("https://" + text);
}

// A reply of the lib's (airframe_reply_cb), to a callback: the userdata is
// the callback, run once.
using ReplyCallback = base::OnceCallback<void(bool ok, std::string json)>;

void* NewReply(ReplyCallback callback) {
  return new ReplyCallback(std::move(callback));
}

void OnReply(void* userdata, bool ok, const char* json) {
  std::unique_ptr<ReplyCallback> callback(
      static_cast<ReplyCallback*>(userdata));
  std::move(*callback).Run(ok, json ? std::string(json) : std::string());
}

// The API's reply for a lib reply: its result, or its error.
Result ResultFrom(bool ok, const std::string& json) {
  if (!ok) {
    return base::unexpected(ErrorFromJson(json, "failed"));
  }
  std::optional<base::Value> value = ReadJson(json);
  return value ? std::move(*value) : base::Value(base::DictValue());
}

// An airframe_image_cb's userdata: the ImageCallback, run once.
void OnImage(void* userdata, const uint8_t* data, size_t len) {
  std::unique_ptr<ImageCallback> callback(
      static_cast<ImageCallback*>(userdata));
  if (!data || !len) {
    std::move(*callback).Run(std::nullopt);
    return;
  }
  // SAFETY: the lib hands `len` bytes at `data` for the call.
  std::move(*callback).Run(base::ToVector(UNSAFE_BUFFERS(base::span(data, len))));
}

// A reply that whichever comes first sends (the other finds it gone).
struct PendingReply : base::RefCounted<PendingReply> {
  ResultCallback callback;

 private:
  friend class base::RefCounted<PendingReply>;
  ~PendingReply() = default;
};

// The page sizes tab.set_viewport and tab.new's `viewport` take (DIP, CSS
// px at 100% zoom).
constexpr int kMinViewport = 100;
constexpr int kMaxViewport = 8192;

// Chrome's smallest window on a Mac, as a person can drag it
// (BrowserViewLayout::kMainBrowserContentsMinimumWidth, with the 4:3 of
// BrowserFrameViewMac::GetMinimumSize), outside.
constexpr int kChromeMinWidth = 500;
constexpr int kChromeMinHeight = 375;

// A `viewport` ({"width", "height"}), or why not.
base::expected<std::pair<int, int>, Error> ParseViewport(
    const base::DictValue& viewport) {
  const std::optional<int> width = viewport.FindInt("width");
  const std::optional<int> height = viewport.FindInt("height");
  if (!width || !height || *width < kMinViewport || *height < kMinViewport ||
      *width > kMaxViewport || *height > kMaxViewport) {
    return base::unexpected(BadRequest(
        "width and height: " + base::NumberToString(kMinViewport) + " to " +
        base::NumberToString(kMaxViewport) + " (CSS px)"));
  }
  return std::make_pair(*width, *height);
}

// The tab's TabState (airframe_tab_state).
base::DictValue LibState(airframe_tab_t* tab) {
  std::optional<base::Value> state = TakeJson(airframe_tab_state(tab));
  return state && state->is_dict() ? std::move(state->GetDict())
                                   : base::DictValue();
}

bool IsMenuKind(const std::string& kind) {
  return kind == "select" || kind == "context_menu";
}

bool IsDialogKind(const std::string& kind) {
  return kind != "permission" && kind != "popup" && !IsMenuKind(kind);
}

// What the API says when a dialog is in the way of input.
std::string DialogInTheWay(const std::string& kind) {
  return std::string("the page is showing ") +
         (kind == "alert" ? "an " : "a ") + kind +
         " dialog; answer it first (tab.dialog)";
}

// What the API says when a menu is in the way of input.
std::string MenuInTheWay(const std::string& kind) {
  return std::string("the page is showing ") +
         (kind == "select" ? "a <select>'s menu" : "a context menu") +
         "; pick an item or close it first (tab.menu)";
}

// A target as a person would name it: the selector, or "there".
std::string DescribeTarget(const std::string* target) {
  if (!target || target->empty()) {
    return std::string();
  }
  if (target->starts_with("@")) {
    return " " + *target;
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

// What an input command does, in a few words for the person watching.
std::string DescribeInput(const std::string& method,
                          const base::DictValue& params) {
  const std::string target = DescribeTarget(params.FindString("target"));
  if (method == "input.click") {
    const std::string* button = params.FindString("button");
    const int count = params.FindInt("count").value_or(1);
    return (button && *button == "right" ? "Right-clicking"
            : count >= 2                 ? "Double-clicking"
                                         : "Clicking") +
           target;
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
  if (method == "input.drop") {
    return "Dropping files" + target;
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

// A wait for a tab's page (Tabs::WaitForPage).
struct PageWait {
  std::string mode;  // "dom" or "load"
  int since = 0;     // TabState.navigations before
  base::TimeTicks grace_until;
  base::TimeTicks deadline;
  base::OnceCallback<void(bool navigated, bool timed_out)> done;
};

// How long a click or a key may take to start a navigation (the page's
// handlers run first): long enough for a link or a form, short enough not
// to slow down the clicks that don't navigate.
constexpr base::TimeDelta kNavigationGrace = base::Milliseconds(150);

}  // namespace

namespace {

// AIRSIDE_TEST_MEMORY_SAVER_S=<seconds>: Memory Saver's time, for tests.
std::optional<base::TimeDelta> MemorySaverTestTime() {
  int seconds = 0;
  const char* value = getenv("AIRSIDE_TEST_MEMORY_SAVER_S");
  if (value && base::StringToInt(value, &seconds) && seconds > 0) {
    return base::Seconds(seconds);
  }
  return std::nullopt;
}

base::TimeDelta MemorySaverCheckInterval() {
  std::optional<base::TimeDelta> test = MemorySaverTestTime();
  return test ? std::max(base::Seconds(1), *test / 4) : base::Seconds(3);
}

}  // namespace

struct Tabs::Tab {
  std::string id;
  std::string profile_id;
  raw_ptr<airframe_tab_t> handle = nullptr;
  // What the agent is doing ("Typing …"), and what the tool calls waiting
  // for the person to give the page back will do, by call.
  std::string activity;
  std::map<int, std::string> waiting;
  // As last seen: loading, the person has the page, the Tab JSON sent.
  bool loading = false;
  bool person = false;
  std::string json;
  // A person opened it (Desktop) and no agent's hand has come since: the
  // lib's tab is paused for them, and the API's `paused` (their own Pause)
  // stays false.
  bool person_opened = false;
  // The agent driving it, for people: the name the last agent to use input
  // on it gave (AgentName), or "".
  std::string agent;
  // The agent that opened it (Opener): with tab.new, or by its hand on the
  // page that opened it; "" for a person's tab.
  std::string opened_by;
  // The last agent whose hand was on it (Opener), for the tabs it opens.
  std::string acted_by;
  // Last broad gesture only: no key values, coordinates, URLs or event log.
  // Lives with the tab, not in the saved session. Coalesce bursts of input.
  std::string human_action;
  double human_at = 0;
  bool human_since_action = false;
  void HumanUsed(const char* kind) {
    human_action = kind;
    human_at = static_cast<double>(base::Time::Now().ToTimeT());
    human_since_action = true;
  }
  // An agent's navigations waiting for the person to give the page back.
  std::vector<base::OnceClosure> for_agent;
  // The server paused the lib's tab for an opened show (it wasn't paused);
  // the API's `paused` is the person's own.
  bool show_hold = false;
  // Who owns it (Claim): the client whose viewer's size the page follows,
  // or "". Only while the person has the page: when the agent takes it
  // back, no one owns it and no one is in line.
  std::string owner;
  // The clients in line for it (the owner too), oldest claim first, and
  // whether each took it or asked for it.
  std::vector<std::pair<std::string, bool>> claims;
  // The page size an agent set (tab.set_viewport, tab.new's `viewport`),
  // or none: its profile's window. It holds whenever no client owns the
  // tab; while one does, that client's viewer sets the size.
  std::optional<std::pair<int, int>> viewport;
  // Its viewers: while there are some, a client shows it (window_open).
  base::ObserverList<Watcher> watchers;
  // Run when the next viewer comes (tab.open_window's reply).
  std::vector<base::OnceClosure> on_watched;
  // tab.reload's callers, answered once the page has loaded again (or
  // didn't start loading); `reloads` counts reloads, for their timeouts.
  std::vector<ResultCallback> reload_waiters;
  bool reload_loading = false;
  int reloads = 0;
  // Calls waiting for its page to be ready (WaitForPage).
  std::vector<std::unique_ptr<PageWait>> page_waits;
  // The tab whose page opened it (a link to a new tab, a pop-up), and
  // whether it opened behind that one (a ⌘-click), as Chrome opens it.
  std::string opener;
  bool behind = false;
  // The tab its page opened last (tab.opened), and how many it opened.
  std::string opened;
  int opened_count = 0;
  // Saving it (tab_store.h): its history (base64) as last asked of the
  // lib, and whether it changed since (tab.history); its favicon (base64)
  // and the TabState favicon version it is of.
  std::string history;
  bool history_dirty = true;
  std::string favicon;
  int favicon_version = -1;
  // A restored tab's favicon from before the restart: shown until its
  // page has one again.
  std::vector<uint8_t> saved_favicon;
  std::string restored_url;
  // Memory Saver (CheckMemorySaver): when it was last used (a viewer came
  // or went, an agent's call), how often a viewer came back to it, its
  // title and favicon as last seen and whether they changed while no one
  // watched (since its page or a viewer came), and whether the last check
  // kept it.
  base::LiveTicks used = base::LiveTicks::Now();
  int revisits = 0;
  bool watched_once = false;
  std::string look;
  int look_navigations = -1;
  bool look_ready = false;
  bool updated_unwatched = false;
  bool kept = false;
  bool loaded = true;
  bool backgrounded = false;
  int in_flight = 0;  // Include tools with no activity label, e.g. tab.eval.
};

struct Tabs::Show {
  std::string id;
  std::string tab_id;
  std::string message;
  std::string state;  // "waiting", "opened", "done", "dismissed"
  double created = 0;
  std::vector<ResultCallback> waiters;
  // Its share link (shares.h), if it has one.
  std::optional<base::DictValue> link;
};

Tabs::Tabs(airframe_app_t* app,
           Profiles* profiles,
           Clients* clients,
           EmitCallback emit)
    : app_(app),
      profiles_(profiles),
      clients_(clients),
      emit_(std::move(emit)) {
  can_show_ = clients_->AnyCan(Clients::kShowTab);
  clients_observation_.Observe(clients_);
  std::optional<base::Value> tools = TakeJson(airframe_tools(app));
  if (tools && tools->is_list()) {
    tools_ = std::move(tools->GetList());
  }
  for (const base::Value& tool : tools_) {
    if (const std::string* name = tool.GetDict().FindString("name")) {
      tool_names_.insert(*name);
    }
  }
  boards_ = std::make_unique<Boards>(profiles_, this, emit_);
  memory_saver_timer_.Start(FROM_HERE, MemorySaverCheckInterval(),
                            base::BindRepeating(&Tabs::CheckMemorySaver,
                                                base::Unretained(this)));
}

Tabs::~Tabs() = default;

// ---- Memory Saver -------------------------------------------------------

void Tabs::Used(Tab& tab) {
  tab.used = base::LiveTicks::Now();
  tab.kept = false;
  if (std::exchange(tab.backgrounded, false)) {
    airframe_tab_set_background(tab.handle, false);
  }
}

void Tabs::CheckMemorySaver() {
  if (quitting_) {
    return;
  }
  const std::string& mode = profiles_->memory_saver();
  const auto test = MemorySaverTestTime();
  const bool adaptive = !test && (mode == "balanced" || mode == "maximum");
  const int hours = mode == "moderate" ? 6 : mode == "maximum" ? 2 : 4;
  const auto normal = test.value_or(base::Hours(hours));
  const auto now = base::LiveTicks::Now();
  std::vector<std::string> candidates;
  for (const auto& [id, tab] : tabs_) {
    // Disabling adaptive saving must also resume already hidden pages.
    if (!adaptive && tab->backgrounded) {
      Used(*tab);
    }
    if (mode == "off" || tab->kept || !tab->watchers.empty() ||
        tab->in_flight || !tab->waiting.empty() || !tab->activity.empty() ||
        !tab->page_waits.empty() || !tab->reload_waiters.empty() ||
        !tab->for_agent.empty() || !tab->on_watched.empty() || tab->show_hold ||
        tab->updated_unwatched ||
        tab->revisits > (mode == "moderate" ? 5 : 15)) {
      continue;
    }
    // Agent tabs and explicit pauses keep their original timeouts. Never
    // wake a restored or discarded page just to get its memory back.
    const bool personal = adaptive && tab->person_opened;
    const auto idle = now - tab->used;
    if (idle < (personal ? base::Seconds(5) : normal) || !tab->loaded) {
      continue;
    }
    if (personal && !tab->backgrounded) {
      if (!CanSleep(*tab)) {
        continue;
      }
      tab->backgrounded = airframe_tab_set_background(tab->handle, true);
      if (!tab->backgrounded) {
        tab->kept = true;
        continue;
      }
    }
    if (!personal || idle >= base::Seconds(mode == "maximum" ? 15 : 30)) {
      candidates.push_back(id);
    }
  }
  if (candidates.empty()) {
    return;
  }
  // Prefer keeping the JS heap warm when memory is cheap. Only sample the
  // process tree when there is actually something we could release.
  bool trim = mode == "maximum";
  if (adaptive && !trim && now >= next_memory_sample_) {
    const auto memory = TakeJson(airframe_app_memory(app_));
    trim =
        memory && memory->is_dict() &&
        memory->GetDict().FindDouble("total").value_or(0) > 512 * 1024 * 1024;
    // Once below budget, avoid continually polling all renderer processes.
    if (!trim) {
      next_memory_sample_ = now + base::Seconds(30);
    }
  }
  // Replacing WebContents tears down renderers. Bound the work per sweep,
  // retire the coldest first, and recheck eligibility after visibilitychange.
  std::ranges::sort(candidates, {},
                    [this](const auto& id) { return FindTab(id)->used; });
  int remaining = 8;
  for (const auto& id : candidates) {
    Tab* tab = FindTab(id);
    if (!tab ||
        (tab->backgrounded && !trim && now - tab->used < base::Minutes(15)) ||
        !CanSleep(*tab)) {
      continue;
    }
    tab->kept = true;
    if (const char* why = airframe_tab_discard(tab->handle)) {
      VLOG(1) << "Memory Saver keeps " << id << ": " << why;
    } else {
      tab->backgrounded = false;
      LOG(INFO) << "Memory Saver discarded " << id;
      Changed(*tab);
      if (--remaining == 0) {
        break;
      }
    }
  }
}

bool Tabs::CanSleep(const Tab& tab) const {
  const auto state = LibState(tab.handle);
  const auto* prompts = state.FindList("prompts");
  return state.FindBool("loaded").value_or(true) &&
         !state.FindBool("loading").value_or(false) &&
         !state.FindBool("fullscreen").value_or(false) &&
         (!prompts || prompts->empty());
}

// ---- Saved tabs ---------------------------------------------------------

void Tabs::Restore() {
  // The boards first: the tabs go back on theirs.
  boards_->Restore();
  for (const std::string& id : profiles_->Ids()) {
    const base::FilePath dir = profiles_->SavedDir(id);
    std::optional<base::ListValue> saved =
        dir.empty() ? std::nullopt : TabStore::Read(dir);
    if (!saved || saved->empty()) {
      continue;
    }
    // Their ids stay theirs, even while they can't come back.
    for (const base::Value& entry : *saved) {
      if (const std::string* tab_id =
              entry.is_dict() ? entry.GetDict().FindString("id") : nullptr) {
        profiles_->ReserveId(*tab_id);
      }
    }
    RestoreProfile(id);
  }
}

bool Tabs::RestoreProfile(const std::string& profile_id) {
  const base::FilePath dir = profiles_->SavedDir(profile_id);
  std::optional<base::ListValue> saved =
      dir.empty() ? std::nullopt : TabStore::Read(dir);
  if (!saved || saved->empty()) {
    unrestored_.erase(profile_id);
    return true;
  }
  std::string error;
  airframe_profile_t* profile =
      profiles_->ProfileForNewTab(profile_id, &error);
  if (!profile) {
    LOG(ERROR) << "airside: profile " << profile_id
               << "'s tabs can't come back yet: " << error;
    unrestored_.insert(profile_id);
    return false;
  }
  unrestored_.erase(profile_id);
  for (const base::Value& value : *saved) {
    const base::DictValue* entry = value.GetIfDict();
    const std::string* id = entry ? entry->FindString("id") : nullptr;
    if (!id || id->empty() || FindTab(*id)) {
      continue;
    }
    auto text = [&](const char* key) {
      const std::string* found = entry->FindString(key);
      return found ? *found : std::string();
    };
    // The page size an agent set, from the start.
    std::optional<std::pair<int, int>> viewport;
    if (const base::DictValue* size = entry->FindDict("viewport")) {
      if (auto parsed = ParseViewport(*size); parsed.has_value()) {
        viewport = *parsed;
      }
    }
    // Its history, not loaded until used; else (history this lib can't
    // read) its page, fresh.
    airframe_tab_t* handle = nullptr;
    std::optional<std::vector<uint8_t>> history =
        base::Base64Decode(text("history"));
    if (history && !history->empty()) {
      airframe_tab_config_t config = {};
      config.history = history->data();
      config.history_len = history->size();
      if (viewport) {
        config.page_width = viewport->first;
        config.page_height = viewport->second;
      }
      handle = airframe_tab_new(profile, &config);
    }
    const std::string url = text("url");
    if (!handle) {
      airframe_tab_config_t config = {};
      config.url = url.empty() ? nullptr : url.c_str();
      if (viewport) {
        config.page_width = viewport->first;
        config.page_height = viewport->second;
      }
      handle = airframe_tab_new(profile, &config);
    }
    if (!handle) {
      LOG(ERROR) << "airside: tab " << *id << " couldn't come back";
      continue;
    }
    std::string opener;
    bool behind = false;
    if (const base::DictValue* from = entry->FindDict("opener")) {
      const std::string* tab = from->FindString("tab");
      opener = tab ? *tab : std::string();
      behind = from->FindBool("behind").value_or(false);
    }
    Boards::Join join;
    join.restored = true;
    join.url = url;
    join.page_title = text("title");
    Tab& tab = AddTab(profile_id, handle, join, /*person=*/false, text("agent"),
                      text("opened_by"), /*owner=*/std::string(), opener,
                      behind, *id);
    tab.restored_url = url;
    tab.viewport = viewport;
    if (std::optional<std::vector<uint8_t>> favicon =
            base::Base64Decode(text("favicon"))) {
      tab.saved_favicon = std::move(*favicon);
    }
    // Whoever had the page has it again: a person's own tab, or one they
    // paused. No one owns it (no client is here yet).
    tab.person_opened = entry->FindBool("person_opened").value_or(false);
    if (tab.person_opened || entry->FindBool("paused").value_or(false)) {
      airframe_tab_set_paused(handle, true);
    }
    Changed(tab);
  }
  return true;
}

void Tabs::WillQuit() {
  if (quitting_) {
    return;
  }
  save_timer_.Stop();
  // Every saved profile with tabs, each with what its pages sent last.
  for (const std::string& id : profiles_->Ids()) {
    if (!profiles_->TabIds(id).empty()) {
      unsaved_.insert(id);
    }
  }
  for (auto& [id, tab] : tabs_) {
    tab->history_dirty = true;
  }
  SaveNow();
  boards_->WillQuit();
  quitting_ = true;
}

void Tabs::ScheduleSave(const std::string& profile_id) {
  if (quitting_ || unrestored_.contains(profile_id) ||
      profiles_->SavedDir(profile_id).empty()) {
    return;
  }
  unsaved_.insert(profile_id);
  // A crash loses a second or two at most (a page's own state comes
  // about once a second).
  if (!save_timer_.IsRunning()) {
    save_timer_.Start(FROM_HERE, base::Seconds(1),
                      base::BindOnce(&Tabs::SaveNow, base::Unretained(this)));
  }
}

void Tabs::SaveNow() {
  std::set<std::string> profiles = std::move(unsaved_);
  unsaved_.clear();
  for (const std::string& id : profiles) {
    const base::FilePath dir = profiles_->SavedDir(id);
    if (dir.empty() || unrestored_.contains(id)) {
      continue;
    }
    base::ListValue tabs;
    for (const std::string& tab_id : profiles_->TabIds(id)) {
      if (Tab* tab = FindTab(tab_id)) {
        tabs.Append(SavedTab(*tab));
      }
    }
    store_.Write(dir, std::move(tabs));
  }
}

base::DictValue Tabs::SavedTab(Tab& tab) {
  const base::DictValue state = LibState(tab.handle);
  if (tab.history_dirty || tab.history.empty()) {
    airframe_bytes_t bytes = airframe_tab_history(tab.handle);
    if (bytes.ptr && bytes.len) {
      // SAFETY: the lib returned `len` bytes at `ptr`.
      tab.history =
          base::Base64Encode(UNSAFE_BUFFERS(base::span(bytes.ptr, bytes.len)));
    }
    airframe_bytes_free(bytes);
    tab.history_dirty = false;
  }
  if (const base::DictValue* favicon = state.FindDict("favicon")) {
    const int version = favicon->FindInt("version").value_or(0);
    if (version != tab.favicon_version) {
      airframe_bytes_t png = airframe_tab_favicon(tab.handle);
      tab.favicon =
          png.ptr && png.len
              // SAFETY: the lib returned `len` bytes at `ptr`.
              ? base::Base64Encode(UNSAFE_BUFFERS(base::span(png.ptr, png.len)))
              : std::string();
      airframe_bytes_free(png);
      tab.favicon_version = version;
    }
  } else if (!tab.saved_favicon.empty()) {
    if (tab.favicon.empty()) {
      tab.favicon = base::Base64Encode(tab.saved_favicon);
    }
  } else {
    tab.favicon.clear();
    tab.favicon_version = -1;
  }
  auto text = [&](const char* key) {
    const std::string* value = state.FindString(key);
    return value ? *value : std::string();
  };
  base::DictValue d;
  d.Set("id", tab.id);
  d.Set("url", text("url"));
  d.Set("title", text("title"));
  d.Set("history", tab.history);
  if (!tab.favicon.empty()) {
    d.Set("favicon", tab.favicon);
  }
  if (!tab.agent.empty()) {
    d.Set("agent", tab.agent);
  }
  if (!tab.opened_by.empty()) {
    d.Set("opened_by", tab.opened_by);
  }
  if (!tab.opener.empty()) {
    d.Set("opener",
          base::DictValue().Set("tab", tab.opener).Set("behind", tab.behind));
  }
  // The person's own pause (not a show's hold, which doesn't come back).
  d.Set("paused", state.FindBool("paused").value_or(false) &&
                      !tab.show_hold && !tab.person_opened);
  d.Set("person_opened", tab.person_opened);
  if (tab.viewport) {
    d.Set("viewport", base::DictValue()
                          .Set("width", tab.viewport->first)
                          .Set("height", tab.viewport->second));
  }
  return d;
}

bool Tabs::Loaded(const Tab& tab) const {
  return LibState(tab.handle).FindBool("loaded").value_or(true);
}

void Tabs::LoadThen(Tab& tab, base::OnceClosure then) {
  const int since = LibState(tab.handle).FindInt("navigations").value_or(0);
  airframe_tab_load(tab.handle);
  WaitForPage(tab, "dom", since, base::Seconds(3), base::Seconds(30),
              base::BindOnce(
                  [](base::OnceClosure then, bool navigated, bool timed_out) {
                    std::move(then).Run();
                  },
                  std::move(then)));
}

// ---- Methods ------------------------------------------------------------

bool Tabs::Handles(const std::string& method) const {
  return method.starts_with("tab.") || method.starts_with("input.") ||
         method.starts_with("show.") || tool_names_.contains(method);
}

void Tabs::Call(const std::string& method,
                const base::DictValue& params,
                ResultCallback callback) {
  // An agent's call on a tab uses it (Memory Saver).
  if (method != "tab.list") {
    if (Tab* used = TabFrom(params, "tab")) {
      Used(*used);
    } else if (Tab* by_id = method.starts_with("tab.") ? TabFrom(params, "id")
                                                       : nullptr) {
      Used(*by_id);
    }
  }
  Result result =
      base::unexpected(Error{"unsupported", "unknown method " + method});
  if (method == "tab.list") {
    result = base::Value(
        TabList(params.FindString("profile"), params.FindString("id")));
  } else if (method == "tab.new") {
    TabNew(params, std::move(callback));
    return;
  } else if (method == "tab.move") {
    result = TabMove(params);
  } else if (method == "tab.close") {
    result = TabClose(params);
  } else if (method == "tab.navigate" || method == "tab.back" ||
             method == "tab.forward") {
    TabNavigate(method, params, std::move(callback));
    return;
  } else if (method == "tab.reload") {
    TabReload(params, std::move(callback));
    return;
  } else if (method == "tab.open_window" ||
             method == "tab.close_window") {
    TabWindow(params, method == "tab.open_window", std::move(callback));
    return;
  } else if (method == "tab.permission") {
    TabPermission(params, std::move(callback));
    return;
  } else if (method == "tab.open_popup") {
    TabOpenPopup(params, std::move(callback));
    return;
  } else if (method == "tab.passkey_qr") {
    // This method is not on the shared viewer's RPC allowlist. Never put
    // the ephemeral pairing payload in snapshots or event streams.
    const Tab* tab = TabFrom(params, "tab");
    const auto prompt = tab ? FindPrompt(*tab, "passkey") : std::nullopt;
    const auto id = params.FindInt("id");
    const std::string* qr = prompt && id && prompt->FindInt("id") == id
                                ? prompt->FindString("passkey_qr")
                                : nullptr;
    if (qr) {
      result = base::Value(*qr);
    } else {
      result = base::unexpected(NotFound("passkey QR code"));
    }
  } else if (method == "tab.dialog") {
    TabDialog(params, std::move(callback));
    return;
  } else if (method == "tab.menu") {
    TabMenu(params, std::move(callback));
    return;
  } else if (method == "tab.control") {
    result = TabControl(params);
  } else if (method == "tab.take") {
    Tab* tab = TabFrom(params, "tab");
    if (!tab) {
      result = base::unexpected(NotFound("tab"));
    } else if (ShowOpened(*tab)) {
      result = base::unexpected(
          Error{"paused", "a handoff is open; waiting for Done"});
    } else {
      tab->person_opened = false;
      airframe_tab_set_paused(tab->handle, false);
      AgentActs(*tab, params);
      result = base::Value(TabJson(*tab));
    }
  } else if (method == "tab.own" || method == "tab.disown") {
    result = TabOwn(params, method == "tab.own");
  } else if (method == "tab.go_to_page") {
    result = TabGoToPage(params);
  } else if (method == "tab.viewport" || method == "tab.set_viewport") {
    result = TabViewport(params, method == "tab.set_viewport");
  } else if (tool_names_.contains(method)) {
    Tool(method, params, std::move(callback));
    return;
  } else if (method == "tab.show") {
    TabShow(params, std::move(callback));
    return;
  } else if (method == "show.list") {
    result = base::Value(ShowList());
  } else if (method == "show.wait") {
    const std::string* id = params.FindString("id");
    WaitForShow(id ? *id : std::string(), std::move(callback));
    return;
  } else if (method == "show.open" || method == "show.done" ||
             method == "show.dismiss") {
    const std::string* id = params.FindString("id");
    const std::string state = method == "show.open"   ? "opened"
                              : method == "show.done" ? "done"
                                                      : "dismissed";
    result = ShowChange(id ? *id : std::string(), state);
  }
  std::move(callback).Run(std::move(result));
}

base::ListValue Tabs::ToolMethods() const {
  base::ListValue list;
  for (const base::Value& tool : tools_) {
    base::DictValue d = tool.GetDict().Clone();
    const std::string* params = d.FindString("params");
    const std::string given = params ? *params : std::string();
    std::string text = given.empty() ? "tab" : "tab, " + given;
    if (const std::string* name = d.FindString("name");
        name && name->starts_with("input.")) {
      // Who the agent is, for people (Tab.agent); and whether to wait for a
      // page it navigates to (as tab.navigate's wait).
      text += ", agent?, wait?, wait_ms?, queue?";
    }
    d.Set("params", text);
    list.Append(std::move(d));
  }
  return list;
}

base::ListValue Tabs::TabList(const std::string* profile_id,
                              const std::string* only) const {
  base::ListValue list;
  for (const auto& id : profiles_->Ids()) {
    if (profile_id && id != *profile_id) {
      continue;
    }
    for (const auto& tab_id : profiles_->TabIds(id)) {
      if (only && tab_id != *only) {
        continue;
      }
      if (const Tab* tab = FindTab(tab_id)) {
        list.Append(TabJson(*tab));
      }
    }
  }
  return list;
}

void Tabs::TabNew(const base::DictValue& params, ResultCallback callback) {
  // A closed tab's page, opened again: at its address.
  const std::string* page = params.FindString("page");
  if (page && page->empty()) {
    page = nullptr;
  }
  if (page && boards_->UrlOf(*page).empty()) {
    std::move(callback).Run(base::unexpected(NotFound("page")));
    return;
  }
  const std::string* url_text =
      page ? nullptr : params.FindString("url");
  const GURL url = page       ? GURL(boards_->UrlOf(*page))
                   : url_text ? ParseUserUrl(*url_text)
                              : GURL(url::kAboutBlankURL);
  if (!url.is_valid()) {
    std::move(callback).Run(base::unexpected(BadRequest("invalid url")));
    return;
  }
  // A person's tab (Desktop's New Tab) or an agent's (the default).
  const std::string* control = params.FindString("control");
  if (control && *control != "person" && *control != "agent") {
    std::move(callback).Run(
        base::unexpected(BadRequest("control: \"person\" or \"agent\"")));
    return;
  }
  const bool person = control && *control == "person";
  // A person's tab is theirs where they opened it: `client`, if it's
  // connected.
  std::string owner;
  if (const std::string* client = params.FindString("client");
      person && client && clients_->Has(*client)) {
    owner = *client;
  }
  const std::optional<std::string> wait = WaitMode(params, "none");
  if (!wait) {
    std::move(callback).Run(
        base::unexpected(BadRequest("wait: \"dom\", \"load\" or \"none\"")));
    return;
  }
  // The page this size from the start (as tab.set_viewport).
  std::optional<std::pair<int, int>> viewport;
  if (const base::Value* given = params.Find("viewport");
      given && !given->is_none()) {
    base::expected<std::pair<int, int>, Error> parsed =
        given->is_dict()
            ? ParseViewport(given->GetDict())
            : base::unexpected(BadRequest("viewport: {width, height}"));
    if (!parsed.has_value()) {
      std::move(callback).Run(base::unexpected(parsed.error()));
      return;
    }
    viewport = *parsed;
  }
  // Session membership is independent of the new tab’s container.
  Boards::Join join;
  join.cause = person ? "person" : "open";
  if (const std::string* session = params.FindString("session");
      session && !person) {
    // The agent's run: its tabs go on one board by themselves.
    join.session = base::TruncateUTF8ToByteSize(*session, 200);
  }
  base::Value profile;
  if (const base::Value* given = params.Find("profile")) {
    profile = given->Clone();
  }
  if (const std::string* board = params.FindString("board");
      board && !board->empty()) {
    if (!boards_->HasSession(*board)) {
      std::move(callback).Run(base::unexpected(NotFound("session")));
      return;
    }
    // Joining a session never chooses a container for the new tab.
    join.board = *board;
  } else if (const std::string* title = params.FindString("board_title")) {
    join.title = std::string(base::TrimWhitespaceASCII(*title, base::TRIM_ALL));
  }
  // Where it comes from, as the agent says: a page (or a tab's page now),
  // on whose board it goes. Or the page it is again (`page`), on its board.
  const std::string* from = params.FindString("from");
  if (from && from->empty()) {
    from = nullptr;
  }
  if (page && from) {
    std::move(callback).Run(
        base::unexpected(BadRequest("page or from, not both")));
    return;
  }
  if (page) {
    const std::string own = boards_->TabOfNode(*page);
    if (FindTab(own)) {
      std::move(callback).Run(base::unexpected(BadRequest(
          "page " + *page + " is open in tab " + own +
          " (tab.go_to_page)")));
      return;
    }
  }
  if (page || from) {
    const std::string node = page ? *page : boards_->ResolveFrom(*from);
    const std::string key = page ? "page" : "from";
    if (node.empty()) {
      std::move(callback).Run(base::unexpected(Error{
          "not_found", "from: no page " + *from +
                           " (a page's id, b_3.2, or a tab's, t_6)"}));
      return;
    }
    const std::string board = boards_->BoardOfNode(node);
    if (!join.board.empty() && join.board != boards_->SessionOf(board)) {
      std::move(callback).Run(base::unexpected(BadRequest(
          key + ": page " + node + " is on board " + board + ", not " +
          join.board)));
      return;
    }
    const std::string board_profile = boards_->ProfileOf(board);
    if (profile.is_none()) {
      profile = base::Value(board_profile);
    } else if (!profile.is_string() || profile.GetString() != board_profile) {
      std::move(callback).Run(base::unexpected(BadRequest(
          key + ": page " + node + " is in profile " + board_profile +
          ", not this one")));
      return;
    }
    (page ? join.page : join.from) = node;
    join.board = boards_->SessionOf(board);
    join.title.clear();
  }
  if (*wait != "none") {
    // The tab once its page is ready.
    callback = base::BindOnce(
        [](base::WeakPtr<Tabs> self, std::string mode, base::TimeDelta limit,
           ResultCallback callback, Result result) {
          const std::string* id = result.has_value() && result->is_dict()
                                      ? result->GetDict().FindString("id")
                                      : nullptr;
          Tab* tab = self && id ? self->FindTab(*id) : nullptr;
          if (!tab) {
            std::move(callback).Run(std::move(result));
            return;
          }
          self->WaitForPage(
              *tab, mode, 0, base::Seconds(3), limit,
              base::BindOnce(
                  [](base::WeakPtr<Tabs> self, std::string id,
                     ResultCallback callback, bool navigated, bool timed_out) {
                    const Tab* tab = self ? self->FindTab(id) : nullptr;
                    if (!tab) {
                      std::move(callback).Run(
                          base::unexpected(Error{"closed", "the tab closed"}));
                      return;
                    }
                    base::DictValue json = self->TabJson(*tab);
                    if (timed_out) {
                      json.Set("timed_out", true);
                    }
                    std::move(callback).Run(base::Value(std::move(json)));
                  },
                  self, tab->id, std::move(callback)));
        },
        weak_factory_.GetWeakPtr(), *wait, WaitLimit(params),
        std::move(callback));
  }
  profiles_->Resolve(
      profile.is_none() ? nullptr : &profile,
      base::BindOnce(&Tabs::OnTabProfile, weak_factory_.GetWeakPtr(),
                     url.spec(), std::move(join), person,
                     person ? std::string() : AgentName(params),
                     person ? std::string() : Opener(params),
                     std::move(owner), viewport, std::move(callback)));
}

void Tabs::OnTabProfile(std::string url,
                        Boards::Join join,
                        bool person,
                        std::string agent,
                        std::string opened_by,
                        std::string owner,
                        std::optional<std::pair<int, int>> viewport,
                        ResultCallback callback,
                        base::expected<std::string, Error> profile_id,
                        bool made) {
  if (!profile_id.has_value()) {
    std::move(callback).Run(base::unexpected(profile_id.error()));
    return;
  }
  if (!join.board.empty() && !boards_->HasSession(join.board)) {
    if (made) {
      profiles_->DropIfUnused(*profile_id);
    }
    std::move(callback).Run(base::unexpected(NotFound("session")));
    return;
  }
  if (unrestored_.contains(*profile_id)) {
    // Its saved tabs first, if it opens now.
    RestoreProfile(*profile_id);
  }
  std::string error;
  airframe_profile_t* profile =
      profiles_->ProfileForNewTab(*profile_id, &error);
  airframe_tab_t* handle = nullptr;
  if (profile) {
    airframe_tab_config_t config = {};
    config.url = url.c_str();
    if (viewport) {
      config.page_width = viewport->first;
      config.page_height = viewport->second;
    }
    handle = airframe_tab_new(profile, &config);
    if (!handle) {
      error = "the profile is closing";
    }
  }
  if (!handle) {
    if (made) {
      profiles_->DropIfUnused(*profile_id);  // made for this tab alone
    }
    std::move(callback).Run(base::unexpected(Error{"failed", error}));
    return;
  }
  Tab& tab =
      AddTab(*profile_id, handle, join, person, agent, opened_by, owner);
  if (!person && join.from.empty() && join.page.empty() &&
      join.opener.empty()) {
    FindFrom(tab.id, url);
  }
  if (viewport) {
    tab.viewport = viewport;
    Changed(tab);
  }
  std::move(callback).Run(base::Value(TabJson(tab)));
}

Result Tabs::TabMove(const base::DictValue& params) {
  Tab* tab = TabFrom(params, "id");
  if (!tab) {
    return base::unexpected(NotFound("tab"));
  }
  const std::optional<int> index = params.FindInt("index");
  if (!index) {
    return base::unexpected(BadRequest("index: where in its profile's tabs"));
  }
  profiles_->MoveTab(tab->profile_id, tab->id, *index);
  ScheduleSave(tab->profile_id);
  return base::Value(TabJson(*tab));
}

Result Tabs::TabClose(const base::DictValue& params) {
  Tab* tab = TabFrom(params, "id");
  if (!tab) {
    return base::unexpected(NotFound("tab"));
  }
  CloseTab(tab->id);
  return base::Value(base::DictValue());
}

void Tabs::TabNavigate(const std::string& method,
                       const base::DictValue& params,
                       ResultCallback callback) {
  Tab* tab = TabFrom(params, "id");
  if (!tab) {
    std::move(callback).Run(base::unexpected(NotFound("tab")));
    return;
  }
  if (const std::string* page = params.FindString("page");
      method == "tab.navigate" && page) {
    // Back to a page of its board.
    if (boards_->UrlOf(*page).empty() ||
        boards_->BoardOfNode(*page) != boards_->BoardOf(tab->id)) {
      std::move(callback).Run(base::unexpected(Error{
          "not_found", "page " + *page + " isn't on this tab's board (" +
                           boards_->BoardOf(tab->id) + ")"}));
      return;
    }
  } else if (method == "tab.navigate") {
    const std::string* url_text = params.FindString("url");
    if (!url_text) {
      std::move(callback).Run(
          base::unexpected(BadRequest("url (or page) is required")));
      return;
    }
    if (!ParseUserUrl(*url_text).is_valid()) {
      std::move(callback).Run(base::unexpected(BadRequest("invalid url")));
      return;
    }
  }
  if (!WaitMode(params, "none")) {
    std::move(callback).Run(
        base::unexpected(BadRequest("wait: \"dom\", \"load\" or \"none\"")));
    return;
  }
  // tab.navigate's from: the page the next one comes from, on the tab's
  // board (checked now; said when it goes).
  if (const std::string* from = params.FindString("from");
      method == "tab.navigate" && from && !from->empty()) {
    const std::string node = boards_->ResolveFrom(*from);
    if (node.empty()) {
      std::move(callback).Run(base::unexpected(Error{
          "not_found", "from: no page " + *from +
                           " (a page's id, b_3.2, or a tab's, t_6)"}));
      return;
    }
    if (boards_->BoardOfNode(node) != boards_->BoardOf(tab->id)) {
      std::move(callback).Run(base::unexpected(BadRequest(
          "from: page " + node + " is on board " +
          boards_->BoardOfNode(node) + "; this tab is on " +
          boards_->BoardOf(tab->id))));
      return;
    }
  }
  if (!Opener(params).empty()) {
    if (RejectPaused(*tab, params, callback)) {
      return;
    }
    // An agent's hand, as input: it drives the tab, and waits while the
    // person has the page.
    AgentActs(*tab, params);
    if (PersonHasPage(*tab)) {
      tab->for_agent.push_back(base::BindOnce(
          &Tabs::Navigate, weak_factory_.GetWeakPtr(), tab->id, method,
          params.Clone(), std::move(callback)));
      return;
    }
  }
  Navigate(tab->id, method, params.Clone(), std::move(callback));
}

void Tabs::Navigate(std::string tab_id,
                    std::string method,
                    base::DictValue params,
                    ResultCallback callback) {
  Tab* tab = FindTab(tab_id);
  if (!tab) {
    std::move(callback).Run(
        base::unexpected(Error{"closed", "the tab closed"}));
    return;
  }
  if (!Opener(params).empty()) {
    boards_->TabUsed(tab->id);  // an agent sends it somewhere
  }
  const base::DictValue state = LibState(tab->handle);
  const int since = state.FindInt("navigations").value_or(0);
  std::string activity;
  if (const std::string* page = params.FindString("page");
      method == "tab.navigate" && page) {
    // An earlier page of the board: the tab's own, through its history
    // (as Back), so what comes next branches from it; another tab's, its
    // address here, beside it on the board.
    boards_->Leaving(tab->id);
    const std::string url = boards_->UrlOf(*page);
    bool went = false;
    if (boards_->TabOfNode(*page) == tab->id) {
      boards_->ExpectPage(tab->id, *page);
      for (int entry : boards_->EntriesOf(*page)) {
        if (airframe_tab_go_to_entry(tab->handle, entry)) {
          boards_->ExpectCause(tab->id, "back");
          went = true;
          break;
        }
      }
    } else {
      boards_->ExpectFrom(tab->id, boards_->ParentOf(*page));
    }
    if (!went) {
      boards_->ExpectCause(tab->id, "go");
      airframe_tab_navigate(tab->handle, url.c_str());
    }
    const GURL gurl(url);
    activity = "Going back to " +
               (gurl.has_host() ? std::string(gurl.host()) : url);
  } else if (method == "tab.navigate") {
    const GURL url = ParseUserUrl(*params.FindString("url"));
    boards_->Leaving(tab->id);
    boards_->ExpectCause(tab->id, Opener(params).empty() ? "person" : "go");
    if (const std::string* from = params.FindString("from")) {
      boards_->ExpectFrom(tab->id, boards_->ResolveFrom(*from));
    }
    if (!airframe_tab_navigate(tab->handle, url.spec().c_str())) {
      std::move(callback).Run(base::unexpected(BadRequest("invalid url")));
      return;
    }
    activity = "Going to " +
               (url.has_host() ? std::string(url.host()) : url.spec());
  } else {
    // As the toolbar's Back and Forward, when they're enabled.
    const bool back = method == "tab.back";
    if (!state.FindBool(back ? "can_go_back" : "can_go_forward")
             .value_or(false)) {
      std::move(callback).Run(base::unexpected(
          Error{"not_found", back ? "there's no page to go back to"
                                  : "there's no page to go forward to"}));
      return;
    }
    boards_->Leaving(tab->id);
    boards_->ExpectCause(tab->id, back ? "back" : "forward");
    airframe_tab_go(tab->handle,
                    back ? AIRFRAME_NAV_BACK : AIRFRAME_NAV_FORWARD);
    activity = back ? "Going back" : "Going forward";
  }
  const std::string wait = *WaitMode(params, "none");
  if (wait == "none") {
    std::move(callback).Run(base::Value(TabJson(*tab)));
    return;
  }
  const bool agent = !Opener(params).empty();
  if (agent) {
    SetActivity(*tab, activity);
  }
  // Back and forward within one document (a fragment, pushState) start
  // no new page: don't wait long for one.
  const base::TimeDelta grace =
      method == "tab.navigate" ? base::Seconds(3) : base::Seconds(1);
  WaitForPage(*tab, wait, since, grace, WaitLimit(params),
              base::BindOnce(
                  [](base::WeakPtr<Tabs> self, std::string id, bool agent,
                     ResultCallback callback, bool navigated, bool timed_out) {
                    Tab* tab = self ? self->FindTab(id) : nullptr;
                    if (!tab) {
                      std::move(callback).Run(
                          base::unexpected(Error{"closed", "the tab closed"}));
                      return;
                    }
                    if (agent) {
                      self->SetActivity(*tab, std::string());
                    }
                    base::DictValue json = self->TabJson(*tab);
                    if (timed_out) {
                      json.Set("timed_out", true);
                    }
                    std::move(callback).Run(base::Value(std::move(json)));
                  },
                  weak_factory_.GetWeakPtr(), tab->id, agent,
                  std::move(callback)));
}

// static
std::optional<std::string> Tabs::WaitMode(const base::DictValue& params,
                                          const char* fallback) {
  const std::string* wait = params.FindString("wait");
  const std::string mode = wait ? *wait : fallback;
  if (mode != "dom" && mode != "load" && mode != "none") {
    return std::nullopt;
  }
  return mode;
}

// static
base::TimeDelta Tabs::WaitLimit(const base::DictValue& params) {
  return base::Milliseconds(
      std::clamp(params.FindInt("wait_ms").value_or(30000), 0, 600000));
}

void Tabs::WaitForPage(Tab& tab,
                       const std::string& mode,
                       int since,
                       base::TimeDelta grace,
                       base::TimeDelta limit,
                       PageDone done) {
  auto wait = std::make_unique<PageWait>();
  const base::TimeTicks now = base::TimeTicks::Now();
  wait->mode = mode;
  wait->since = since;
  wait->grace_until = now + grace;
  wait->deadline = now + std::max(limit, grace);
  wait->done = std::move(done);
  tab.page_waits.push_back(std::move(wait));
  // Looked at again on every tab.updated, and when its times are up.
  for (const base::TimeDelta delay : {grace, std::max(limit, grace)}) {
    base::SequencedTaskRunner::GetCurrentDefault()->PostDelayedTask(
        FROM_HERE,
        base::BindOnce(&Tabs::CheckPageWaits, weak_factory_.GetWeakPtr(),
                       tab.id),
        delay + base::Milliseconds(1));
  }
  CheckPageWaits(tab.id);
}

void Tabs::CheckPageWaits(const std::string& tab_id) {
  Tab* tab = FindTab(tab_id);
  if (!tab || tab->page_waits.empty()) {
    return;
  }
  const base::DictValue state = LibState(tab->handle);
  const int navigations = state.FindInt("navigations").value_or(0);
  const bool navigating = state.FindBool("navigating").value_or(false);
  const bool dom_ready = state.FindBool("dom_ready").value_or(false);
  const bool loading = state.FindBool("loading").value_or(false);
  bool dialog = false;
  if (const base::ListValue* prompts = state.FindList("prompts")) {
    for (const base::Value& prompt : *prompts) {
      const std::string* kind = prompt.GetDict().FindString("kind");
      dialog = dialog || (kind && IsDialogKind(*kind));
    }
  }
  const base::TimeTicks now = base::TimeTicks::Now();
  struct Done {
    PageDone done;
    bool navigated;
    bool timed_out;
  };
  std::vector<Done> finished;
  for (auto it = tab->page_waits.begin(); it != tab->page_waits.end();) {
    PageWait& wait = **it;
    const bool started = navigations > wait.since;
    const bool ready =
        !navigating && (wait.mode == "load" ? !loading : dom_ready);
    bool finish = false;
    bool timed_out = false;
    if (dialog) {
      finish = true;  // a person's answer comes first
    } else if (!started) {
      finish = now >= wait.grace_until;
    } else if (ready) {
      finish = true;
    } else if (now >= wait.deadline) {
      finish = true;
      timed_out = true;
    }
    if (!finish) {
      ++it;
      continue;
    }
    finished.push_back({std::move(wait.done), started, timed_out});
    it = tab->page_waits.erase(it);
  }
  for (Done& done : finished) {
    std::move(done.done).Run(done.navigated, done.timed_out);
  }
}

void Tabs::TabReload(const base::DictValue& params, ResultCallback callback) {
  Tab* tab = TabFrom(params, "id");
  if (!tab) {
    std::move(callback).Run(base::unexpected(NotFound("tab")));
    return;
  }
  if (RejectPaused(*tab, params, callback)) {
    return;
  }
  if (!Opener(params).empty()) {
    AgentActs(*tab, params);
  }
  // As the toolbar's Reload ("Confirm Form Resubmission" after a POST); a
  // restored tab that hasn't loaded loads (as Chrome's would, shown).
  if (Loaded(*tab)) {
    airframe_tab_go(tab->handle, AIRFRAME_NAV_RELOAD);
  } else {
    airframe_tab_load(tab->handle);
  }
  tab->reload_waiters.push_back(std::move(callback));
  tab->reload_loading = false;
  const int reload = ++tab->reloads;
  // A page that doesn't start loading (a dialog asks first...) answers soon;
  // one that never finishes, after a while.
  for (const base::TimeDelta delay : {base::Seconds(3), base::Seconds(60)}) {
    base::SequencedTaskRunner::GetCurrentDefault()->PostDelayedTask(
        FROM_HERE,
        base::BindOnce(
            [](base::WeakPtr<Tabs> self, std::string id, int reload,
               bool started_only) {
              Tab* t = self ? self->FindTab(id) : nullptr;
              if (t && t->reloads == reload &&
                  (!started_only || !t->reload_loading)) {
                self->Reloaded(*t);
              }
            },
            weak_factory_.GetWeakPtr(), tab->id, reload,
            delay == base::Seconds(3)),
        delay);
  }
}

void Tabs::Reloaded(Tab& tab) {
  std::vector<ResultCallback> waiters = std::move(tab.reload_waiters);
  tab.reload_waiters.clear();
  for (ResultCallback& waiter : waiters) {
    std::move(waiter).Run(base::Value(TabJson(tab)));
  }
}

void Tabs::TabWindow(const base::DictValue& params,
                     bool open,
                     ResultCallback callback) {
  Tab* tab = TabFrom(params, "id");
  if (!tab) {
    std::move(callback).Run(base::unexpected(NotFound("tab")));
    return;
  }
  if (!open) {
    Hide(*tab);
    // Its viewers are ending (they go soon): what the tab will be.
    base::DictValue json = TabJson(*tab);
    json.Set("window_open", false);
    std::move(callback).Run(base::Value(std::move(json)));
    return;
  }
  AskToShow(*tab, base::BindOnce(&Tabs::OnShown, weak_factory_.GetWeakPtr(),
                                 tab->id, std::move(callback)));
}

void Tabs::OnShown(std::string tab_id,
                   ResultCallback callback,
                   Result result) {
  Tab* tab = FindTab(tab_id);
  if (!tab) {
    std::move(callback).Run(base::unexpected(NotFound("tab")));
    return;
  }
  if (!result.has_value()) {
    std::move(callback).Run(std::move(result));
    return;
  }
  // The client opened its window; the reply waits for its viewer to connect
  // (a few seconds at most), so it says window_open.
  auto pending = base::MakeRefCounted<PendingReply>();
  pending->callback = std::move(callback);
  auto reply = base::BindRepeating(
      [](base::WeakPtr<Tabs> self, std::string tab_id,
         scoped_refptr<PendingReply> pending) {
        if (!pending->callback) {
          return;
        }
        const Tab* tab = self ? self->FindTab(tab_id) : nullptr;
        std::move(pending->callback)
            .Run(tab ? Result(base::Value(self->TabJson(*tab)))
                     : Result(base::unexpected(NotFound("tab"))));
      },
      weak_factory_.GetWeakPtr(), tab_id, pending);
  if (!tab->watchers.empty()) {
    reply.Run();
    return;
  }
  tab->on_watched.push_back(reply);
  base::SequencedTaskRunner::GetCurrentDefault()->PostDelayedTask(
      FROM_HERE, reply, base::Seconds(5));
}

void Tabs::AskToShow(const Tab& tab, ResultCallback callback) {
  if (!tab.watchers.empty()) {
    std::move(callback).Run(base::Value(base::DictValue()));
    return;
  }
  const std::optional<std::string> client = clients_->Pick(Clients::kShowTab);
  if (!client) {
    std::move(callback).Run(base::unexpected(
        Error{"client_unavailable",
              "no client can show a tab (Airside isn't connected)"}));
    return;
  }
  clients_->Ask(*client, Clients::kShowTab,
                base::DictValue().Set("tab_id", tab.id), base::Seconds(10),
                std::move(callback));
}

void Tabs::Hide(Tab& tab) {
  for (Watcher& watcher : tab.watchers) {
    watcher.OnTabHide();
  }
}

bool Tabs::RejectPaused(const Tab& tab,
                        const base::DictValue& params,
                        ResultCallback& callback) const {
  if (params.FindBool("queue").value_or(true)) {
    return false;
  }
  const bool handoff = ShowOpened(tab);
  if (!handoff && (tab.person_opened || !PersonHasPage(tab))) {
    return false;
  }
  std::move(callback).Run(base::unexpected(Error{
      "paused",
      handoff ? "a handoff is open; waiting for Done"
              : "user has the tab; take it and read with airside take -t " +
                    tab.id}));
  return true;
}

Result Tabs::TabControl(const base::DictValue& params) {
  Tab* tab = TabFrom(params, "tab");
  if (!tab) {
    return base::unexpected(NotFound("tab"));
  }
  const std::optional<bool> paused = params.FindBool("paused");
  if (!paused) {
    return base::unexpected(
        BadRequest("paused: true (the person takes the page) or false"));
  }
  if (*paused) {
    tab->HumanUsed("pause");
  }
  // The person's own pause now, or the agent's page.
  tab->person_opened = false;
  if (ShowOpened(*tab)) {
    // The show keeps the page the person's; this is what they'll have
    // after it.
    tab->show_hold = !*paused;
  } else {
    airframe_tab_set_paused(tab->handle, *paused);
  }
  Changed(*tab);
  return base::Value(TabJson(*tab));
}

Result Tabs::TabOwn(const base::DictValue& params, bool own) {
  Tab* tab = TabFrom(params, "tab");
  if (!tab) {
    return base::unexpected(NotFound("tab"));
  }
  // The client: by id or label; else the person's Airside (the latest
  // client that can show a tab).
  std::optional<std::string> client;
  if (const std::string* given = params.FindString("client")) {
    client = clients_->Resolve(*given);
    if (!client) {
      return base::unexpected(NotFound("client"));
    }
  } else {
    client = clients_->Pick(Clients::kShowTab);
    if (!client) {
      return base::unexpected(
          Error{"client_unavailable",
                "no client to own the tab: give client (Airside isn't "
                "connected)"});
    }
  }
  if (!own) {
    Unclaim(*tab, *client);
  } else {
    const std::string* mode = params.FindString("mode");
    if (mode && *mode != "take" && *mode != "request") {
      return base::unexpected(BadRequest("mode: \"take\" or \"request\""));
    }
    if (!mode || *mode == "take") {
      tab->HumanUsed("take");
    }
    Claim(*tab, *client, !mode || *mode == "take");
  }
  Changed(*tab);
  return base::Value(TabJson(*tab));
}

Result Tabs::TabGoToPage(const base::DictValue& params) {
  Tab* tab = TabFrom(params, "tab");
  const std::string* page = params.FindString("page");
  if (!tab || !page || boards_->BoardOf(tab->id).empty() ||
      boards_->UrlOf(*page).empty()) {
    return base::unexpected(NotFound(!tab ? "tab" : "page"));
  }
  tab->HumanUsed("navigate");
  // A person's, as the toolbar's Back and Forward: their client takes the
  // tab, and the agent's input waits.
  if (const std::string* client = params.FindString("client");
      client && clients_->Has(*client)) {
    Claim(*tab, *client, /*take=*/true);
  } else if (!PersonHasPage(*tab)) {
    tab->person_opened = false;
    airframe_tab_set_paused(tab->handle, true);
  }
  boards_->Leaving(tab->id);
  boards_->ExpectPage(tab->id, *page);
  bool went = false;
  for (int entry : boards_->EntriesOf(*page)) {
    if (airframe_tab_go_to_entry(tab->handle, entry)) {
      boards_->ExpectCause(tab->id, "back");
      went = true;
      break;
    }
  }
  if (!went) {
    // Its history doesn't reach it (a restart cut it): its address.
    boards_->ExpectCause(tab->id, "person");
    airframe_tab_navigate(tab->handle, boards_->UrlOf(*page).c_str());
  }
  Changed(*tab);
  return base::Value(TabJson(*tab));
}

Result Tabs::TabViewport(const base::DictValue& params, bool set) {
  Tab* tab = TabFrom(params, "tab");
  if (!tab) {
    return base::unexpected(NotFound("tab"));
  }
  if (set) {
    if (params.FindBool("reset").value_or(false)) {
      // Its profile's window again (now, unless a client owns the tab).
      tab->viewport.reset();
      if (tab->owner.empty()) {
        airframe_tab_set_page_size(tab->handle, 0, 0);
      }
    } else {
      auto parsed = ParseViewport(params);
      if (!parsed.has_value()) {
        return base::unexpected(Error{
            parsed.error().code, parsed.error().message + ", or reset: true"});
      }
      tab->viewport = *parsed;
      ApplyViewport(*tab);
    }
    Changed(*tab);
  }
  return base::Value(ViewportJson(*tab));
}

void Tabs::ApplyViewport(Tab& tab) {
  // While a client owns the tab its viewer sets the size (tab_stream.cc,
  // FollowPane); the lib ignores it while the page is fullscreen.
  if (tab.viewport && tab.owner.empty()) {
    airframe_tab_set_page_size(tab.handle, tab.viewport->first,
                               tab.viewport->second);
  }
}

base::DictValue Tabs::ViewportJson(const Tab& tab) const {
  const base::DictValue state = LibState(tab.handle);
  const base::DictValue* viewport = state.FindDict("viewport");
  const base::DictValue* window = state.FindDict("window");
  base::DictValue d;
  d.Set("width", viewport ? viewport->FindInt("width").value_or(0) : 0);
  d.Set("height", viewport ? viewport->FindInt("height").value_or(0) : 0);
  base::DictValue frame;
  int top_inset = 0;
  if (window) {
    frame.Set("x", window->FindInt("x").value_or(0));
    frame.Set("y", window->FindInt("y").value_or(0));
    frame.Set("width", window->FindInt("width").value_or(0));
    frame.Set("height", window->FindInt("height").value_or(0));
    top_inset = window->FindInt("top_inset").value_or(0);
  }
  d.Set("window", std::move(frame));
  const airframe_rect_t work = airframe_work_area(app_);
  d.Set("work_area", base::DictValue()
                         .Set("x", work.x)
                         .Set("y", work.y)
                         .Set("width", work.width)
                         .Set("height", work.height));
  const bool fullscreen = state.FindBool("fullscreen").value_or(false);
  if (fullscreen) {
    d.Set("fullscreen", true);
  }
  if (!tab.viewport) {
    d.Set("set", base::Value());
    return d;
  }
  const auto [width, height] = *tab.viewport;
  d.Set("set", base::DictValue().Set("width", width).Set("height", height));
  if (!tab.owner.empty()) {
    d.Set("owner", base::DictValue()
                       .Set("client", tab.owner)
                       .Set("label", clients_->LabelOf(tab.owner)));
  }
  // What a page could make of it, as Chrome's window on this screen.
  if (fullscreen || top_inset == 0) {
    top_inset = airframe_chrome_top_inset();
  }
  base::ListValue warnings;
  const std::string size_text =
      base::NumberToString(width) + "x" + base::NumberToString(height);
  if (width < kChromeMinWidth || height + top_inset < kChromeMinHeight) {
    warnings.Append(
        size_text + " is smaller than a person can make Chrome's window on a "
        "Mac (a page of " + base::NumberToString(kChromeMinWidth) + "x" +
        base::NumberToString(kChromeMinHeight - top_inset) +
        "): only a script resizing the window gets there, so a site could "
        "take it for automation");
  }
  if (work.width > 0 && width > work.width) {
    warnings.Append(
        size_text + " is wider than the screen's work area (" +
        base::NumberToString(work.width) +
        "): Chrome's window runs past the screen's edge, as only a script "
        "makes it, so a site could take it for automation");
  }
  if (work.height > 0 && height + top_inset > work.height) {
    warnings.Append(
        "macOS keeps Chrome's window within the screen's work area, so the "
        "page is at most " +
        base::NumberToString(work.height - top_inset) + " tall here, not " +
        base::NumberToString(height));
  }
  if (!warnings.empty()) {
    d.Set("warnings", std::move(warnings));
  }
  return d;
}

void Tabs::Claim(Tab& tab, const std::string& client, bool take) {
  std::erase_if(tab.claims,
                [&](const auto& claim) { return claim.first == client; });
  tab.claims.emplace_back(client, take);
  if (!take && !tab.owner.empty()) {
    return;  // in line
  }
  if (!PersonHasPage(tab)) {
    // The person takes the page, as Pause does: the agent's input waits.
    tab.person_opened = false;
    airframe_tab_set_paused(tab.handle, true);
  }
  tab.owner = client;
}

void Tabs::Unclaim(Tab& tab, const std::string& client) {
  std::erase_if(tab.claims,
                [&](const auto& claim) { return claim.first == client; });
  if (tab.owner != client) {
    return;
  }
  // The latest that took it, else the latest that asked.
  tab.owner.clear();
  for (const bool take : {true, false}) {
    for (auto it = tab.claims.rbegin();
         it != tab.claims.rend() && tab.owner.empty(); ++it) {
      if (it->second == take) {
        tab.owner = it->first;
      }
    }
  }
}

// ---- Prompts ------------------------------------------------------------

std::optional<base::DictValue> Tabs::FindPrompt(
    const Tab& tab,
    const std::string& kind) const {
  base::DictValue state = LibState(tab.handle);
  base::ListValue* prompts = state.FindList("prompts");
  if (!prompts) {
    return std::nullopt;
  }
  for (base::Value& prompt : *prompts) {
    const std::string* k = prompt.GetDict().FindString("kind");
    if (k && (kind == "dialog" ? IsDialogKind(*k)
              : kind == "menu" ? IsMenuKind(*k)
                               : *k == kind)) {
      return std::move(prompt.GetDict());
    }
  }
  return std::nullopt;
}

void Tabs::Answer(Tab& tab,
                  int id,
                  const base::DictValue& answer,
                  ResultCallback callback) {
  const std::string json = base::WriteJson(answer).value_or("{}");
  airframe_tab_answer(
      tab.handle, static_cast<uint64_t>(id), json.c_str(), &OnReply,
      NewReply(base::BindOnce(
          [](ResultCallback callback, bool ok, std::string json) {
            Result result = ResultFrom(ok, json);
            std::move(callback).Run(
                result.has_value() ? Result(base::Value(base::DictValue()))
                                   : std::move(result));
          },
          std::move(callback))));
}

void Tabs::TabDialog(const base::DictValue& params, ResultCallback callback) {
  Tab* tab = TabFrom(params, "tab");
  if (!tab) {
    std::move(callback).Run(base::unexpected(NotFound("tab")));
    return;
  }
  const std::optional<base::DictValue> dialog = FindPrompt(*tab, "dialog");
  const int id = dialog ? dialog->FindInt("id").value_or(0) : 0;
  // A person answering what they saw: only that dialog (Tab.dialog.id).
  if (!dialog || params.FindInt("id").value_or(id) != id) {
    std::move(callback).Run(base::unexpected(NotFound("dialog")));
    return;
  }
  const std::string* kind = dialog->FindString("kind");
  // The answer as tab.dialog always took it: keys of the wrong type are
  // left out; prompt() without text gets "".
  base::DictValue answer;
  answer.Set("accept", params.FindBool("accept").value_or(true));
  if (const std::string* text = params.FindString("text")) {
    answer.Set("text", *text);
  } else if (kind && *kind == "prompt") {
    answer.Set("text", "");
  }
  answer.Set("remember", params.FindBool("remember").value_or(false));
  for (const char* key : {"username", "password"}) {
    if (const std::string* value = params.FindString(key)) {
      answer.Set(key, *value);
    }
  }
  if (const base::ListValue* files = params.FindList("files")) {
    base::ListValue paths;
    for (const base::Value& file : *files) {
      if (file.is_string()) {
        paths.Append(file.GetString());
      }
    }
    answer.Set("files", std::move(paths));
  }
  Answer(*tab, id, answer, std::move(callback));
}

void Tabs::TabPermission(const base::DictValue& params,
                         ResultCallback callback) {
  Tab* tab = TabFrom(params, "tab");
  if (!tab) {
    std::move(callback).Run(base::unexpected(NotFound("tab")));
    return;
  }
  const std::optional<base::DictValue> ask = FindPrompt(*tab, "permission");
  const int id = ask ? ask->FindInt("id").value_or(0) : 0;
  if (!ask || params.FindInt("id").value_or(id) != id) {
    std::move(callback).Run(base::unexpected(NotFound("permission prompt")));
    return;
  }
  base::DictValue answer;
  if (const std::string* decision = params.FindString("decision")) {
    answer.Set("decision", *decision);
  }
  Answer(*tab, id, answer, std::move(callback));
}

void Tabs::TabOpenPopup(const base::DictValue& params,
                        ResultCallback callback) {
  Tab* tab = TabFrom(params, "tab");
  if (!tab) {
    std::move(callback).Run(base::unexpected(NotFound("tab")));
    return;
  }
  // blocked_popups lists them by their prompt ids.
  const std::optional<int> id = params.FindInt("id");
  const base::DictValue state = LibState(tab->handle);
  bool found = false;
  if (const base::ListValue* prompts = state.FindList("prompts"); prompts && id) {
    found = std::ranges::any_of(*prompts, [&](const base::Value& prompt) {
      const std::string* kind = prompt.GetDict().FindString("kind");
      return kind && *kind == "popup" && prompt.GetDict().FindInt("id") == *id;
    });
  }
  if (!found) {
    std::move(callback).Run(base::unexpected(NotFound("blocked pop-up")));
    return;
  }
  Answer(*tab, *id, base::DictValue().Set("accept", true),
         std::move(callback));
}

void Tabs::TabMenu(const base::DictValue& params, ResultCallback callback) {
  Tab* tab = TabFrom(params, "tab");
  if (!tab) {
    std::move(callback).Run(base::unexpected(NotFound("tab")));
    return;
  }
  const std::optional<base::DictValue> menu = FindPrompt(*tab, "menu");
  const int id = menu ? menu->FindInt("id").value_or(0) : 0;
  // Only the menu that's open (Tab.menu.id, when given).
  if (!menu || params.FindInt("id").value_or(id) != id) {
    std::move(callback).Run(base::unexpected(NotFound("menu")));
    return;
  }
  base::DictValue answer;
  if (params.FindBool("dismiss").value_or(false)) {
    answer.Set("accept", false);
  } else if (const base::Value* index = params.Find("index")) {
    answer.Set("index", index->Clone());
  } else if (const std::string* label = params.FindString("label")) {
    answer.Set("label", *label);
  }
  Answer(*tab, id, answer, std::move(callback));
}

// ---- Tools --------------------------------------------------------------

void Tabs::Tool(const std::string& method,
                const base::DictValue& params,
                ResultCallback callback) {
  Tab* tab = TabFrom(params, "tab");
  if (!tab) {
    std::move(callback).Run(base::unexpected(NotFound("tab")));
    return;
  }
  if (!Loaded(*tab)) {
    // A restored tab's page loads first, then the tool runs on it.
    LoadThen(*tab, base::BindOnce(&Tabs::Tool, weak_factory_.GetWeakPtr(),
                                  method, params.Clone(), std::move(callback)));
    return;
  }
  if (method.starts_with("input.") && RejectPaused(*tab, params, callback)) {
    return;
  }
  // An agent reads it, acts on it: the page it works from (Boards).
  boards_->TabUsed(tab->id);
  // Input waits for a page it navigates to, if asked (`wait`).
  InputWait wait;
  if (method.starts_with("input.")) {
    const std::optional<std::string> mode = WaitMode(params, "none");
    if (!mode) {
      std::move(callback).Run(
          base::unexpected(BadRequest("wait: \"dom\", \"load\" or \"none\"")));
      return;
    }
    wait.mode = *mode;
    wait.since = LibState(tab->handle).FindInt("navigations").value_or(0);
    wait.opened = tab->opened_count;
    wait.limit = WaitLimit(params);
    // A click, Enter (or Space, or a shortcut) may start one just after; a
    // pointer's move, a scroll or other keys only while they run.
    const std::string* text = params.FindString("text");
    const std::string* keys = params.FindString("keys");
    if (method == "input.click" ||
        (method == "input.press" && keys &&
         (keys->find("Enter") != std::string::npos ||
          keys->find("Space") != std::string::npos ||
          keys->find('+') != std::string::npos || *keys == " ")) ||
        (method == "input.type" && text &&
         text->find('\n') != std::string::npos)) {
      wait.grace = kNavigationGrace;
      // It may leave the page: the page as it was, for its board.
      boards_->Leaving(tab->id);
    }
    AgentActs(*tab, params);
  }
  base::DictValue args = params.Clone();
  args.Remove("tab");
  args.Remove("agent");
  args.Remove("client");
  args.Remove("wait");
  args.Remove("wait_ms");
  args.Remove("queue");
  // What it's doing, for the person watching, while it does it: from when
  // the agent has the page (input waits while the person has it), unless a
  // dialog stops it first.
  const std::string activity = FindPrompt(*tab, "dialog").has_value() ||
                                       FindPrompt(*tab, "menu").has_value()
                                   ? std::string()
                                   : DescribeInput(method, params);
  const int call = next_call_++;
  if (!activity.empty()) {
    if (PersonHasPage(*tab)) {
      tab->waiting[call] = activity;
    } else {
      SetActivity(*tab, activity);
    }
  }
  const std::string json = base::WriteJson(args).value_or("{}");
  ++tab->in_flight;
  airframe_call(tab->handle, method.c_str(), json.c_str(), &OnReply,
                NewReply(base::BindOnce(
                    &Tabs::OnToolDone, weak_factory_.GetWeakPtr(), tab->id,
                    call, !activity.empty(), wait, std::move(callback))));
}

void Tabs::FindFrom(const std::string& tab_id, const std::string& url) {
  LinkSearch search;
  search.tab = tab_id;
  for (const std::string& other :
       boards_->TabsByUse(boards_->BoardOf(tab_id), tab_id)) {
    search.pages.emplace_back(other, boards_->NodeOf(other));
  }
  if (search.pages.empty()) {
    return;  // a new board: its first page
  }
  if (search.pages.size() > 8) {
    search.pages.resize(8);
  }
  search.links.assign(search.pages.size(), 0);
  search.left = search.pages.size();
  const int id = next_search_++;
  link_searches_[id] = std::move(search);
  // How a link on the page goes there: 2, that address (as is, or inside a
  // redirect's), its fragment and a last slash aside; 1, the same page with
  // another query (the agent wrote the address itself); 0, none does. In an
  // isolated world, as eval: nothing the page can see.
  const std::string js =
      "(() => { const strip = s => { try { const u = new URL(s); "
      "u.hash = ''; return u.href.replace(/\\/$/, ''); } catch (e) { "
      "return s; } }; const path = s => { try { const u = new URL(s); "
      "return u.origin + u.pathname.replace(/\\/$/, ''); } catch (e) { "
      "return s; } }; const want = " +
      base::WriteJson(base::Value(url)).value_or("\"\"") +
      "; const exact = strip(want), page = path(want); let found = 0; "
      "for (const a of document.querySelectorAll('a[href]')) { "
      "if (strip(a.href) === exact) return 2; "
      "try { if (decodeURIComponent(a.href).includes(exact)) return 2; } "
      "catch (e) {} if (path(a.href) === page) found = 1; } "
      "return found; })()";
  const std::string args =
      base::WriteJson(base::DictValue().Set("js", js).Set("timeout_ms", 1000))
          .value_or("{}");
  // (A copy: a reply may come at once and end the search.)
  const std::vector<std::pair<std::string, std::string>> pages =
      link_searches_[id].pages;
  std::vector<airframe_tab_t*> handles;
  for (const auto& [other_id, node] : pages) {
    Tab* other = FindTab(other_id);
    handles.push_back(other && Loaded(*other) ? other->handle : nullptr);
    if (!handles.back()) {
      --link_searches_[id].left;  // not loaded: no page to look at
    }
  }
  if (link_searches_[id].left == 0) {
    LinkSearchDone(id);
    return;
  }
  for (size_t i = 0; i < handles.size(); ++i) {
    if (handles[i]) {
      airframe_call(handles[i], "tab.eval", args.c_str(), &OnReply,
                    NewReply(base::BindOnce(&Tabs::OnLinkReply,
                                            weak_factory_.GetWeakPtr(), id,
                                            i)));
    }
  }
  // A page that doesn't answer doesn't hold the board up.
  base::SequencedTaskRunner::GetCurrentDefault()->PostDelayedTask(
      FROM_HERE,
      base::BindOnce(&Tabs::LinkSearchDone, weak_factory_.GetWeakPtr(), id),
      base::Seconds(2));
}

void Tabs::OnLinkReply(int search, size_t index, bool ok, std::string json) {
  auto it = link_searches_.find(search);
  if (it == link_searches_.end()) {
    return;
  }
  LinkSearch& found = it->second;
  if (ok && index < found.links.size()) {
    std::optional<base::Value> value = ReadJson(json);
    found.links[index] = value && value->is_int() ? value->GetInt() : 0;
  }
  if (--found.left == 0) {
    LinkSearchDone(search);
  }
}

void Tabs::LinkSearchDone(int search) {
  auto it = link_searches_.find(search);
  if (it == link_searches_.end()) {
    return;
  }
  const LinkSearch found = std::move(it->second);
  link_searches_.erase(it);
  // The page that links to it (the one used last, if several), else the
  // one that links to the same page with another query, else the one used
  // last.
  size_t from = 0;
  for (size_t i = 0; i < found.links.size(); ++i) {
    if (found.links[i] > found.links[from]) {
      from = i;
    }
  }
  boards_->FoundFrom(found.tab, found.pages[from].second);
}

void Tabs::OnToolDone(std::string tab_id,
                      int call,
                      bool described,
                      InputWait wait,
                      ResultCallback callback,
                      bool ok,
                      std::string json) {
  Tab* tab = FindTab(tab_id);
  if (tab) {
    // The agent's hand on the page (input), not a read, an eval or a
    // screenshot: its board's shots are taken again.
    if (described) {
      boards_->TabActed(tab_id);
    }
    --tab->in_flight;
    Used(*tab);  // Measure inactivity from completion, not the start of a long call.
    tab->waiting.erase(call);
    if (described) {
      SetActivity(*tab, std::string());
    }
  }
  Result result = ResultFrom(ok, json);
  if (!result.has_value() && result.error().code == "dialog" && tab) {
    // The server's own words for how to answer it.
    if (const std::optional<base::DictValue> dialog =
            FindPrompt(*tab, "dialog")) {
      const std::string* kind = dialog->FindString("kind");
      result.error().message = DialogInTheWay(kind ? *kind : "");
    }
  }
  if (!result.has_value() && result.error().code == "menu" && tab) {
    if (const std::optional<base::DictValue> menu = FindPrompt(*tab, "menu")) {
      const std::string* kind = menu->FindString("kind");
      result.error().message = MenuInTheWay(kind ? *kind : "");
    }
  }
  if (!result.has_value() || wait.mode == "none" || !tab ||
      !result->is_dict() ||
      result->GetDict().FindBool("tab_closed").value_or(false)) {
    std::move(callback).Run(std::move(result));
    return;
  }
  if (result->GetDict().FindBool("field").value_or(false)) {
    // A click into a text field doesn't navigate: no grace to wait.
    wait.grace = base::TimeDelta();
  }
  // Done; and the page it went to, once ready: what the agent needs next.
  WaitForPage(
      *tab, wait.mode, wait.since, wait.grace, wait.limit,
      base::BindOnce(
          [](base::WeakPtr<Tabs> self, std::string tab_id, int opened,
             base::DictValue result, ResultCallback callback, bool navigated,
             bool timed_out) {
            const Tab* tab = self ? self->FindTab(tab_id) : nullptr;
            if (!tab) {
              result.Set("tab_closed", true);
              std::move(callback).Run(base::Value(std::move(result)));
              return;
            }
            result.Set("navigated", navigated);
            if (timed_out) {
              result.Set("timed_out", true);
            }
            result.Set("tab", self->TabJson(*tab));
            // The field that has focus now (text, email, search...).
            const base::DictValue state = LibState(tab->handle);
            if (const base::DictValue* focus = state.FindDict("focus")) {
              if (const std::string* type = focus->FindString("type")) {
                result.Set("focus", *type);
              }
            }
            if (tab->opened_count != opened) {
              if (const Tab* other = self->FindTab(tab->opened)) {
                result.Set("opened", self->TabJson(*other));
              }
            }
            std::move(callback).Run(base::Value(std::move(result)));
          },
          weak_factory_.GetWeakPtr(), tab_id, wait.opened,
          std::move(result->GetDict()), std::move(callback)));
}

void Tabs::AgentActs(Tab& tab, const base::DictValue& params) {
  tab.human_since_action = false;
  tab.agent = AgentName(params);
  if (std::string opener = Opener(params); !opener.empty()) {
    tab.acted_by = std::move(opener);
  }
  if (tab.person_opened) {
    // The person opened the tab, but didn't pause the agent: its hand
    // takes the page, with the glow (the person takes it back with Pause).
    // During an opened show it takes it after Done.
    tab.person_opened = false;
    if (ShowOpened(tab)) {
      tab.show_hold = true;
    } else {
      airframe_tab_set_paused(tab.handle, false);
    }
  }
  Changed(tab);
}

std::string Tabs::AgentName(const base::DictValue& params) const {
  std::string name;
  if (const std::string* agent = params.FindString("agent")) {
    name = *agent;
  }
  if (const std::string* client = params.FindString("client");
      name.empty() && client) {
    name = clients_->NameOf(*client);
  }
  if (const std::string* person = params.FindString("person");
      name.empty() && person && *person != "default") {
    name = *person;
  }
  // A name, not a story.
  return std::string(base::TruncateUTF8ToByteSize(name, 64));
}

std::string Tabs::Opener(const base::DictValue& params) const {
  std::string name = AgentName(params);
  if (const std::string* person = params.FindString("person");
      name.empty() && person) {
    name = base::TruncateUTF8ToByteSize(*person, 64);
  }
  return name;
}

void Tabs::SetActivity(Tab& tab, const std::string& text) {
  if (tab.activity == text) {
    return;
  }
  tab.activity = text;
  Changed(tab);
}

// ---- Showing a tab to the person ----------------------------------------

base::ListValue Tabs::ShowList() const {
  base::ListValue list;
  for (const auto& [id, show] : shows_) {
    list.Append(ShowJson(show));
  }
  return list;
}

base::DictValue Tabs::ShowJson(const Show& show) const {
  base::DictValue d;
  d.Set("id", show.id);
  d.Set("tab_id", show.tab_id);
  d.Set("message", show.message);
  d.Set("state", show.state);
  d.Set("created", show.created);
  if (show.link) {
    d.Set("link", show.link->Clone());
  }
  // No one can put the card on screen yet; it will when a client that can
  // show_tab connects.
  if (show.state == "waiting" && !can_show_) {
    d.Set("waiting_for", "client");
  }
  return d;
}

void Tabs::OnClientsChanged() {
  // An owner that went: the next in line has the tab. A label may have
  // changed.
  for (const auto& [id, tab] : tabs_) {
    if (tab->claims.empty()) {
      continue;
    }
    std::vector<std::string> gone;
    for (const auto& [client, take] : tab->claims) {
      if (!clients_->Has(client)) {
        gone.push_back(client);
      }
    }
    for (const std::string& client : gone) {
      Unclaim(*tab, client);
    }
    Changed(*tab);
  }
  const bool can_show = clients_->AnyCan(Clients::kShowTab);
  if (can_show == can_show_) {
    return;
  }
  can_show_ = can_show;
  for (const auto& [id, show] : shows_) {
    if (show.state == "waiting") {
      EmitShow(show, /*created=*/false);
    }
  }
}

void Tabs::EmitShow(const Show& show, bool created) {
  emit_.Run(base::DictValue()
                .Set("type", created ? "show.created" : "show.updated")
                .Set("show", ShowJson(show)));
}

void Tabs::TabShow(const base::DictValue& params, ResultCallback callback) {
  const std::string* tab_id = params.FindString("tab");
  if (!tab_id || !FindTab(*tab_id)) {
    std::move(callback).Run(base::unexpected(NotFound("tab")));
    return;
  }
  const std::string* message = params.FindString("message");
  Show show;
  show.id = profiles_->NewId("s_");
  show.tab_id = *tab_id;
  show.message = message ? *message : std::string();
  show.state = "waiting";
  show.created = base::Time::Now().InSecondsFSinceUnixEpoch();
  const bool wait = params.FindBool("wait").value_or(true);
  if (wait) {
    show.waiters.push_back(std::move(callback));
  }
  const std::string id = show.id;
  auto [it, inserted] = shows_.emplace(id, std::move(show));
  EmitShow(it->second, /*created=*/true);
  // After it's there: the caller may act on it at once (a share link).
  if (!wait) {
    std::move(callback).Run(base::Value(ShowJson(it->second)));
  }
}

void Tabs::SetShowLink(const std::string& show_id,
                       std::optional<base::DictValue> link) {
  auto it = shows_.find(show_id);
  if (it == shows_.end()) {
    return;
  }
  it->second.link = std::move(link);
  EmitShow(it->second, /*created=*/false);
}

void Tabs::WaitForShow(const std::string& show_id, ResultCallback callback) {
  auto it = shows_.find(show_id);
  if (it == shows_.end()) {
    std::move(callback).Run(base::unexpected(NotFound("show")));
    return;
  }
  it->second.waiters.push_back(std::move(callback));
}

bool Tabs::OpenShowHere(const std::string& show_id) {
  auto it = shows_.find(show_id);
  if (it == shows_.end()) {
    return false;
  }
  Show& show = it->second;
  if (show.state != "opened") {
    show.state = "opened";
    if (Tab* tab = FindTab(show.tab_id)) {
      HoldForShow(*tab, true);
      Changed(*tab);
    }
    EmitShow(show, /*created=*/false);
  }
  return true;
}

std::string Tabs::ShowState(const std::string& show_id) const {
  auto it = shows_.find(show_id);
  return it == shows_.end() ? std::string() : it->second.state;
}

Result Tabs::ShowChange(const std::string& id, const std::string& state) {
  auto it = shows_.find(id);
  if (it == shows_.end()) {
    return base::unexpected(NotFound("show"));
  }
  Show& show = it->second;
  const bool was_opened = show.state == "opened";
  show.state = state;
  Tab* tab = FindTab(show.tab_id);
  if (state == "opened") {
    if (tab) {
      // The person has the page until they're done; a client shows it
      // (with the message and Done, from show.updated).
      HoldForShow(*tab, true);
      AskToShow(*tab, base::BindOnce([](Result result) {
                  if (!result.has_value()) {
                    LOG(WARNING) << "airside: no client showed a tab: "
                                 << result.error().code << ": "
                                 << result.error().message;
                  }
                }));
      Changed(*tab);
    }
    EmitShow(show, /*created=*/false);
    return base::Value(ShowJson(show));
  }
  // Done or dismissed: the agent has the page again, and the window
  // opened for it goes. The show is gone before anyone hears it ended:
  // what hears it can end it again (a share link's End calls show.done),
  // and must find nothing.
  Show ended = std::move(show);
  shows_.erase(it);
  base::DictValue result = ShowJson(ended);
  std::vector<ResultCallback> waiters = std::move(ended.waiters);
  EmitShow(ended, /*created=*/false);
  tab = FindTab(ended.tab_id);  // (the event's handlers have run)
  if (tab) {
    HoldForShow(*tab, false);
    if (was_opened) {
      Hide(*tab);
    }
    Changed(*tab);
  }
  for (ResultCallback& waiter : waiters) {
    std::move(waiter).Run(
        base::Value(base::DictValue().Set("outcome", state)));
  }
  return base::Value(std::move(result));
}

// ---- Tabs ---------------------------------------------------------------

Tabs::Tab& Tabs::AddTab(const std::string& profile_id,
                        airframe_tab_t* handle,
                        const Boards::Join& join,
                        bool person,
                        const std::string& agent,
                        const std::string& opened_by,
                        const std::string& owner,
                        const std::string& opener,
                        bool behind,
                        const std::string& id) {
  auto tab = std::make_unique<Tab>();
  tab->id = id.empty() ? profiles_->NewId("t_") : id;
  if (!id.empty()) {
    profiles_->ReserveId(id);
  }
  tab->profile_id = profile_id;
  tab->handle = handle;
  tab->opener = opener;
  tab->behind = behind;
  if (person) {
    // The person has the page from the start (as Pause gives it), and the
    // page follows their pane.
    tab->person_opened = true;
    airframe_tab_set_paused(handle, true);
    if (!owner.empty()) {
      tab->owner = owner;
      tab->claims.emplace_back(owner, true);
    }
  } else {
    tab->agent = agent;
    tab->opened_by = opened_by;
  }
  Tab& added = *tab;
  ids_[handle] = tab->id;
  tabs_.emplace(tab->id, std::move(tab));
  boards_->TabAdded(added.id, profile_id, join);
  base::DictValue json = TabJson(added);
  added.json = base::WriteJson(json).value_or("");
  emit_.Run(base::DictValue()
                .Set("type", "tab.created")
                .Set("tab", std::move(json)));
  profiles_->AddTab(profile_id, added.id);
  ScheduleSave(profile_id);
  return added;
}

void Tabs::CloseTab(const std::string& tab_id) {
  Tab* tab = FindTab(tab_id);
  if (!tab) {
    return;
  }
  // At once (no beforeunload); the lib's tab.closed for it comes later and
  // finds nothing left to do.
  airframe_tab_close(tab->handle, /*as_person=*/false);
  Forget(tab_id);
}

void Tabs::Forget(const std::string& tab_id) {
  auto it = tabs_.find(tab_id);
  if (it == tabs_.end()) {
    return;
  }
  std::unique_ptr<Tab> tab = std::move(it->second);
  tabs_.erase(it);
  ids_.erase(tab->handle);
  // Calls waiting for its page answer now (they find it gone).
  std::vector<std::unique_ptr<PageWait>> waits = std::move(tab->page_waits);
  for (std::unique_ptr<PageWait>& wait : waits) {
    std::move(wait->done).Run(false, false);
  }
  std::vector<base::OnceClosure> for_agent = std::move(tab->for_agent);
  for (base::OnceClosure& go : for_agent) {
    std::move(go).Run();
  }
  for (Watcher& watcher : tab->watchers) {
    watcher.OnTabClosed();
  }
  // A shown tab that goes away can't be acted on any more.
  std::vector<std::string> ended;
  for (const auto& [id, show] : shows_) {
    if (show.tab_id == tab_id) {
      ended.push_back(id);
    }
  }
  for (const auto& id : ended) {
    std::ignore = ShowChange(id, "dismissed");
  }
  boards_->TabClosed(tab_id);
  emit_.Run(base::DictValue()
                .Set("type", "tab.closed")
                .Set("id", tab_id)
                .Set("profile", tab->profile_id));
  ScheduleSave(tab->profile_id);
  // A temporary profile's last tab: it goes too.
  profiles_->RemoveTab(tab->profile_id, tab_id);
}

void Tabs::CloseProfileTabs(airframe_profile_t* profile) {
  std::vector<std::string> doomed;
  for (const auto& [id, tab] : tabs_) {
    if (airframe_tab_profile(tab->handle) == profile) {
      doomed.push_back(id);
    }
  }
  for (const auto& id : doomed) {
    CloseTab(id);
  }
}

void Tabs::OnLibEvent(airframe_tab_t* handle, const base::DictValue& event) {
  const std::string* type = event.FindString("type");
  if (!handle || !type) {
    return;
  }
  if (*type == "tab.opened") {
    // A tab its page opened (a pop-up, target=_blank): in the opener's
    // profile.
    airframe_tab_t* opener = airframe_tab_opener(handle);
    Tab* from = opener ? FindTab(opener) : nullptr;
    if (!from || !profiles_->Has(from->profile_id)) {
      airframe_tab_close(handle, /*as_person=*/false);
      return;
    }
    // The person's if they had the opener's page (a link they clicked);
    // else the agent's that drives the opener.
    // Opened by the agent whose hand was last on the opener (or that
    // opened it), unless the person has its page.
    const bool person = PersonHasPage(*from);
    const std::string* disposition = event.FindString("disposition");
    Boards::Join join;
    join.opener = from->id;
    join.cause = "link";
    from->opened =
        AddTab(from->profile_id, handle, join, person, from->agent,
               person ? std::string()
               : from->acted_by.empty() ? from->opened_by
                                        : from->acted_by,
               // A person's tab opens in the same window, as Chrome's:
               // whoever owns the opener owns it.
               person ? from->owner : std::string(), from->id,
               disposition && *disposition == "new_background_tab")
            .id;
    ++from->opened_count;
    return;
  }
  Tab* tab = FindTab(handle);
  if (!tab) {
    return;  // closed here already
  }
  if (*type == "tab.updated") {
    // A restored tab's old favicon goes once its page has its own, or it
    // went elsewhere.
    if (const base::DictValue* state = event.FindDict("tab");
        state && !tab->saved_favicon.empty()) {
      const std::string* url = state->FindString("url");
      if (state->FindDict("favicon") || (url && *url != tab->restored_url)) {
        tab->saved_favicon.clear();
        tab->favicon.clear();
        tab->favicon_version = -1;
      }
    }
    Changed(*tab);
    // Its page log (boards.h).
    if (const base::DictValue* lib_state = event.FindDict("tab")) {
      boards_->TabState(tab->id, *lib_state);
    }
    // A new thumbnail once a page has loaded.
    const base::DictValue* state = event.FindDict("tab");
    const bool loading =
        state && state->FindBool("loading").value_or(false);
    if (tab->loading && !loading) {
      emit_.Run(base::DictValue().Set("type", "tab.thumb").Set("id", tab->id));
    }
    tab->loading = loading;
    if (loading) {
      tab->reload_loading = true;
    } else if (tab->reload_loading && !tab->reload_waiters.empty()) {
      Reloaded(*tab);
    }
    CheckPageWaits(tab->id);
  } else if (*type == "tab.history") {
    // Its history to save again (a navigation, a page's scroll or form).
    tab->history_dirty = true;
    ScheduleSave(tab->profile_id);
  } else if (*type == "tab.closed") {
    Forget(tab->id);
  } else if (*type == "tab.close_suggested") {
    // Chrome closes a tab that only opened another app, unless it's alone.
    if (profiles_->TabIds(tab->profile_id).size() > 1) {
      CloseTab(tab->id);
    }
  } else if (*type == "tab.hand") {
    const double x = event.FindDouble("x").value_or(0);
    const double y = event.FindDouble("y").value_or(0);
    const bool pressed = event.FindBool("pressed").value_or(false);
    for (Watcher& watcher : tab->watchers) {
      watcher.OnTabHand(x, y, pressed);
    }
  } else if (*type == "tab.copied") {
    // The person's copies go to their clipboard, through what shows them
    // the tab; the agent's stay in the profile (clipboard.read).
    const std::string* by = event.FindString("by");
    if (by && *by == "person") {
      base::DictValue copy = event.Clone();
      copy.Remove("type");
      copy.Remove("by");
      for (Watcher& watcher : tab->watchers) {
        watcher.OnTabCopied(copy);
      }
    }
  } else if (*type == "tab.cursor") {
    const std::string* cursor = event.FindString("cursor");
    for (Watcher& watcher : tab->watchers) {
      watcher.OnTabCursor(cursor ? *cursor : "default");
    }
  }
  // prompt.opened / prompt.closed: tab.updated brings TabState.prompts.
}

void Tabs::Changed(Tab& tab) {
  // The person gave the page back: the tools waiting for it start now.
  const bool person = PersonHasPage(tab);
  if (tab.person && !person && !tab.waiting.empty()) {
    tab.activity = tab.waiting.rbegin()->second;
    tab.waiting.clear();
  }
  // The agent has the page (again): no one owns the tab, and its size
  // stays.
  if (!person) {
    tab.owner.clear();
    tab.claims.clear();
    // The agent's navigations that waited for it go now.
    for (base::OnceClosure& go : tab.for_agent) {
      base::SequencedTaskRunner::GetCurrentDefault()->PostTask(FROM_HERE,
                                                               std::move(go));
    }
    tab.for_agent.clear();
  }
  // No client owns it: the size an agent set holds (again).
  ApplyViewport(tab);
  tab.person = person;
  // A watcher can scroll even without taking control. Return to normal
  // pre-rastering for every viewer, not just the owner.
  airframe_tab_set_viewport_only_raster(tab.handle,
                                        !person && tab.watchers.empty());
  // Memory Saver: a page that changes its title or favicon while no one
  // watches, once loaded, is kept (Chrome's
  // UpdatedTitleOrFaviconInBackground).
  {
    const base::DictValue state = LibState(tab.handle);
    tab.loaded = state.FindBool("loaded").value_or(true);
    const int navigations = state.FindInt("navigations").value_or(0);
    const base::DictValue* favicon = state.FindDict("favicon");
    std::string look =
        (state.FindString("title") ? *state.FindString("title")
                                   : std::string()) +
        "\n" +
        (favicon && favicon->FindString("url") ? *favicon->FindString("url")
                                               : std::string());
    // The initial title/favicon often arrive with the final loading=false
    // event. Compare two settled states, not the provisional document.
    const bool ready = tab.loaded && !state.FindBool("loading").value_or(false);
    if (navigations != tab.look_navigations) {
      tab.updated_unwatched = false;
    } else if (ready && tab.look_ready && look != tab.look &&
               tab.watchers.empty()) {
      tab.updated_unwatched = true;
    }
    tab.look_ready = ready;
    tab.look = std::move(look);
    tab.look_navigations = navigations;
  }
  base::DictValue json = TabJson(tab);
  std::string text = base::WriteJson(json).value_or("");
  if (text != tab.json) {
    tab.json = std::move(text);
    emit_.Run(base::DictValue()
                  .Set("type", "tab.updated")
                  .Set("tab", std::move(json)));
    ScheduleSave(tab.profile_id);
  }
  for (Watcher& watcher : tab.watchers) {
    watcher.OnTabChanged();
  }
}

bool Tabs::PersonHasPage(const Tab& tab) const {
  // The person paused the agent, or the tab is shown to them (tab.show).
  return LibState(tab.handle).FindBool("paused").value_or(false) ||
         ShowOpened(tab);
}

bool Tabs::ShowOpened(const Tab& tab) const {
  return std::ranges::any_of(shows_, [&](const auto& entry) {
    return entry.second.tab_id == tab.id && entry.second.state == "opened";
  });
}

void Tabs::HoldForShow(Tab& tab, bool hold) {
  if (hold) {
    if (!tab.show_hold &&
        !LibState(tab.handle).FindBool("paused").value_or(false)) {
      tab.show_hold = true;
      airframe_tab_set_paused(tab.handle, true);
    }
    return;
  }
  // Another show of the tab still has it open.
  if (tab.show_hold && !ShowOpened(tab)) {
    tab.show_hold = false;
    airframe_tab_set_paused(tab.handle, false);
  }
}

bool Tabs::PersonHasPage(const std::string& tab_id) const {
  const Tab* tab = FindTab(tab_id);
  return tab && PersonHasPage(*tab);
}

std::string Tabs::OwnerOf(const std::string& tab_id) const {
  const Tab* tab = FindTab(tab_id);
  return tab ? tab->owner : std::string();
}

void Tabs::Own(const std::string& tab_id,
               const std::string& client,
               const char* action) {
  Tab* tab = FindTab(tab_id);
  if (!tab) {
    return;
  }
  // Refresh even for the same viewer. Don't broadcast on each keystroke:
  // reads/list and the next control transition pick up the latest gesture.
  tab->HumanUsed(action);
  if (client.empty() || tab->owner == client || !clients_->Has(client)) {
    return;
  }
  Claim(*tab, client, /*take=*/true);
  Changed(*tab);
}

std::string Tabs::ProfileOf(const std::string& tab_id) const {
  const Tab* tab = FindTab(tab_id);
  return tab ? tab->profile_id : std::string();
}

bool Tabs::PersonAt(const std::string& tab_id) const {
  const Tab* tab = FindTab(tab_id);
  return tab && (!tab->watchers.empty() || PersonHasPage(*tab));
}

base::DictValue Tabs::TabJson(const Tab& tab) const {
  const base::DictValue state = LibState(tab.handle);
  auto text = [&](const char* key) {
    const std::string* value = state.FindString(key);
    return value ? *value : std::string();
  };
  base::DictValue d;
  d.Set("id", tab.id);
  d.Set("profile", tab.profile_id);
  d.Set("url", text("url"));
  d.Set("title", text("title"));
  d.Set("loading", state.FindBool("loading").value_or(false));
  if (const base::DictValue* favicon = state.FindDict("favicon")) {
    // Where clients get it (from us, never from the site).
    d.Set("favicon", "/favicon/" + tab.id + "?v=" +
                         base::NumberToString(
                             favicon->FindInt("version").value_or(0)));
  } else if (!tab.saved_favicon.empty()) {
    // The one saved before a restart, until the page has its own.
    d.Set("favicon", "/favicon/" + tab.id + "?v=saved");
  } else {
    d.Set("favicon", base::Value());
  }
  // A restored tab whose page hasn't loaded yet (it loads once used).
  d.Set("loaded", state.FindBool("loaded").value_or(true));
  // Memory Saver discarded it (it loads again once used).
  if (state.FindBool("discarded").value_or(false)) {
    d.Set("discarded", true);
  }
  // TabState.prompts in the API's older shape: the dialog, the permission
  // prompt, and the blocked pop-ups (with their prompt ids).
  base::Value dialog;
  base::Value menu;
  base::Value permission;
  base::ListValue popups;
  if (const base::ListValue* prompts = state.FindList("prompts")) {
    for (const base::Value& prompt : *prompts) {
      const base::DictValue& p = prompt.GetDict();
      const std::string* kind = p.FindString("kind");
      if (!kind) {
        continue;
      }
      if (*kind == "popup") {
        const std::string* url = p.FindString("url");
        popups.Append(base::DictValue()
                          .Set("id", p.FindInt("id").value_or(0))
                          .Set("url", url ? *url : std::string()));
      } else if (IsMenuKind(*kind)) {
        menu = base::Value(p.Clone());
      } else if (*kind == "permission") {
        base::DictValue json = p.Clone();
        json.Remove("kind");
        permission = base::Value(std::move(json));
      } else {
        base::DictValue json = p.Clone();
        json.Remove("blocks_page");
        json.Remove("passkey_qr");
        dialog = base::Value(std::move(json));
      }
    }
  }
  d.Set("dialog", std::move(dialog));
  d.Set("menu", std::move(menu));
  d.Set("permission_prompt", std::move(permission));
  d.Set("blocked_popups", std::move(popups));
  d.Set("window_open", !tab.watchers.empty());
  const bool paused = state.FindBool("paused").value_or(false);
  const bool handoff = ShowOpened(tab);
  d.Set("control", paused || handoff ? "person" : "agent");
  d.Set("handoff", handoff);
  if (!tab.human_action.empty()) {
    d.Set("last_human", base::DictValue()
                            .Set("action", tab.human_action)
                            .Set("at", tab.human_at)
                            .Set("since_action", tab.human_since_action));
  }
  d.Set("paused", paused && !tab.show_hold && !tab.person_opened);
  d.Set("agent", tab.agent.empty() ? base::Value() : base::Value(tab.agent));
  d.Set("opened_by", tab.opened_by.empty() ? base::Value()
                                           : base::Value(tab.opened_by));
  if (tab.opener.empty()) {
    d.Set("opener", base::Value());
  } else {
    d.Set("opener", base::DictValue()
                        .Set("tab", tab.opener)
                        .Set("behind", tab.behind));
  }
  if (tab.owner.empty()) {
    d.Set("owner", base::Value());
  } else {
    d.Set("owner", base::DictValue()
                       .Set("client", tab.owner)
                       .Set("label", clients_->LabelOf(tab.owner)));
  }
  d.Set("activity", tab.activity);
  // Its board, and its page there (boards.h).
  const std::string board = boards_->SessionOf(boards_->BoardOf(tab.id));
  const std::string page = boards_->NodeOf(tab.id);
  d.Set("board", board.empty() ? base::Value() : base::Value(board));
  d.Set("page", page.empty() ? base::Value() : base::Value(page));
  d.Set("fullscreen", state.FindBool("fullscreen").value_or(false));
  if (tab.viewport) {
    d.Set("agent_viewport", base::DictValue()
                                .Set("width", tab.viewport->first)
                                .Set("height", tab.viewport->second));
  } else {
    d.Set("agent_viewport", base::Value());
  }
  return d;
}

std::optional<base::DictValue> Tabs::StreamState(
    const std::string& tab_id) const {
  const Tab* tab = FindTab(tab_id);
  if (!tab) {
    return std::nullopt;
  }
  const base::DictValue state = LibState(tab->handle);
  base::DictValue d = TabJson(*tab);
  const base::DictValue* viewport = state.FindDict("viewport");
  d.Set("viewport",
        base::DictValue()
            .Set("w", viewport ? viewport->FindInt("width").value_or(0) : 0)
            .Set("h", viewport ? viewport->FindInt("height").value_or(0) : 0));
  d.Set("scale", state.FindDouble("scale").value_or(1.0));
  if (const std::string* background = state.FindString("background")) {
    d.Set("background", *background);
  }
  if (const std::string* theme = state.FindString("theme_color")) {
    d.Set("theme_color", *theme);
  }
  d.Set("can_go_back", state.FindBool("can_go_back").value_or(false));
  d.Set("can_go_forward", state.FindBool("can_go_forward").value_or(false));
  // Where the page is told its window is (a viewer may put its own there).
  if (const base::DictValue* window = state.FindDict("window")) {
    d.Set("window", window->Clone());
  }
  // The focused field, for the viewer's keyboard (public/airframe.h).
  if (const base::DictValue* focus = state.FindDict("focus")) {
    d.Set("focus", focus->Clone());
  }
  return d;
}

// ---- Pictures -----------------------------------------------------------

void Tabs::Thumbnail(const std::string& tab_id,
                     int width,
                     ImageCallback callback) {
  const Tab* tab = FindTab(tab_id);
  // A restored tab that isn't loaded has nothing to show, and isn't loaded
  // just for a thumbnail.
  if (!tab || width <= 0 || !Loaded(*tab)) {
    std::move(callback).Run(std::nullopt);
    return;
  }
  airframe_image_options_t options = {};
  options.format = AIRFRAME_IMAGE_JPEG;
  options.width = static_cast<uint32_t>(width);
  options.quality = 80;
  options.last_frame = true;
  airframe_tab_screenshot(tab->handle, &options, &OnImage,
                        new ImageCallback(std::move(callback)));
}

void Tabs::TakeShot(const std::string& tab_id,
                    const ShotOptions& options,
                    ShotCallback callback) {
  Tab* tab = FindTab(tab_id);
  if (!tab) {
    std::move(callback).Run(base::unexpected(NotFound("tab")));
    return;
  }
  if (!Loaded(*tab)) {
    // Its page first (a restored tab loads once used).
    LoadThen(*tab, base::BindOnce(&Tabs::TakeShot, weak_factory_.GetWeakPtr(),
                                  tab_id, options, std::move(callback)));
    return;
  }
  airframe_image_options_t image = {};
  std::string type;
  if (options.format == "png") {
    image.format = AIRFRAME_IMAGE_PNG;
    type = "image/png";
  } else if (options.format == "webp") {
    image.format = AIRFRAME_IMAGE_WEBP;
    type = "image/webp";
  } else if (options.format == "jpeg" || options.format == "jpg") {
    image.format = AIRFRAME_IMAGE_JPEG;
    type = "image/jpeg";
  } else {
    std::move(callback).Run(
        base::unexpected(BadRequest("format: jpeg, png or webp")));
    return;
  }
  image.quality = static_cast<uint32_t>(std::clamp(options.quality, 1, 100));
  // The viewport in CSS px (what a vision model wants), or device px.
  const base::DictValue state = LibState(tab->handle);
  const base::DictValue* viewport = state.FindDict("viewport");
  const double scale =
      options.full ? state.FindDouble("scale").value_or(1.0) : 1.0;
  int width = static_cast<int>(
      (viewport ? viewport->FindInt("width").value_or(0) : 0) * scale + 0.5);
  int height = static_cast<int>(
      (viewport ? viewport->FindInt("height").value_or(0) : 0) * scale + 0.5);
  if (options.max_side > 0 && std::max(width, height) > options.max_side) {
    const double fit =
        static_cast<double>(options.max_side) / std::max(width, height);
    width = std::max(1, static_cast<int>(width * fit));
    height = std::max(1, static_cast<int>(height * fit));
  }
  image.width = static_cast<uint32_t>(std::max(width, 0));
  const base::TimeTicks start = base::TimeTicks::Now();
  airframe_tab_screenshot(
      tab->handle, &image, &OnImage,
      new ImageCallback(base::BindOnce(
          [](ShotCallback callback, std::string type, int width, int height,
             base::TimeTicks start, std::optional<std::vector<uint8_t>> bytes) {
            if (!bytes) {
              std::move(callback).Run(base::unexpected(
                  Error{"unavailable", "the tab has nothing to show yet"}));
              return;
            }
            Shot shot;
            shot.bytes = std::move(*bytes);
            shot.type = std::move(type);
            shot.width = width;
            shot.height = height;
            shot.capture_ms = static_cast<int>(
                (base::TimeTicks::Now() - start).InMilliseconds());
            std::move(callback).Run(std::move(shot));
          },
          std::move(callback), std::move(type), width, height, start)));
}

std::optional<std::vector<uint8_t>> Tabs::Favicon(const std::string& tab_id) {
  const Tab* tab = FindTab(tab_id);
  if (!tab) {
    return std::nullopt;
  }
  airframe_bytes_t png = airframe_tab_favicon(tab->handle);
  std::optional<std::vector<uint8_t>> bytes;
  if (png.ptr && png.len) {
    // SAFETY: the lib returned `len` bytes at `ptr`.
    bytes = base::ToVector(UNSAFE_BUFFERS(base::span(png.ptr, png.len)));
  } else if (!tab->saved_favicon.empty()) {
    bytes = tab->saved_favicon;
  }
  airframe_bytes_free(png);
  return bytes;
}

void Tabs::EmitThumbs() {
  for (const auto& [id, tab] : tabs_) {
    emit_.Run(base::DictValue().Set("type", "tab.thumb").Set("id", id));
  }
}

// ---- Boards -------------------------------------------------------------

void Tabs::CloseTabsNow(const std::vector<std::string>& tab_ids) {
  for (const std::string& id : tab_ids) {
    CloseTab(id);
  }
}

void Tabs::PageShot(const std::string& tab_id, ImageCallback callback) {
  // 480 px wide (a board's card is 240 pt), as a thumbnail: the page's
  // last frame, not loaded for it.
  const Tab* tab = FindTab(tab_id);
  if (!tab || LibState(tab->handle).FindBool("discarded").value_or(false)) {
    std::move(callback).Run(std::nullopt);
    return;
  }
  Thumbnail(tab_id, 480, std::move(callback));
}

void Tabs::PageVector(const std::string& tab_id, PreviewCallback callback) {
  // Only a loaded page (a capture would load it).
  const Tab* tab = FindTab(tab_id);
  if (!tab || !Loaded(*tab)) {
    std::move(callback).Run(PagePreview{});
    return;
  }
  TakeVectorShot(
      tab->handle,
      // Its video, canvas and WebGL areas: from the page's last frame.
      base::BindOnce(
          [](base::WeakPtr<Tabs> self, std::string tab_id, int width,
             ImageCallback callback) {
            const Tab* tab = self ? self->FindTab(tab_id) : nullptr;
            if (!tab || width <= 0) {
              std::move(callback).Run(std::nullopt);
              return;
            }
            airframe_image_options_t options = {};
            options.format = AIRFRAME_IMAGE_JPEG;
            options.width = static_cast<uint32_t>(width);
            options.quality = 85;
            options.last_frame = true;
            airframe_tab_screenshot(tab->handle, &options, &OnImage,
                                    new ImageCallback(std::move(callback)));
          },
          weak_factory_.GetWeakPtr(), tab_id),
      std::move(callback));
}

std::optional<std::vector<uint8_t>> Tabs::TabFavicon(
    const std::string& tab_id) {
  return Favicon(tab_id);
}

void Tabs::BoardChanged(const std::string& tab_id) {
  if (Tab* tab = FindTab(tab_id)) {
    Changed(*tab);
  }
}

// ---- Viewers ------------------------------------------------------------

airframe_tab_t* Tabs::Handle(const std::string& tab_id) const {
  const Tab* tab = FindTab(tab_id);
  return tab ? tab->handle.get() : nullptr;
}

void Tabs::AddWatcher(const std::string& tab_id, Watcher* watcher) {
  if (Tab* tab = FindTab(tab_id)) {
    // Shown (again): Chrome's revisit count, and it's in the foreground.
    if (tab->watchers.empty()) {
      tab->revisits += tab->watched_once ? 1 : 0;
      tab->watched_once = true;
      tab->updated_unwatched = false;
    }
    Used(*tab);
    tab->watchers.AddObserver(watcher);
    Changed(*tab);  // window_open
    std::vector<base::OnceClosure> waiting = std::move(tab->on_watched);
    for (base::OnceClosure& run : waiting) {
      std::move(run).Run();
    }
  }
}

void Tabs::RemoveWatcher(const std::string& tab_id, Watcher* watcher) {
  if (Tab* tab = FindTab(tab_id)) {
    const std::string client = watcher->client();
    tab->watchers.RemoveObserver(watcher);
    // Its client's last viewer of the tab: it doesn't own it any more.
    bool more = false;
    for (const Watcher& other : tab->watchers) {
      more = more || other.client() == client;
    }
    if (!client.empty() && !more) {
      Unclaim(*tab, client);
    }
    Used(*tab);  // in the background from now
    Changed(*tab);
  }
}

// ---- Helpers ------------------------------------------------------------

Tabs::Tab* Tabs::FindTab(const std::string& id) const {
  auto it = tabs_.find(id);
  return it == tabs_.end() ? nullptr : it->second.get();
}

std::string Tabs::TabId(airframe_tab_t* handle) const {
  auto it = ids_.find(handle);
  return it == ids_.end() ? std::string() : it->second;
}

Tabs::Tab* Tabs::FindTab(airframe_tab_t* handle) const {
  auto it = ids_.find(handle);
  return it == ids_.end() ? nullptr : FindTab(it->second);
}

Tabs::Tab* Tabs::TabFrom(const base::DictValue& params,
                         const char* key) const {
  const std::string* id = params.FindString(key);
  return id ? FindTab(*id) : nullptr;
}

}  // namespace airside::server
