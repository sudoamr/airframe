#include "airside/server/boards.h"

#include <algorithm>
#include <utility>

#include "base/base64.h"
#include "base/files/file_util.h"
#include "base/files/important_file_writer.h"
#include "base/functional/bind.h"
#include "base/json/json_reader.h"
#include "base/json/json_writer.h"
#include "base/logging.h"
#include "base/strings/string_number_conversions.h"
#include "base/strings/string_util.h"
#include "base/task/thread_pool.h"
#include "net/base/url_util.h"
#include "url/gurl.h"

namespace airside::server {

namespace {

constexpr int kVersion = 1;
constexpr char kFileName[] = "Airside Boards.json";
constexpr char kShotsDir[] = "Airside Shots";
// The limits (docs/api.md, "Boards").
constexpr base::TimeDelta kKeepBoards = base::Days(30);
constexpr int64_t kShotBytes = 200 * 1024 * 1024;
constexpr int64_t kMemoryShotBytes = 64 * 1024 * 1024;
constexpr size_t kMaxNodes = 1000;
// A board_title finds a board that was used this recently.
constexpr base::TimeDelta kTitleReuse = base::Hours(12);
// An agent's run (Join::session) idle this long starts a new board.
constexpr base::TimeDelta kSessionIdle = base::Hours(1);

double Now() {
  return base::Time::Now().InSecondsFSinceUnixEpoch();
}

bool Skipped(const std::string& url) {
  // A new tab's empty page isn't a page of the run.
  return url.empty() || url == "about:blank";
}

// What a search asked, from its URL (the usual query keys).
std::string QueryOf(const std::string& url) {
  const GURL gurl(url);
  if (!gurl.is_valid() || !gurl.has_query()) {
    return std::string();
  }
  for (const char* key : {"q", "query", "search_query", "p", "k", "wd",
                          "text", "keyword", "keywords", "search", "ss"}) {
    std::string value;
    if (net::GetValueForKeyInQuery(gurl, key, &value)) {
      value = std::string(base::TrimWhitespaceASCII(value, base::TRIM_ALL));
      if (!value.empty()) {
        return value;
      }
    }
  }
  return std::string();
}

// The same document: the same address but for its fragment (a map's
// #zoom/lat/lng).
bool SameDocument(const std::string& a, const std::string& b) {
  const GURL x(a);
  const GURL y(b);
  return a == b || (x.is_valid() && y.is_valid() &&
                    x.GetWithoutRef() == y.GetWithoutRef());
}

// TabState's entry: the committed page (its url and title, not the
// address bar's).
struct Entry {
  int id = 0;
  std::string url;
  std::string title;
};
Entry EntryOf(const base::DictValue& state) {
  Entry entry;
  if (const base::DictValue* d = state.FindDict("entry")) {
    entry.id = d->FindInt("id").value_or(0);
    if (const std::string* url = d->FindString("url")) {
      entry.url = *url;
    }
    if (const std::string* title = d->FindString("title")) {
      entry.title = *title;
    }
  }
  return entry;
}

}  // namespace

struct Boards::Node {
  std::string id;  // "b_3.7"
  std::string tab;
  std::string url;
  std::string title;
  std::string favicon;  // its URL (favicons_), or ""
  double time = 0;
  std::string cause;
  std::string parent;
  int shot = 0;  // its shot's version (0: none)
  int64_t shot_size = 0;
  int vector = 0;  // its vector shot's version (0: none)
  int64_t vector_size = 0;
  // The history entries it is (in memory: they change on restarts).
  std::set<int> entries;
};

struct Boards::Board {
  std::string id;
  std::string group;  // shared session id; nodes and shots stay container-local
  std::string profile;
  std::string title;
  bool titled = false;  // named by someone, not from its first page
  double created = 0;
  double active = 0;
  bool closed = false;
  // The agent's run it is for (Join::session), if any.
  std::string session;
  std::vector<std::string> tabs;  // every tab it had, in order
  std::vector<std::unique_ptr<Node>> nodes;
  int next_node = 1;
  // Each tab's page as last saved (restored tabs come back to it).
  std::map<std::string, std::string> current;
  std::string json;  // as last sent
};

struct Boards::TabLog {
  std::string id;
  std::string board;
  std::string node;    // its page now
  std::string parent;  // where its first page came from
  std::string cause;   // the next page's, when the server sends it there
  std::string expected;  // the next page is this page again (tab.go_to_page)
  std::string from;      // the next page comes from this one (an agent said)
  base::TimeTicks used;  // when an agent last used it
  int commits = 0;
  int entry = 0;
  bool navigating = false;
  bool loading = false;
  int favicon_version = -1;
  // The site of the favicon it had when its page committed.
  std::string favicon_site;
  // When its page committed, and whether anyone acted on it since.
  base::TimeTicks committed_at;
  bool acted = false;
  base::OneShotTimer shoot;
  base::TimeTicks shot_at;
  // Its vector shots: the next one's timer, one running, and whether an
  // agent changed its page since the last.
  base::OneShotTimer vector_timer;
  bool vector_busy = false;
  bool changed_since_vector = false;
};

Boards::Boards(Profiles* profiles, Host* host, EmitCallback emit)
    : profiles_(profiles),
      host_(host),
      emit_(std::move(emit)),
      files_(base::ThreadPool::CreateSequencedTaskRunner(
          {base::MayBlock(), base::TaskShutdownBehavior::BLOCK_SHUTDOWN})) {
  prune_timer_.Start(FROM_HERE, base::Hours(1),
                     base::BindRepeating(&Boards::Prune,
                                         base::Unretained(this)));
}

Boards::~Boards() = default;

// ---- Saving -------------------------------------------------------------

void Boards::Restore() {
  for (const std::string& id : profiles_->Ids()) {
    ReadProfile(id);
  }
  Prune();
}

void Boards::ReadProfile(const std::string& profile_id) {
  const base::FilePath dir = profiles_->SavedDir(profile_id);
  std::string text;
  if (dir.empty() || !base::ReadFileToString(dir.Append(kFileName), &text)) {
    return;
  }
  std::optional<base::DictValue> saved =
      base::JSONReader::ReadDict(text, base::JSON_PARSE_RFC);
  const base::ListValue* boards = saved ? saved->FindList("boards") : nullptr;
  if (!boards || saved->FindInt("version").value_or(0) != kVersion) {
    LOG(ERROR) << "airside: can't read " << dir.Append(kFileName);
    return;
  }
  if (const base::DictValue* favicons = saved->FindDict("favicons")) {
    for (const auto [url, png] : *favicons) {
      if (!png.is_string()) {
        continue;
      }
      if (std::optional<std::vector<uint8_t>> bytes =
              base::Base64Decode(png.GetString())) {
        favicons_[profile_id][url] = std::move(*bytes);
      }
    }
  }
  for (const base::Value& value : *boards) {
    const base::DictValue* entry = value.GetIfDict();
    const std::string* id = entry ? entry->FindString("id") : nullptr;
    if (!id || id->empty() || boards_.contains(*id)) {
      continue;
    }
    auto text_of = [](const base::DictValue& dict, const char* key) {
      const std::string* found = dict.FindString(key);
      return found ? *found : std::string();
    };
    profiles_->ReserveId(*id);
    auto board = std::make_unique<Board>();
    board->id = *id;
    board->group = text_of(*entry, "group");
    if (board->group.empty()) {
      board->group = *id;  // existing single-container sessions
    }
    profiles_->ReserveId(board->group);
    groups_[board->group].push_back(*id);
    board->profile = profile_id;
    board->title = text_of(*entry, "title");
    board->titled = entry->FindBool("titled").value_or(false);
    board->created = entry->FindDouble("created").value_or(0);
    board->active = entry->FindDouble("active").value_or(board->created);
    board->closed = entry->FindBool("closed").value_or(false);
    board->session = text_of(*entry, "session");
    board->next_node = entry->FindInt("next_node").value_or(1);
    if (const base::ListValue* tabs = entry->FindList("tabs")) {
      for (const base::Value& tab : *tabs) {
        if (tab.is_string()) {
          board->tabs.push_back(tab.GetString());
        }
      }
    }
    if (const base::DictValue* current = entry->FindDict("current")) {
      for (const auto [tab, node] : *current) {
        if (node.is_string()) {
          board->current[tab] = node.GetString();
        }
      }
    }
    if (const base::ListValue* nodes = entry->FindList("nodes")) {
      for (const base::Value& n : *nodes) {
        const base::DictValue* d = n.GetIfDict();
        if (!d || !d->FindString("id")) {
          continue;
        }
        auto node = std::make_unique<Node>();
        node->id = text_of(*d, "id");
        node->tab = text_of(*d, "tab");
        node->url = text_of(*d, "url");
        node->title = text_of(*d, "title");
        node->favicon = text_of(*d, "favicon");
        node->time = d->FindDouble("time").value_or(0);
        node->cause = text_of(*d, "cause");
        node->parent = text_of(*d, "parent");
        node->shot = d->FindInt("shot").value_or(0);
        node->shot_size = static_cast<int64_t>(
            d->FindDouble("shot_size").value_or(0));
        node->vector = d->FindInt("vector").value_or(0);
        node->vector_size = static_cast<int64_t>(
            d->FindDouble("vector_size").value_or(0));
        board->nodes.push_back(std::move(node));
      }
    }
    Board& added = *board;
    boards_.emplace(added.id, std::move(board));
    added.json = base::WriteJson(BoardJson(added)).value_or("");
  }
}

void Boards::WillQuit() {
  if (quitting_) {
    return;
  }
  save_timer_.Stop();
  SaveNow();
  quitting_ = true;
}

void Boards::Changed(const std::string& profile_id) {
  if (quitting_ || profiles_->SavedDir(profile_id).empty()) {
    return;
  }
  unsaved_.insert(profile_id);
  if (!save_timer_.IsRunning()) {
    save_timer_.Start(FROM_HERE, base::Seconds(2),
                      base::BindOnce(&Boards::SaveNow, base::Unretained(this)));
  }
}

void Boards::SaveNow() {
  std::set<std::string> profiles = std::move(unsaved_);
  unsaved_.clear();
  for (const std::string& profile_id : profiles) {
    const base::FilePath dir = profiles_->SavedDir(profile_id);
    if (dir.empty()) {
      continue;
    }
    base::ListValue boards;
    std::set<std::string> used_favicons;
    for (const auto& [id, board] : boards_) {
      if (board->profile != profile_id) {
        continue;
      }
      base::ListValue tabs;
      for (const std::string& tab : board->tabs) {
        tabs.Append(tab);
      }
      base::DictValue current;
      for (const std::string& tab : board->tabs) {
        if (const TabLog* log = FindTab(tab); log && !log->node.empty()) {
          current.Set(tab, log->node);
        }
      }
      base::ListValue nodes;
      for (const auto& node : board->nodes) {
        base::DictValue d;
        d.Set("id", node->id);
        d.Set("tab", node->tab);
        d.Set("url", node->url);
        d.Set("title", node->title);
        if (!node->favicon.empty()) {
          d.Set("favicon", node->favicon);
          used_favicons.insert(node->favicon);
        }
        d.Set("time", node->time);
        d.Set("cause", node->cause);
        if (!node->parent.empty()) {
          d.Set("parent", node->parent);
        }
        if (node->shot) {
          d.Set("shot", node->shot);
          d.Set("shot_size", static_cast<double>(node->shot_size));
        }
        if (node->vector) {
          d.Set("vector", node->vector);
          d.Set("vector_size", static_cast<double>(node->vector_size));
        }
        nodes.Append(std::move(d));
      }
      boards.Append(base::DictValue()
                        .Set("id", board->id)
                        .Set("group", board->group)
                        .Set("title", board->title)
                        .Set("titled", board->titled)
                        .Set("created", board->created)
                        .Set("active", board->active)
                        .Set("closed", board->closed)
                        .Set("session", board->session)
                        .Set("next_node", board->next_node)
                        .Set("tabs", std::move(tabs))
                        .Set("current", std::move(current))
                        .Set("nodes", std::move(nodes)));
    }
    // Only the favicons a page still uses.
    base::DictValue favicons;
    auto& known = favicons_[profile_id];
    std::erase_if(known, [&](const auto& entry) {
      return !used_favicons.contains(entry.first);
    });
    for (const auto& [url, png] : known) {
      favicons.Set(url, base::Base64Encode(png));
    }
    std::string json = base::WriteJson(base::DictValue()
                                           .Set("version", kVersion)
                                           .Set("boards", std::move(boards))
                                           .Set("favicons", std::move(favicons)))
                           .value_or(std::string());
    if (json.empty()) {
      continue;
    }
    files_->PostTask(
        FROM_HERE,
        base::BindOnce(
            [](const base::FilePath& dir, const std::string& json) {
              if (!base::DirectoryExists(dir)) {
                return;  // the profile went
              }
              if (!base::ImportantFileWriter::WriteFileAtomically(
                      dir.Append(kFileName), json)) {
                LOG(ERROR) << "airside: can't write " << dir.Append(kFileName);
              }
            },
            dir, std::move(json)));
  }
}

// ---- Methods ------------------------------------------------------------

// static
bool Boards::Handles(const std::string& method) {
  return method.starts_with("board.");
}

void Boards::Call(const std::string& method,
                  const base::DictValue& params,
                  ResultCallback callback) {
  Result result =
      base::unexpected(Error{"unsupported", "unknown method " + method});
  if (method == "board.list") {
    result = base::Value(List(params.FindString("profile")));
  } else if (method == "board.get") {
    result = Get(params);
  } else if (method == "board.rename") {
    result = Rename(params);
  } else if (method == "board.close") {
    result = Close(params);
  } else if (method == "board.forget") {
    result = Forget(params);
  }
  std::move(callback).Run(std::move(result));
}

std::vector<Boards::Board*> Boards::Parts(const std::string& group) const {
  std::vector<Board*> parts;
  if (auto it = groups_.find(group); it != groups_.end()) {
    for (const auto& id : it->second) {
      parts.push_back(FindBoard(id));
    }
  }
  std::ranges::sort(parts, {}, &Board::created);
  return parts;
}

std::string Boards::SessionOf(const std::string& board_id) const {
  const Board* part = FindBoard(board_id);
  return part ? part->group : std::string();
}

base::ListValue Boards::List(const std::string* profile_id) const {
  std::vector<const Board*> list;
  for (const auto& [group, ids] : groups_) {
    auto parts = Parts(group);
    if (!profile_id || std::ranges::contains(parts, *profile_id, &Board::profile)) {
      list.push_back(*std::ranges::max_element(parts, {}, &Board::active));
    }
  }
  std::ranges::sort(list, std::greater<>(), &Board::active);
  base::ListValue out;
  for (const Board* board : list) {
    out.Append(BoardJson(*board));
  }
  return out;
}

Result Boards::Get(const base::DictValue& params) const {
  const auto* id = params.FindString("id");
  const auto parts = Parts(id ? *id : "");
  if (parts.empty()) {
    return base::unexpected(NotFound("session"));
  }
  base::DictValue d = BoardJson(*parts.front());
  std::vector<const Node*> pages;
  for (const auto* part : parts) {
    for (const auto& node : part->nodes) {
      pages.push_back(node.get());
    }
  }
  std::ranges::stable_sort(pages, {}, &Node::time);
  base::ListValue nodes;
  for (const auto* node : pages) {
    nodes.Append(NodeJson(*node));
  }
  d.Set("nodes", std::move(nodes));
  return base::Value(std::move(d));
}

Result Boards::Rename(const base::DictValue& params) {
  const auto* id = params.FindString("id");
  const auto parts = Parts(id ? *id : "");
  if (parts.empty()) {
    return base::unexpected(NotFound("session"));
  }
  const std::string* title = params.FindString("title");
  if (!title) {
    return base::unexpected(BadRequest("title is required"));
  }
  const std::string trimmed(base::TruncateUTF8ToByteSize(
      base::TrimWhitespaceASCII(*title, base::TRIM_ALL), 200));
  for (auto* part : parts) {
    part->titled = !trimmed.empty();
    part->title = trimmed;
    Retitle(*part);
    Changed(part->profile);
  }
  Emit(*parts.front());
  return base::Value(BoardJson(*parts.front()));
}

Result Boards::Close(const base::DictValue& params) {
  const auto* id = params.FindString("id");
  const auto parts = Parts(id ? *id : "");
  if (parts.empty()) {
    return base::unexpected(NotFound("session"));
  }
  std::vector<std::string> tabs;
  for (auto* part : parts) {
    part->closed = true;
    tabs.insert(tabs.end(), part->tabs.begin(), part->tabs.end());
    Changed(part->profile);
  }
  // A temporary container can disappear synchronously as its tabs close.
  host_->CloseTabsNow(tabs);
  auto remaining = Parts(*id);
  if (remaining.empty()) {
    return base::Value(base::DictValue());
  }
  Emit(*remaining.front());
  return base::Value(BoardJson(*remaining.front()));
}

Result Boards::Forget(const base::DictValue& params) {
  auto result = Close(params);
  if (!result.has_value()) {
    return result;
  }
  const auto* id = params.FindString("id");
  if (groups_.contains(*id)) {
    const auto histories = groups_.at(*id);
    for (const auto& history : histories) {
      RemoveBoard(history);
    }
  }
  return base::Value(base::DictValue());
}

void Boards::RemoveBoard(const std::string& id) {
  auto it = boards_.find(id);
  if (it == boards_.end()) {
    return;
  }
  std::unique_ptr<Board> board = std::move(it->second);
  boards_.erase(it);
  auto& members = groups_.at(board->group);
  std::erase(members, id);
  if (members.empty()) {
    groups_.erase(board->group);
  }
  std::vector<base::FilePath> files;
  for (const auto& node : board->nodes) {
    if (node->shot) {
      memory_shots_.erase(node->id);
      files.push_back(ShotPath(*board, *node));
    }
    if (node->vector) {
      memory_shots_.erase(node->id + ".pdf");
      files.push_back(ShotPath(*board, *node, /*vector=*/true));
    }
  }
  // Its tabs that are still open (closing) aren't on a board any more.
  for (auto& [tab_id, log] : tabs_) {
    if (log->board == id) {
      log->board.clear();
      log->node.clear();
    }
  }
  files_->PostTask(FROM_HERE,
                   base::BindOnce(
                       [](const std::vector<base::FilePath>& files) {
                         for (const base::FilePath& file : files) {
                           if (!file.empty()) {
                             base::DeleteFile(file);
                           }
                         }
                       },
                       std::move(files)));
  auto remaining = Parts(board->group);
  if (remaining.empty()) {
    emit_.Run(base::DictValue()
                  .Set("type", "board.forgotten")
                  .Set("id", board->group)
                  .Set("profile", board->profile));
  } else {
    Emit(*remaining.front());
  }
  Changed(board->profile);
}

void Boards::ProfileGone(const std::string& profile_id) {
  std::vector<std::string> ids;
  for (const auto& [id, board] : boards_) {
    if (board->profile == profile_id) {
      ids.push_back(id);
    }
  }
  for (const std::string& id : ids) {
    RemoveBoard(id);
  }
  favicons_.erase(profile_id);
  unsaved_.erase(profile_id);
}

void Boards::Prune() {
  const double cutoff = Now() - kKeepBoards.InSecondsF();
  std::vector<std::string> old;
  for (const auto& [id, board] : boards_) {
    // (At start, the tabs saved open on it are about to come back.)
    const bool open =
        !board->current.empty() ||
        std::ranges::any_of(board->tabs, [&](const std::string& tab) {
          return IsOpen(tab);
        });
    if (!open && board->active < cutoff) {
      old.push_back(id);
    }
  }
  for (const std::string& id : old) {
    LOG(INFO) << "airside: board " << id << " is over 30 days old: it goes";
    RemoveBoard(id);
  }
}

// ---- Tabs ---------------------------------------------------------------

std::string Boards::ProfileOf(const std::string& id) const {
  const Board* board = FindBoard(id);
  return board ? board->profile : std::string();
}

Boards::Board& Boards::NewBoard(const std::string& profile_id,
                                const std::string& title,
                                const std::string& group) {
  auto board = std::make_unique<Board>();
  board->id = profiles_->NewId("b_");
  board->group = group.empty() ? board->id : group;
  groups_[board->group].push_back(board->id);
  board->profile = profile_id;
  board->title = std::string(base::TruncateUTF8ToByteSize(title, 200));
  board->titled = !title.empty();
  board->created = Now();
  board->active = board->created;
  Board& added = *board;
  boards_.emplace(added.id, std::move(board));
  Emit(added, /*created=*/group.empty());
  Changed(profile_id);
  return added;
}

std::string Boards::BoardFor(const Join& join,
                             const std::string& profile_id) const {
  if (!join.board.empty()) {
    for (const auto* part : Parts(join.board)) {
      if (part->profile == profile_id) {
        return part->id;
      }
    }
    return {};
  }
  const Board* found = nullptr;
  if (!join.title.empty()) {
    // The latest open board with that title, used lately.
    const double since = Now() - kTitleReuse.InSecondsF();
    for (const auto& [id, b] : boards_) {
      if (b->profile == profile_id && !b->closed && b->titled &&
          b->title == join.title && b->active >= since &&
          (!found || b->active > found->active)) {
        found = b.get();
      }
    }
  } else if (!join.session.empty()) {
    // The agent's run's board, if it was used in the last hour.
    const double since = Now() - kSessionIdle.InSecondsF();
    for (const auto& [id, b] : boards_) {
      if (b->profile == profile_id && !b->closed &&
          b->session == join.session && b->active >= since &&
          (!found || b->active > found->active)) {
        found = b.get();
      }
    }
  }
  return found ? found->id : std::string();
}

void Boards::TabUsed(const std::string& tab_id) {
  TabLog* log = FindTab(tab_id);
  Board* board = log ? FindBoard(log->board) : nullptr;
  if (!board) {
    return;
  }
  log->used = base::TimeTicks::Now();
  // Its board is in use (not an event each time: a minute at a time).
  const double now = Now();
  if (now - board->active > 60) {
    board->active = now;
    Emit(*board);
    Changed(board->profile);
  }
}

std::vector<std::string> Boards::TabsByUse(const std::string& board_id,
                                           const std::string& except) const {
  const Board* board = FindBoard(board_id);
  if (!board) {
    return {};
  }
  std::vector<const TabLog*> logs;
  for (const std::string& tab : board->tabs) {
    const TabLog* log = FindTab(tab);
    if (log && tab != except && FindNode(log->node)) {
      logs.push_back(log);
    }
  }
  std::ranges::stable_sort(logs, [](const TabLog* a, const TabLog* b) {
    return a->used > b->used;
  });
  std::vector<std::string> out;
  for (const TabLog* log : logs) {
    out.push_back(log->id);
  }
  return out;
}

void Boards::FoundFrom(const std::string& tab_id, const std::string& node_id) {
  TabLog* log = FindTab(tab_id);
  Board* board = log ? FindBoard(log->board) : nullptr;
  if (!board || BoardOfNode(node_id) != board->id) {
    return;
  }
  Node* first = FindNode(log->node);
  if (!first) {
    log->parent = node_id;  // its first page hasn't come yet
    return;
  }
  // It has: that page, if it's still the tab's first and has no parent.
  if (first->tab == tab_id && first->parent.empty() && first->id != node_id &&
      std::ranges::count(board->nodes, tab_id, &Node::tab) == 1) {
    first->parent = node_id;
    EmitNode(*board, *first);
    Emit(*board);
    Changed(board->profile);
  }
}

void Boards::TabAdded(const std::string& tab_id,
                      const std::string& profile_id,
                      const Join& join) {
  auto log = std::make_unique<TabLog>();
  log->id = tab_id;
  Board* board = nullptr;
  if (join.restored) {
    // The board it was on, at the page it was at.
    for (auto& [id, b] : boards_) {
      if (b->profile == profile_id &&
          std::ranges::find(b->tabs, tab_id) != b->tabs.end()) {
        board = b.get();
        auto current = b->current.find(tab_id);
        if (current != b->current.end() && FindNode(current->second)) {
          log->node = current->second;
        }
      }
    }
    if (!board) {
      // A tab saved before boards: a board of its own, its page on it.
      board = &NewBoard(profile_id, std::string());
      board->tabs.push_back(tab_id);
      if (!Skipped(join.url)) {
        if (Node* node = AddNode(*board, tab_id, std::string(), "open",
                                 join.url, join.page_title)) {
          log->node = node->id;
        }
      }
      Retitle(*board);
    }
  } else {
    if (Node* again = FindNode(join.page); again && !IsOpen(again->tab)) {
      // A closed tab's page, opened again: the same page, now this tab's
      // (one card, alive again), not a new one.
      board = FindBoard(BoardOfNode(again->id));
      again->tab = tab_id;
      again->entries.clear();
      log->node = again->id;
      log->expected = again->id;
      log->parent = again->parent;
      EmitNode(*board, *again);
    }
    if (const Node* from = FindNode(join.from); !board && from) {
      // Where the agent said it comes from: that page's board.
      board = FindBoard(BoardOfNode(from->id));
      log->parent = from->id;
    }
    if (!board && !join.opener.empty()) {
      // A tab a page opened: on its opener's board, from its page.
      if (const TabLog* opener = FindTab(join.opener)) {
        board = FindBoard(opener->board);
        log->parent = opener->node;
      }
    }
    if (!board) {
      board = FindBoard(BoardFor(join, profile_id));
    }
    if (!board) {
      const auto parts = Parts(join.board);
      const auto& title = !parts.empty() && parts.front()->titled
                              ? parts.front()->title
                              : join.title;
      board = &NewBoard(profile_id, title, join.board);
    }
    // An agent's run stays on this board (its next tabs, unless it says).
    if (!join.session.empty()) {
      board->session = join.session;
    }
    board->closed = false;
    board->tabs.push_back(tab_id);
    log->cause = join.cause;
  }
  if (!join.restored) {
    board->active = Now();  // (a tab coming back after a restart isn't use)
  }
  log->board = board->id;
  tabs_[tab_id] = std::move(log);
  Emit(*board);
  Changed(board->profile);
}

void Boards::ExpectCause(const std::string& tab_id, const std::string& cause) {
  if (TabLog* log = FindTab(tab_id)) {
    log->cause = cause;
  }
}

void Boards::TabState(const std::string& tab_id, const base::DictValue& state) {
  TabLog* log = FindTab(tab_id);
  if (!log || !state.FindBool("loaded").value_or(true)) {
    return;  // a restored or discarded tab: its page comes when it loads
  }
  const bool navigating = state.FindBool("navigating").value_or(false);
  const bool loading = state.FindBool("loading").value_or(false);
  if (navigating && !log->navigating && !log->node.empty() &&
      base::TimeTicks::Now() - log->shot_at > base::Milliseconds(500)) {
    // It's leaving its page: the page as it was left (still on screen
    // until the next one commits).
    ShootSoon(*log, base::TimeDelta(), log->node);
  }
  log->navigating = navigating;
  const int commits = state.FindInt("commits").value_or(0);
  const Entry current_entry = EntryOf(state);
  const int entry = current_entry.id;
  if (commits != log->commits) {
    log->commits = commits;
    Committed(*log, state);
  } else if (entry && entry != log->entry) {
    // Within the page (pushState, a fragment), or Back to such an entry.
    Board* board = FindBoard(log->board);
    Node* found = nullptr;
    if (board) {
      for (const auto& node : board->nodes) {
        if (node->tab == log->id && node->entries.contains(entry)) {
          found = node.get();
        }
      }
    }
    if (found) {
      log->node = found->id;
    } else if (Node* node = FindNode(log->node)) {
      node->entries.insert(entry);
    }
    log->entry = entry;
    host_->BoardChanged(log->id);
  }
  // Its page now: url and title (the title comes after the commit; a
  // page's own pushState changes its url).
  Node* node = FindNode(log->node);
  Board* board = FindBoard(log->board);
  if (node && board && node->tab == log->id && entry &&
      node->entries.contains(entry)) {
    bool changed = false;
    if (!Skipped(current_entry.url) && current_entry.url != node->url) {
      node->url = current_entry.url;
      changed = true;
    }
    if (current_entry.title != node->title) {
      node->title = current_entry.title;
      changed = true;
    }
    const base::DictValue* favicon = state.FindDict("favicon");
    const int version = favicon ? favicon->FindInt("version").value_or(0) : -1;
    if (favicon && version != log->favicon_version) {
      log->favicon_version = version;
      const std::string* favicon_url = favicon->FindString("url");
      std::optional<std::vector<uint8_t>> png = host_->TabFavicon(log->id);
      if (favicon_url && png && !png->empty()) {
        favicons_[board->profile][*favicon_url] = std::move(*png);
        if (node->favicon != *favicon_url) {
          node->favicon = *favicon_url;
          changed = true;
        }
      }
    }
    if (changed) {
      Retitle(*board);
      EmitNode(*board, *node);
      Emit(*board);
      Changed(board->profile);
    }
  }
  // Settled: capture both previews from the same frame.
  if (log->loading && !loading) {
    VectorSoon(*log, base::Seconds(1));
  }
  log->loading = loading;
}

void Boards::Committed(TabLog& log, const base::DictValue& state) {
  Board* board = FindBoard(log.board);
  const Entry committed = EntryOf(state);
  const std::string& url = committed.url;
  const int entry = committed.id;
  std::string cause = std::move(log.cause);
  log.cause.clear();
  const std::string expected = std::move(log.expected);
  log.expected.clear();
  const std::string from = std::move(log.from);
  log.from.clear();
  log.entry = entry;
  // The tab still shows the page before's favicon until this one's comes:
  // only a newer one is this page's (or the same site's, below).
  const base::DictValue* favicon = state.FindDict("favicon");
  log.favicon_version = favicon ? favicon->FindInt("version").value_or(0) : -1;
  log.favicon_site = log.favicon_version >= 0 && favicon->FindString("url")
                         ? GURL(*favicon->FindString("url")).host()
                         : std::string();
  // The page went on by itself within moments of coming, no one acting on
  // it: a redirect, the same page to a person.
  const bool redirect =
      state.FindBool("replaced").value_or(false) ||
      (!log.acted && !log.committed_at.is_null() &&
       base::TimeTicks::Now() - log.committed_at < base::Seconds(3));
  log.committed_at = base::TimeTicks::Now();
  log.acted = false;
  log.changed_since_vector = false;  // another page
  if (!board || Skipped(url)) {
    return;
  }
  board->active = Now();
  // A page it was on before (Back, Forward, a reload): that node again.
  Node* current = FindNode(log.node);
  Node* found = nullptr;
  if (Node* wanted = FindNode(expected);
      wanted && wanted->tab == log.id && SameDocument(wanted->url, url)) {
    found = wanted;  // where tab.go_to_page sent it
  }
  for (const auto& node : board->nodes) {
    if (node->tab == log.id && entry && node->entries.contains(entry)) {
      found = node.get();
    }
  }
  if (!found && current && current->tab == log.id &&
      SameDocument(current->url, url) && from.empty()) {
    // Reloaded, the same address again (typed, or an agent's go), or a
    // restored tab's page loaded: the same page.
    found = current;
  }
  if (!found) {
    // A page next to this one in the tab, again: Back or Forward to a page
    // this tab had before a restart (its entries are new), or its address
    // (Airside's ‹ › where the tab's history doesn't reach).
    for (const auto& node : board->nodes) {
      if (node->tab == log.id && node->url == url && current &&
          (node->id == current->parent || node->parent == current->id)) {
        found = node.get();
      }
    }
  }
  if (!found && current && current->tab == log.id && redirect &&
      cause.empty()) {
    // A script's redirect or location.replace: the same page, moved on.
    current->url = url;
    current->title = committed.title;
    current->entries.insert(entry);
    Retitle(*board);
    EmitNode(*board, *current);
    Emit(*board);
    host_->BoardChanged(log.id);
    Changed(board->profile);
    return;
  }
  if (found) {
    found->entries.insert(entry);
    log.node = found->id;
    Emit(*board);
    host_->BoardChanged(log.id);
    Changed(board->profile);
    return;
  }
  // Where it came from: where the agent said, else the page before it in
  // the tab, else (its first page) its opener's.
  const Node* said = FindNode(from);
  const std::string parent =
      said && BoardOfNode(said->id) == board->id ? said->id
      : current && current->tab == log.id ? current->id
                                           : log.parent;
  if (cause.empty()) {
    cause = parent.empty() && log.node.empty() ? "open" : "link";
  }
  Node* node = AddNode(*board, log.id, parent, cause, url,
                       committed.title);
  if (!node) {
    return;
  }
  node->entries.insert(entry);
  log.node = node->id;
  // The same site's favicon is this page's too.
  if (!log.favicon_site.empty() && GURL(url).host() == log.favicon_site) {
    log.favicon_version = -1;
  }
  // Its first shots once it has drawn, loaded or not (a page left quickly,
  // or one that keeps loading, still gets them).
  VectorSoon(log, base::Seconds(1));
  Retitle(*board);
  EmitNode(*board, *node);
  Emit(*board);
  host_->BoardChanged(log.id);
  Changed(board->profile);
}

Boards::Node* Boards::AddNode(Board& board,
                              const std::string& tab_id,
                              const std::string& parent,
                              const std::string& cause,
                              const std::string& url,
                              const std::string& title) {
  if (board.nodes.size() >= kMaxNodes) {
    LOG(WARNING) << "airside: board " << board.id << " has "
                 << kMaxNodes << " pages: no more are kept";
    return nullptr;
  }
  auto node = std::make_unique<Node>();
  node->id = board.id + "." + base::NumberToString(board.next_node++);
  node->tab = tab_id;
  node->url = url;
  node->title = title;
  node->time = Now();
  node->cause = cause;
  node->parent = parent;
  board.nodes.push_back(std::move(node));
  return board.nodes.back().get();
}

void Boards::Retitle(Board& board) {
  if (board.titled || board.nodes.empty()) {
    return;
  }
  const Node& first = *board.nodes.front();
  std::string title = QueryOf(first.url);
  if (title.empty()) {
    title = first.title;
  }
  if (title.empty()) {
    const GURL url(first.url);
    title = url.has_host() ? std::string(url.host()) : first.url;
  }
  board.title = std::string(base::TruncateUTF8ToByteSize(title, 200));
}

void Boards::Leaving(const std::string& tab_id) {
  TabLog* log = FindTab(tab_id);
  if (log) {
    log->acted = true;
  }
  if (log && !log->node.empty() &&
      base::TimeTicks::Now() - log->shot_at > base::Milliseconds(500)) {
    Shoot(tab_id, log->node);
  }
}

void Boards::TabActed(const std::string& tab_id) {
  if (TabLog* log = FindTab(tab_id)) {
    log->acted = true;
    log->changed_since_vector = true;
    // What the action did to the page (a field filled in, a menu open).
    VectorSoon(*log, base::Milliseconds(800));
    if (Board* board = FindBoard(log->board)) {
      const double now = Now();
      // Not an event per action: the board's time moves a minute at a time.
      if (now - board->active > 60) {
        board->active = now;
        Emit(*board);
        Changed(board->profile);
      } else {
        board->active = now;
      }
    }
  }
}

void Boards::TabClosed(const std::string& tab_id) {
  auto it = tabs_.find(tab_id);
  if (it == tabs_.end()) {
    return;
  }
  const std::string board_id = it->second->board;
  tabs_.erase(it);
  if (Board* board = FindBoard(board_id)) {
    board->current.erase(tab_id);
    board->active = Now();
    Emit(*board);
    Changed(board->profile);
  }
}

std::vector<int> Boards::EntriesOf(const std::string& node_id) const {
  const Node* node = FindNode(node_id);
  if (!node) {
    return {};
  }
  return std::vector<int>(node->entries.rbegin(), node->entries.rend());
}

std::string Boards::UrlOf(const std::string& node_id) const {
  const Node* node = FindNode(node_id);
  return node ? node->url : std::string();
}

std::string Boards::ResolveFrom(const std::string& from) const {
  if (const TabLog* log = FindTab(from)) {
    return FindNode(log->node) ? log->node : std::string();
  }
  return FindNode(from) ? from : std::string();
}

void Boards::ExpectFrom(const std::string& tab_id, const std::string& node_id) {
  if (TabLog* log = FindTab(tab_id)) {
    log->from = node_id;
  }
}

std::string Boards::TabOfNode(const std::string& node_id) const {
  const Node* node = FindNode(node_id);
  return node ? node->tab : std::string();
}

std::string Boards::ParentOf(const std::string& node_id) const {
  const Node* node = FindNode(node_id);
  return node ? node->parent : std::string();
}

std::string Boards::BoardOfNode(const std::string& node_id) const {
  return FindNode(node_id) ? node_id.substr(0, node_id.find('.'))
                            : std::string();
}

void Boards::ExpectPage(const std::string& tab_id, const std::string& node_id) {
  if (TabLog* log = FindTab(tab_id)) {
    log->expected = node_id;
  }
}

std::string Boards::BoardOf(const std::string& tab_id) const {
  const TabLog* log = FindTab(tab_id);
  return log ? log->board : std::string();
}

std::string Boards::NodeOf(const std::string& tab_id) const {
  const TabLog* log = FindTab(tab_id);
  return log ? log->node : std::string();
}

// ---- Shots --------------------------------------------------------------

void Boards::ShootSoon(TabLog& log,
                       base::TimeDelta delay,
                       const std::string& node) {
  log.shoot.Start(FROM_HERE, delay,
                  base::BindOnce(&Boards::Shoot, base::Unretained(this),
                                 log.id, node));
}

void Boards::Shoot(const std::string& tab_id, const std::string& node) {
  TabLog* log = FindTab(tab_id);
  const std::string node_id = node.empty() && log ? log->node : node;
  if (!log || node_id.empty()) {
    return;
  }
  log->shot_at = base::TimeTicks::Now();
  // The page changed since its vector shot: this one shows it as it is.
  const bool stale = log->changed_since_vector && node_id == log->node;
  host_->PageShot(tab_id, base::BindOnce(&Boards::OnShot,
                                         weak_factory_.GetWeakPtr(), node_id,
                                         stale));
}

void Boards::VectorSoon(TabLog& log, base::TimeDelta delay) {
  log.vector_timer.Start(FROM_HERE, delay,
                         base::BindOnce(&Boards::ShootVector,
                                        base::Unretained(this), log.id));
}

void Boards::ShootVector(const std::string& tab_id) {
  TabLog* log = FindTab(tab_id);
  if (!log || log->node.empty() || log->navigating) {
    return;
  }
  if (log->vector_busy) {
    VectorSoon(*log, base::Seconds(1));  // after the one running
    return;
  }
  log->vector_busy = true;
  log->changed_since_vector = false;
  host_->PageVector(tab_id, base::BindOnce(&Boards::OnVector,
                                           weak_factory_.GetWeakPtr(), tab_id,
                                           log->node));
}

void Boards::OnVector(std::string tab_id,
                      std::string node_id,
                      PagePreview preview) {
  TabLog* log = FindTab(tab_id);
  if (log) {
    log->vector_busy = false;
  }
  // A newer navigation or action schedules its own shot. Never replace the
  // final frame captured on departure with an older worker result.
  if (!log || log->node != node_id || log->navigating ||
      log->changed_since_vector) {
    return;
  }
  if (preview.jpeg) {
    log->shot_at = base::TimeTicks::Now();
    OnShot(node_id, /*stale_vector=*/!preview.pdf, std::move(preview.jpeg));
  } else {
    // A missing or unsupported recording still gets a conventional preview.
    Shoot(tab_id, node_id);
  }
  auto& pdf = preview.pdf;
  Node* node = FindNode(node_id);
  Board* board =
      node ? FindBoard(node_id.substr(0, node_id.find('.'))) : nullptr;
  if (!node || !board || !pdf || pdf->empty()) {
    return;
  }
  ++node->vector;
  node->vector_size = static_cast<int64_t>(pdf->size());
  const base::FilePath path = ShotPath(*board, *node, /*vector=*/true);
  if (path.empty()) {
    memory_shots_[node->id + ".pdf"] = std::move(*pdf);
  } else {
    files_->PostTask(
        FROM_HERE,
        base::BindOnce(
            [](const base::FilePath& path, const std::vector<uint8_t>& pdf) {
              if (!base::DirectoryExists(path.DirName().DirName())) {
                return;  // the profile went
              }
              base::CreateDirectory(path.DirName());
              if (!base::WriteFile(path, pdf)) {
                LOG(ERROR) << "airside: can't write " << path;
              }
            },
            path, std::move(*pdf)));
  }
  EmitNode(*board, *node);
  Emit(*board);
  Changed(board->profile);
  TrimShots(board->profile);
}

void Boards::DropVector(Node& node, const Board& board) {
  if (!node.vector) {
    return;
  }
  const base::FilePath path = ShotPath(board, node, /*vector=*/true);
  node.vector = 0;
  node.vector_size = 0;
  memory_shots_.erase(node.id + ".pdf");
  if (!path.empty()) {
    files_->PostTask(FROM_HERE,
                     base::BindOnce(base::IgnoreResult(&base::DeleteFile),
                                    path));
  }
}

void Boards::OnShot(std::string node_id,
                    bool stale_vector,
                    std::optional<std::vector<uint8_t>> jpeg) {
  Node* node = FindNode(node_id);
  Board* board = node ? FindBoard(node_id.substr(0, node_id.find('.')))
                      : nullptr;
  if (!node || !board || !jpeg || jpeg->empty()) {
    return;
  }
  ++node->shot;
  node->shot_size = static_cast<int64_t>(jpeg->size());
  if (stale_vector) {
    DropVector(*node, *board);
  }
  const base::FilePath path = ShotPath(*board, *node);
  if (path.empty()) {
    memory_shots_[node->id] = std::move(*jpeg);
  } else {
    files_->PostTask(
        FROM_HERE,
        base::BindOnce(
            [](const base::FilePath& path, const std::vector<uint8_t>& jpeg) {
              if (!base::DirectoryExists(path.DirName().DirName())) {
                return;  // the profile went
              }
              base::CreateDirectory(path.DirName());
              if (!base::WriteFile(path, jpeg)) {
                LOG(ERROR) << "airside: can't write " << path;
              }
            },
            path, std::move(*jpeg)));
  }
  EmitNode(*board, *node);
  Emit(*board);
  Changed(board->profile);
  TrimShots(board->profile);
}

void Boards::TrimShots(const std::string& profile_id) {
  const int64_t limit = profiles_->SavedDir(profile_id).empty()
                            ? kMemoryShotBytes
                            : kShotBytes;
  struct Kept {
    raw_ptr<Node> node;
    raw_ptr<Board> board;
    bool open;
  };
  std::vector<Kept> shots;
  int64_t total = 0;
  for (auto& [id, board] : boards_) {
    if (board->profile != profile_id) {
      continue;
    }
    const bool open = std::ranges::any_of(
        board->tabs, [&](const std::string& tab) { return IsOpen(tab); });
    for (auto& node : board->nodes) {
      if (node->shot || node->vector) {
        total += node->shot_size + node->vector_size;
        shots.push_back({node.get(), board.get(), open});
      }
    }
  }
  if (total <= limit) {
    return;
  }
  // Closed boards' oldest first, then open boards' oldest.
  std::ranges::sort(shots, [](const Kept& a, const Kept& b) {
    if (a.open != b.open) {
      return !a.open;
    }
    return a.node->time < b.node->time;
  });
  for (const Kept& kept : shots) {
    if (total <= limit * 9 / 10) {
      break;
    }
    // Its vector shot first, then its picture.
    if (kept.node->vector) {
      total -= kept.node->vector_size;
      DropVector(*kept.node, *kept.board);
      EmitNode(*kept.board, *kept.node);
      continue;
    }
    total -= kept.node->shot_size;
    DropShot(*kept.node, *kept.board);
  }
}

void Boards::DropShot(Node& node, const Board& board) {
  const base::FilePath path = ShotPath(board, node);
  node.shot = 0;
  node.shot_size = 0;
  memory_shots_.erase(node.id);
  DropVector(node, board);
  if (!path.empty()) {
    files_->PostTask(FROM_HERE,
                     base::BindOnce(base::IgnoreResult(&base::DeleteFile),
                                    path));
  }
  EmitNode(board, node);
}

base::FilePath Boards::ShotPath(const Board& board,
                                const Node& node,
                                bool vector) const {
  const base::FilePath dir = profiles_->SavedDir(board.profile);
  return dir.empty() ? base::FilePath()
                     : dir.Append(kShotsDir)
                           .Append(node.id + (vector ? ".pdf" : ".jpg"));
}

void Boards::Shot(const std::string& name, ImageCallback callback) {
  // "<node>": its JPEG; "<node>.pdf": its vector shot.
  const bool vector = name.ends_with(".pdf");
  const std::string node_id =
      vector ? name.substr(0, name.size() - 4) : name;
  const Node* node = FindNode(node_id);
  const Board* board =
      node ? FindBoard(node_id.substr(0, node_id.find('.'))) : nullptr;
  if (!node || !board || !(vector ? node->vector : node->shot)) {
    std::move(callback).Run(std::nullopt);
    return;
  }
  auto memory = memory_shots_.find(name);
  if (memory != memory_shots_.end()) {
    std::move(callback).Run(memory->second);
    return;
  }
  const base::FilePath path = ShotPath(*board, *node, vector);
  if (path.empty()) {
    std::move(callback).Run(std::nullopt);
    return;
  }
  // Read after any write of it still to do.
  files_->PostTaskAndReplyWithResult(
      FROM_HERE,
      base::BindOnce(
          [](const base::FilePath& path)
              -> std::optional<std::vector<uint8_t>> {
            return base::ReadFileToBytes(path);
          },
          path),
      std::move(callback));
}

std::optional<std::vector<uint8_t>> Boards::Favicon(
    const std::string& node_id) {
  const Node* node = FindNode(node_id);
  const Board* board =
      node ? FindBoard(node_id.substr(0, node_id.find('.'))) : nullptr;
  if (!node || !board || node->favicon.empty()) {
    return std::nullopt;
  }
  auto profile = favicons_.find(board->profile);
  if (profile == favicons_.end()) {
    return std::nullopt;
  }
  auto png = profile->second.find(node->favicon);
  if (png == profile->second.end()) {
    return std::nullopt;
  }
  return png->second;
}

// ---- JSON ---------------------------------------------------------------

bool Boards::IsOpen(const std::string& tab_id) const {
  return tabs_.contains(tab_id);
}

base::DictValue Boards::BoardJson(const Board& board) const {
  const auto parts = Parts(board.group);
  const Board& first = *parts.front();
  base::DictValue d;
  d.Set("id", board.group);
  if (parts.size() == 1) {
    d.Set("profile", first.profile);  // legacy clients
  }
  d.Set("title", first.title);
  d.Set("titled", first.titled);
  d.Set("created", first.created);
  d.Set("active", (*std::ranges::max_element(parts, {}, &Board::active))->active);
  d.Set("closed", std::ranges::all_of(parts, &Board::closed));
  base::ListValue containers;
  base::ListValue tabs;
  base::ListValue open;
  base::DictValue current;
  std::vector<const Node*> latest;
  for (const auto* part : parts) {
    containers.Append(part->profile);
    for (const auto& node : part->nodes) {
      latest.push_back(node.get());
    }
    for (const auto& tab : part->tabs) {
      tabs.Append(tab);
      if (const TabLog* log = FindTab(tab)) {
        open.Append(tab);
        if (!log->node.empty()) {
          current.Set(tab, log->node);
        }
      }
    }
  }
  d.Set("containers", std::move(containers));
  d.Set("tabs", std::move(tabs));
  d.Set("open_tabs", std::move(open));
  d.Set("current", std::move(current));
  d.Set("pages", static_cast<int>(latest.size()));
  // The pile on Home: the latest pages (each tab's page now first), up to
  // three, those with a shot.
  std::vector<const Node*> pile;
  auto add = [&](const Node* node) {
    if (node && (node->shot || node->vector) && pile.size() < 3 &&
        std::ranges::find(pile, node) == pile.end()) {
      pile.push_back(node);
    }
  };
  std::ranges::sort(latest, [](const Node* a, const Node* b) {
    return a->time > b->time;
  });
  for (const Node* node : latest) {
    add(node);
  }
  base::ListValue piled;
  for (const Node* node : pile) {
    piled.Append(NodeJson(*node));
  }
  d.Set("pile", std::move(piled));
  return d;
}

base::DictValue Boards::NodeJson(const Node& node) const {
  base::DictValue d;
  d.Set("id", node.id);
  d.Set("profile", ProfileOf(node.id.substr(0, node.id.find('.'))));
  d.Set("tab", node.tab);
  d.Set("url", node.url);
  d.Set("title", node.title);
  d.Set("favicon", node.favicon.empty()
                       ? base::Value()
                       : base::Value("/favicon/" + node.id));
  d.Set("time", node.time);
  d.Set("cause", node.cause);
  d.Set("parent", node.parent.empty() ? base::Value() : base::Value(node.parent));
  d.Set("shot", node.shot ? base::Value("/shot/" + node.id + "?v=" +
                                        base::NumberToString(node.shot))
                          : base::Value());
  d.Set("vector", node.vector
                      ? base::Value("/shot/" + node.id + ".pdf?v=" +
                                    base::NumberToString(node.vector))
                      : base::Value());
  return d;
}

void Boards::Emit(Board& board, bool created) {
  base::DictValue json = BoardJson(board);
  std::string text = base::WriteJson(json).value_or("");
  Board& representative = *Parts(board.group).front();
  if (!created && text == representative.json) {
    return;
  }
  representative.json = std::move(text);
  emit_.Run(base::DictValue()
                .Set("type", created ? "board.created" : "board.updated")
                .Set("board", std::move(json)));
}

void Boards::EmitNode(const Board& board, const Node& node) {
  emit_.Run(base::DictValue()
                .Set("type", "board.page")
                .Set("board", board.group)
                .Set("page", NodeJson(node)));
}

// ---- Helpers ------------------------------------------------------------

Boards::Board* Boards::FindBoard(const std::string& id) const {
  auto it = boards_.find(id);
  return it == boards_.end() ? nullptr : it->second.get();
}

Boards::Node* Boards::FindNode(const std::string& id) const {
  const size_t dot = id.find('.');
  const Board* board =
      dot == std::string::npos ? nullptr : FindBoard(id.substr(0, dot));
  if (!board) {
    return nullptr;
  }
  for (const auto& node : board->nodes) {
    if (node->id == id) {
      return node.get();
    }
  }
  return nullptr;
}

Boards::TabLog* Boards::FindTab(const std::string& tab_id) const {
  auto it = tabs_.find(tab_id);
  return it == tabs_.end() ? nullptr : it->second.get();
}

}  // namespace airside::server
