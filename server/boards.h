#ifndef AIRSIDE_SERVER_BOARDS_H_
#define AIRSIDE_SERVER_BOARDS_H_

#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "base/files/file_path.h"
#include "base/functional/callback.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/scoped_refptr.h"
#include "base/memory/weak_ptr.h"
#include "base/task/sequenced_task_runner.h"
#include "base/time/time.h"
#include "base/timer/timer.h"
#include "base/values.h"
#include "airside/server/profiles.h"
#include "airside/server/request_handler.h"
#include "airside/server/vector_shot.h"

namespace airside::server {

// Boards (docs/api.md, "Boards"): a board is one run of work, the tabs
// opened for it and how each page was reached, which Airside draws as a
// map. Every tab is on one board: the one tab.new names (`board`, an id, or
// `board_title`, found or started), its opener's (a link, a pop-up), else
// a new one, titled from its first page (a search's query, else the page's
// title) until someone names it (board.rename).
//
// The page log: each page a tab goes to (a navigation to another document)
// is a node: url, title, favicon, time, cause ("open": tab.new; "go": an
// agent's tab.navigate; "person": the address bar or New Tab; "link": the
// page went there itself, a link or a form; "back"/"forward" to a page the
// log hadn't seen), and its parent: the page before it in the tab, or for a
// tab's first page the page its opener was on (a tab an agent opens on a
// board with no opener hangs off the board's first page). Back to a page
// seen before goes to its node again, so the next page branches from it;
// nothing is lost when Back and a new page prune Chrome's history. Each
// node has a small JPEG of its page (GET /shot/<node>), taken a second
// after its page has loaded, after an agent's action on it, and as the tab
// leaves it, from the page's last frame (as /thumb: nothing a page sees).
// A page that has settled also gets a vector shot, a small PDF of its draw
// commands (vector_shot.h), sharp at any size: GET /shot/<node>.pdf. It
// goes when the page changes after it (an agent acted) and a new one
// comes 1.5 s after the last action.
//
// A saved profile's boards and log survive restarts and closed tabs:
// "Airside Boards.json" and "Airside Shots/<node>.jpg" in its folder. A
// temporary profile's are in memory and go with it. A board no tab has
// used for 30 days goes, and a profile's shots are kept under 200 MB (64
// MB in memory), the oldest closed boards' first.
class Boards {
 public:
  using EmitCallback = base::RepeatingCallback<void(base::DictValue event)>;

  // What boards need of the tabs (Tabs, tabs.h).
  class Host {
   public:
    // Closes these tabs now (those still open).
    virtual void CloseTabsNow(const std::vector<std::string>& tab_ids) = 0;
    // A small JPEG of the tab's page as last drawn, if it has one (not
    // loaded: none).
    virtual void PageShot(const std::string& tab_id,
                          ImageCallback callback) = 0;
    // Both preview formats from one snapshot (vector_shot.h).
    virtual void PageVector(const std::string& tab_id,
                            PreviewCallback callback) = 0;
    // The tab's favicon as PNG, if it has one.
    virtual std::optional<std::vector<uint8_t>> TabFavicon(
        const std::string& tab_id) = 0;
    // The tab's JSON changed (its board or page).
    virtual void BoardChanged(const std::string& tab_id) = 0;

   protected:
    virtual ~Host() = default;
  };

  // Where a new tab goes.
  struct Join {
    std::string board;   // a board's id
    std::string title;   // a title: the latest open board with it, or new
    std::string opener;  // the tab whose page opened it
    std::string from;    // the page it comes from, as its opener said (a node)
    // A closed tab's page, opened again: this tab is that page (a node).
    std::string page;
    // The agent's run (its process, as the CLI found it): its board while
    // it's used (an hour idle: a new one).
    std::string session;
    std::string cause;   // its first page's ("open", "person", "link")
    bool restored = false;  // it was saved: its board as saved
    std::string url;        // a restored tab's page
    std::string page_title;
  };

  Boards(Profiles* profiles, Host* host, EmitCallback emit);
  Boards(const Boards&) = delete;
  Boards& operator=(const Boards&) = delete;
  ~Boards();

  // At start, before the tabs come back: every saved profile's boards.
  void Restore();
  // runtime.will_quit: written now, nothing after.
  void WillQuit();

  // board.*.
  static bool Handles(const std::string& method);
  void Call(const std::string& method,
            const base::DictValue& params,
            ResultCallback callback);

  // The public session spans one private history per participating container.
  std::string SessionOf(const std::string& board_id) const;
  bool HasSession(const std::string& id) const { return groups_.contains(id); }
  // The profile of board `id` ("" if there's no such board).
  std::string ProfileOf(const std::string& id) const;
  // The board a new tab in `profile_id` goes on by `join`'s board, title or
  // session ("": a new one, or its from's or opener's).
  std::string BoardFor(const Join& join, const std::string& profile_id) const;
  // An agent used the tab: read it, acted on it, sent it somewhere.
  void TabUsed(const std::string& tab_id);
  // The board's open tabs but `except`, the one an agent used last first.
  std::vector<std::string> TabsByUse(const std::string& board_id,
                                     const std::string& except) const;
  // Where an agent's tab came from, found after it opened (Tabs: the page
  // that links to its address, else the one the agent used last): its first
  // page's parent.
  void FoundFrom(const std::string& tab_id, const std::string& node_id);
  // A tab opened in `profile_id`: it's on a board now.
  void TabAdded(const std::string& tab_id,
                const std::string& profile_id,
                const Join& join);
  // The next page the tab commits is the server's doing: `cause` ("go",
  // "person", "back", "forward").
  void ExpectCause(const std::string& tab_id, const std::string& cause);
  // Its TabState, on every tab.updated.
  void TabState(const std::string& tab_id, const base::DictValue& state);
  // The server is about to send the tab elsewhere: a shot of its page as
  // it leaves it.
  void Leaving(const std::string& tab_id);
  // An agent's action on it is done: a new shot of its page soon.
  void TabActed(const std::string& tab_id);
  void TabClosed(const std::string& tab_id);
  // The profile went (deleted, or a temporary one erased): its boards go.
  void ProfileGone(const std::string& profile_id);

  // The history entries of page `node_id` in its tab, newest first (none:
  // gone, or from before a restart), and its url.
  std::vector<int> EntriesOf(const std::string& node_id) const;
  std::string UrlOf(const std::string& node_id) const;
  // The page an agent's `from` names: a page's id (b_3.2), or a tab's id
  // (t_6: the page it's on now). "" if there's no such page.
  std::string ResolveFrom(const std::string& from) const;
  // The tab's next page comes from page `node_id` (an agent's `from`).
  void ExpectFrom(const std::string& tab_id, const std::string& node_id);
  // Page `node_id`'s tab, and the page it came from ("" for none).
  std::string TabOfNode(const std::string& node_id) const;
  std::string ParentOf(const std::string& node_id) const;
  // The board of page `node_id` ("" for none).
  std::string BoardOfNode(const std::string& node_id) const;
  // The tab's next page is page `node_id` again (tab.go_to_page).
  void ExpectPage(const std::string& tab_id, const std::string& node_id);

  // The tab's board and page ("" for none).
  std::string BoardOf(const std::string& tab_id) const;
  std::string NodeOf(const std::string& tab_id) const;

  // GET /shot/<node>: the page's JPEG; /favicon/<node>.
  void Shot(const std::string& node_id, ImageCallback callback);
  std::optional<std::vector<uint8_t>> Favicon(const std::string& node_id);

  // For the hello state: [Board], newest first.
  base::ListValue List(const std::string* profile_id) const;

 private:
  struct Node;
  struct Board;
  struct TabLog;

  Result Get(const base::DictValue& params) const;
  Result Rename(const base::DictValue& params);
  Result Close(const base::DictValue& params);
  Result Forget(const base::DictValue& params);

  Board& NewBoard(const std::string& profile_id, const std::string& title,
                  const std::string& group = {});
  std::vector<Board*> Parts(const std::string& group) const;
  Board* FindBoard(const std::string& id) const;
  Node* FindNode(const std::string& id) const;
  TabLog* FindTab(const std::string& tab_id) const;
  // The tab's page `state` committed: a new node, or one it saw before.
  void Committed(TabLog& log, const base::DictValue& state);
  Node* AddNode(Board& board,
                const std::string& tab_id,
                const std::string& parent,
                const std::string& cause,
                const std::string& url,
                const std::string& title);
  // A title from the board's first page, while no one named it.
  void Retitle(Board& board);
  // A shot of the tab's page in `delay` (the latest asked wins): `node`,
  // or the one it's on then.
  void ShootSoon(TabLog& log,
                 base::TimeDelta delay,
                 const std::string& node = std::string());
  void Shoot(const std::string& tab_id, const std::string& node);
  void OnShot(std::string node_id,
              bool stale_vector,
              std::optional<std::vector<uint8_t>> jpeg);
  // A vector shot of the tab's page in `delay` (the latest asked wins).
  void VectorSoon(TabLog& log, base::TimeDelta delay);
  void ShootVector(const std::string& tab_id);
  void OnVector(std::string tab_id,
                std::string node_id,
                PagePreview preview);
  void DropVector(Node& node, const Board& board);
  // Keeps the profile's shots under its limit.
  void TrimShots(const std::string& profile_id);
  void DropShot(Node& node, const Board& board);
  // Boards no one used for 30 days (none of their tabs open).
  void Prune();
  void RemoveBoard(const std::string& id);
  base::FilePath ShotPath(const Board& board,
                          const Node& node,
                          bool vector = false) const;

  bool IsOpen(const std::string& tab_id) const;
  base::DictValue BoardJson(const Board& board) const;
  base::DictValue NodeJson(const Node& node) const;
  // board.updated if its JSON changed (`created`: board.created).
  void Emit(Board& board, bool created = false);
  void EmitNode(const Board& board, const Node& node);

  // Saving.
  void Changed(const std::string& profile_id);
  void SaveNow();
  void ReadProfile(const std::string& profile_id);

  const raw_ptr<Profiles> profiles_;
  const raw_ptr<Host> host_;
  const EmitCallback emit_;
  std::map<std::string, std::unique_ptr<Board>> boards_;  // by id
  std::map<std::string, std::vector<std::string>> groups_;  // session -> histories
  std::map<std::string, std::unique_ptr<TabLog>> tabs_;   // open tabs
  // Favicons by profile, then by their URL: PNG.
  std::map<std::string, std::map<std::string, std::vector<uint8_t>>>
      favicons_;
  // A temporary profile's shots, by node ("<node>.pdf": its vector shot).
  std::map<std::string, std::vector<uint8_t>> memory_shots_;
  std::set<std::string> unsaved_;
  base::OneShotTimer save_timer_;
  base::RepeatingTimer prune_timer_;
  bool quitting_ = false;
  // Files are written and read here, in order.
  const scoped_refptr<base::SequencedTaskRunner> files_;
  base::WeakPtrFactory<Boards> weak_factory_{this};
};

}  // namespace airside::server

#endif  // AIRSIDE_SERVER_BOARDS_H_
