#ifndef AIRSIDE_SERVER_TABS_H_
#define AIRSIDE_SERVER_TABS_H_

#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "base/functional/callback.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/weak_ptr.h"
#include "base/observer_list.h"
#include "base/observer_list_types.h"
#include "base/values.h"
#include "base/scoped_observation.h"
#include "base/time/time.h"
#include "base/timer/timer.h"
#include "airside/public/airframe.h"
#include "airside/server/boards.h"
#include "airside/server/clients.h"
#include "airside/server/request_handler.h"
#include "airside/server/profiles.h"
#include "airside/server/tab_store.h"

namespace airside::server {

// The server's tabs (docs/api.md), on the lib's tabs (airframe_tab_*): the
// tab.* methods, the agent's tools (input.*, tab.eval, tab.screenshot, on
// airframe_call), prompts (tab.dialog, tab.permission, tab.open_popup, on
// airframe_tab_answer), showing a tab to the person (tab.show, show.*), and
// their events. Each tab has an id ("t_12") and belongs to a profile
// (profiles.h keeps each profile's list, in order).
//
// A saved profile's tabs survive restarts (tab_store.h): written a second
// after they change, and brought back at start with the same ids, in
// order, each with its history, and loaded only once used (a viewer, an
// agent's call), as Chrome's restored background tabs.
//
// The API's Tab is the lib's TabState with the server's own: its ids, the
// activity line ("Typing …"), who has the page and which agent drives it,
// whether a client shows it
// (window_open: a /stream viewer is connected), and the old shape of
// prompts (dialog, permission_prompt, blocked_popups).
//
// Every tab is on a board (boards.h): the run of work it was opened for,
// with the log of the pages it went to.
class Tabs : public Profiles::TabHost,
             public Clients::Observer,
             public Boards::Host {
 public:
  using EmitCallback = base::RepeatingCallback<void(base::DictValue event)>;

  // Someone watching a tab (a /stream viewer, tab_stream.h).
  class Watcher : public base::CheckedObserver {
   public:
    // Its Tab JSON or TabState changed.
    virtual void OnTabChanged() = 0;
    // The lib's tab.hand and tab.cursor (while a capture runs).
    virtual void OnTabHand(double x, double y, bool pressed) = 0;
    virtual void OnTabCursor(const std::string& cursor) = 0;
    // The tab closed; it's gone once this returns.
    virtual void OnTabClosed() = 0;
    // No one is to show the tab now (tab.close_window, a show ended): the
    // viewer ends.
    virtual void OnTabHide() = 0;
    // The person copied in the page (the lib's tab.copied, "by" the
    // person): {"text", "html", "png"}, for their own clipboard.
    virtual void OnTabCopied(const base::DictValue& copy) {}
    // The client it is a viewer of (its hello), or "" until it says.
    virtual std::string client() const = 0;
  };

  Tabs(airframe_app_t* app,
       Profiles* profiles,
       Clients* clients,
       EmitCallback emit);
  Tabs(const Tabs&) = delete;
  Tabs& operator=(const Tabs&) = delete;
  // The lib's tabs stay open; they close with their profiles.
  ~Tabs() override;

  // At start, before anyone connects: every saved profile's tabs come back
  // (tab_store.h), not loaded yet.
  void Restore();
  // runtime.will_quit: every saved profile's tabs are written now, and
  // nothing is saved after (the lib's tabs close with the app).
  void WillQuit();

  // Whether `method` is one of these: tab.*, input.*, show.*.
  bool Handles(const std::string& method) const;
  void Call(const std::string& method,
            const base::DictValue& params,
            ResultCallback callback);
  // The tools' entries for server.methods (`tab` added to their params).
  base::ListValue ToolMethods() const;

  // For the hello state and stats: [Tab] by profile, then in order;
  // [Show].
  base::ListValue TabList(const std::string* profile_id) const;
  base::ListValue ShowList() const;
  int count() const { return static_cast<int>(tabs_.size()); }

  // runtime.event, for the lib's events about tabs.
  void OnLibEvent(airframe_tab_t* tab, const base::DictValue& event);

  // /tab/<id>/shot: a screenshot of the viewport.
  void TakeShot(const std::string& tab_id,
                const ShotOptions& options,
                ShotCallback callback);
  // /thumb: a JPEG of the tab's last frame, `width` px wide.
  void Thumbnail(const std::string& tab_id, int width, ImageCallback callback);
  // /favicon: its favicon as PNG.
  std::optional<std::vector<uint8_t>> Favicon(const std::string& tab_id);
  // tab.thumb for every tab (the thumbnail timer).
  void EmitThumbs();

  // board.*, /shot/<node> and a page's favicon.
  Boards* boards() { return boards_.get(); }

  // The tab's id, or "" if the server doesn't know it.
  std::string TabId(airframe_tab_t* handle) const;

  // For a tab's viewers (tab_stream.h). Null if there's no such tab.
  airframe_tab_t* Handle(const std::string& tab_id) const;
  airframe_app_t* app() const { return app_; }
  Clients* clients() const { return clients_; }
  // The tab's JSON as /stream's state shows it: Tab plus TabState's
  // viewport, scale, colors and history.
  std::optional<base::DictValue> StreamState(const std::string& tab_id) const;
  // Whether the person has the page (paused, or it is shown to them).
  bool PersonHasPage(const std::string& tab_id) const;
  // Who owns the tab (docs/api.md, "Who has the page"): the client whose
  // viewer's size the page follows; "" for none.
  std::string OwnerOf(const std::string& tab_id) const;
  // Client `client` takes the tab (a person used it in their viewer).
  void Own(const std::string& tab_id, const std::string& client);
  // The tab's profile ("" if no such tab).
  std::string ProfileOf(const std::string& tab_id) const;
  // A person is at the tab: a client shows it, or they have the page.
  bool PersonAt(const std::string& tab_id) const;
  // Share links (shares.h): show `show_id` gets `link` (the share, for
  // the card: its url and expiry; null takes it away).
  void SetShowLink(const std::string& show_id,
                   std::optional<base::DictValue> link);
  // Answers `callback` with {"outcome"} when show `show_id` ends
  // (not_found if there's no such show).
  void WaitForShow(const std::string& show_id, ResultCallback callback);
  // The person opened show `show_id` from its link, elsewhere: they have
  // the page, as show.open, without asking a client here to show it.
  bool OpenShowHere(const std::string& show_id);
  // The show's state ("" if there's no such show).
  std::string ShowState(const std::string& show_id) const;
  // Watching stops by itself when the tab closes. While a tab has
  // watchers, a client shows it (window_open). A client whose last viewer
  // of the tab goes no longer owns it, nor is in line for it.
  void AddWatcher(const std::string& tab_id, Watcher* watcher);
  void RemoveWatcher(const std::string& tab_id, Watcher* watcher);

  base::WeakPtr<Tabs> AsWeakPtr() { return weak_factory_.GetWeakPtr(); }

  // Profiles::TabHost:
  void CloseProfileTabs(airframe_profile_t* profile) override;

  // Clients::Observer: whether anyone can show a tab (waiting_for); the
  // owners that went (and their labels).
  void OnClientsChanged() override;

  // Boards::Host:
  void CloseTabsNow(const std::vector<std::string>& tab_ids) override;
  void PageShot(const std::string& tab_id, ImageCallback callback) override;
  void PageVector(const std::string& tab_id, ImageCallback callback) override;
  std::optional<std::vector<uint8_t>> TabFavicon(
      const std::string& tab_id) override;
  void BoardChanged(const std::string& tab_id) override;

 private:
  struct Tab;
  struct Show;

  // Methods.
  // tab.new: in the profile `profile` names (Profiles::Resolve).
  void TabNew(const base::DictValue& params, ResultCallback callback);
  void OnTabProfile(std::string url,
                    Boards::Join join,
                    bool person,
                    std::string agent,
                    std::string opened_by,
                    std::string owner,
                    std::optional<std::pair<int, int>> viewport,
                    ResultCallback callback,
                    base::expected<std::string, Error> profile_id,
                    bool made);
  Result TabMove(const base::DictValue& params);
  Result TabClose(const base::DictValue& params);
  // tab.navigate, tab.back, tab.forward (`method`). Called with an
  // agent's name (`agent`, `client` or `person`), it is that agent's hand
  // (AgentActs), and waits while the person has the page, as input does.
  void TabNavigate(const std::string& method,
                   const base::DictValue& params,
                   ResultCallback callback);
  // Goes (the agent has the page now), then waits as `wait` asks.
  void Navigate(std::string tab_id,
                std::string method,
                base::DictValue params,
                ResultCallback callback);
  // The page is ready: if a navigation started after TabState.navigations
  // was `since` (or starts within `grace`), once its document is (`mode`
  // "dom": DOMContentLoaded; "load": loaded), at most `limit` later. Then
  // `done(navigated, timed_out)`; also at once when a dialog is up, and
  // when the tab closes.
  using PageDone = base::OnceCallback<void(bool navigated, bool timed_out)>;
  void WaitForPage(Tab& tab,
                   const std::string& mode,
                   int since,
                   base::TimeDelta grace,
                   base::TimeDelta limit,
                   PageDone done);
  void CheckPageWaits(const std::string& tab_id);
  // The `wait` and `wait_ms` params of tab.new, tab.navigate and input:
  // "dom", "load" or "none" (or nullopt: not one of those).
  static std::optional<std::string> WaitMode(const base::DictValue& params,
                                             const char* fallback);
  static base::TimeDelta WaitLimit(const base::DictValue& params);
  // tab.reload: as the toolbar's Reload; answers once the page loaded.
  void TabReload(const base::DictValue& params, ResultCallback callback);
  void Reloaded(Tab& tab);
  // tab.open_window: a client that can show_tab shows it (its viewer
  // connects); tab.close_window: its viewers end.
  void TabWindow(const base::DictValue& params,
                 bool open,
                 ResultCallback callback);
  // The client said it shows the tab: replies once its viewer connects.
  void OnShown(std::string tab_id, ResultCallback callback, Result result);
  Result TabControl(const base::DictValue& params);
  // tab.own (`own`) and tab.disown: a client takes the tab, asks for it,
  // or gives it up.
  Result TabOwn(const base::DictValue& params, bool own);
  // tab.viewport, and tab.set_viewport (`set`): the page's size, or the
  // size an agent sets for it (`reset`: its profile's window again).
  Result TabViewport(const base::DictValue& params, bool set);
  // tab.go_to_page: a page of its board's log again, as a person picks it
  // from the Back or Forward menu: one of its history entries, else its
  // address.
  Result TabGoToPage(const base::DictValue& params);
  // The size an agent set, made the page's, unless a client owns the tab
  // (its viewer sets the size then).
  void ApplyViewport(Tab& tab);
  // tab.viewport's answer: the page's size, its window, the size set, and
  // what a page could make of that size.
  base::DictValue ViewportJson(const Tab& tab) const;
  void TabDialog(const base::DictValue& params, ResultCallback callback);
  void TabPermission(const base::DictValue& params, ResultCallback callback);
  void TabOpenPopup(const base::DictValue& params, ResultCallback callback);
  // tab.menu: picks from the open menu (a <select>'s, the context menu),
  // or closes it.
  void TabMenu(const base::DictValue& params, ResultCallback callback);
  // Answers prompt `id` on `tab` (airframe_tab_answer).
  void Answer(Tab& tab,
              int id,
              const base::DictValue& answer,
              ResultCallback callback);
  // The agent's tools, on the tab `params` names.
  void Tool(const std::string& method,
            const base::DictValue& params,
            ResultCallback callback);
  // How an input call waits for a page it navigates to.
  struct InputWait {
    std::string mode = "none";
    int since = 0;   // TabState.navigations before it
    int opened = 0;  // Tab::opened_count before it
    base::TimeDelta grace;
    base::TimeDelta limit;
  };
  // An agent's tab no page opened and it didn't say where from (open
  // <url>): its board's page that links to `url`, else the one the agent
  // used last, is where it came from (Boards::FoundFrom).
  void FindFrom(const std::string& tab_id, const std::string& url);
  void OnLinkReply(int search, size_t index, bool ok, std::string json);
  void LinkSearchDone(int search);
  void OnToolDone(std::string tab_id,
                  int call,
                  bool described,
                  InputWait wait,
                  ResultCallback callback,
                  bool ok,
                  std::string json);

  // Showing a tab to the person (tab.show): a client that can show_tab
  // (Airside) puts a small card on screen; the person opens the
  // tab, does what the message asks and says Done (or dismisses the card).
  // The caller waits for that. With no such client connected, the show
  // waits for one ("waiting_for": "client").
  void TabShow(const base::DictValue& params, ResultCallback callback);
  Result ShowChange(const std::string& id, const std::string& state);
  void EmitShow(const Show& show, bool created);
  base::DictValue ShowJson(const Show& show) const;

  // Tabs. `person`: a person opened it, and has the page until an agent's
  // hand comes (Tab::person_opened), at client `owner` (if given); else
  // `agent` drives it, and `opened_by` (Opener) opened it. `id`: a restored
  // tab's own; none: a new one. `join`: the board it goes on.
  Tab& AddTab(const std::string& profile_id,
              airframe_tab_t* handle,
              const Boards::Join& join,
              bool person,
              const std::string& agent,
              const std::string& opened_by,
              const std::string& owner = std::string(),
              const std::string& opener = std::string(),
              bool behind = false,
              const std::string& id = std::string());

  // Memory Saver, as Chrome's (memory_saver_mode_policy.cc) with a viewer
  // for Chrome's "visible": a tab no viewer shows and no agent used for the
  // mode's time (balanced, Chrome's default: 4 hours; moderate 6; maximum
  // 2) is discarded (airframe_tab_discard), unless the page says to keep
  // it, it changed its title or favicon while no one watched, it was shown
  // again more than the mode allows (5 or 15 times), a prompt is open or a
  // call waits on it. Checked once a minute. Kept tabs aren't tried again
  // until they're used. A discarded tab loads again when used, as a
  // restored one does (Loaded, LoadThen).
  void CheckMemorySaver();
  // A viewer, an agent's call: the tab was used now.
  void Used(Tab& tab);

  // Saving and restoring (tab_store.h).
  //
  // Brings back the tabs saved for profile `profile_id`. False if the
  // profile can't open: they stay saved, and a tab.new there tries again.
  bool RestoreProfile(const std::string& profile_id);
  // A saved profile's tabs changed: written a second later.
  void ScheduleSave(const std::string& profile_id);
  void SaveNow();
  // What's saved of a tab.
  base::DictValue SavedTab(Tab& tab);
  // A restored tab's page has loaded (or is loading).
  bool Loaded(const Tab& tab) const;
  // Loads a restored tab's page, then runs `then` once it's ready (or
  // after 30 s, or once the tab closed).
  void LoadThen(Tab& tab, base::OnceClosure then);
  // Closes it in the lib and forgets it now.
  void CloseTab(const std::string& tab_id);
  // It's gone: its viewers, shows, tab.closed, its profile.
  void Forget(const std::string& tab_id);
  // Its JSON may have changed: tab.updated if it did; its viewers.
  void Changed(Tab& tab);
  // Asks a client that can show_tab to show the tab (client.call_requested
  // "show_tab"), unless a viewer shows it already.
  void AskToShow(const Tab& tab, ResultCallback callback);
  // Ends the tab's viewers (OnTabHide).
  void Hide(Tab& tab);
  // While a show of the tab is opened the person has the page: the lib's
  // tab is paused for it (Tab::show_hold), and let go when the last ends.
  void HoldForShow(Tab& tab, bool hold);
  bool ShowOpened(const Tab& tab) const;
  // Who owns the tab, as Rex's blocks (session.own_block): `client` claims
  // it, and owns it now if it takes it or no one owns it. A client that
  // gets it while the agent has the page takes the page, as Pause does.
  // When the owner gives it up or goes, the tab passes to the latest
  // client in line that takes it, else the latest that asked for it.
  void Claim(Tab& tab, const std::string& client, bool take);
  void Unclaim(Tab& tab, const std::string& client);
  // What the agent is doing, for the person watching.
  void SetActivity(Tab& tab, const std::string& text);
  // An agent's hand on the tab (input.*): it drives the tab now, under its
  // name, and takes the page from the person if they opened the tab and
  // haven't paused it themselves.
  void AgentActs(Tab& tab, const base::DictValue& params);
  // The agent's name for people, from a call's params: `agent`; else the
  // label (or name) of its /events client `client`; else its hand's
  // `person` (AIRSIDE_PERSON) unless that is "default". "" for none.
  std::string AgentName(const base::DictValue& params) const;
  // Who an agent's call comes from, to tell its tabs (Tab.opened_by): its
  // AgentName, else its `person` as given ("default"); "" for none.
  std::string Opener(const base::DictValue& params) const;
  bool PersonHasPage(const Tab& tab) const;
  base::DictValue TabJson(const Tab& tab) const;
  // The open prompt of `kind` ("dialog": any dialog; "menu": a
  // <select>'s or the context menu), or null.
  std::optional<base::DictValue> FindPrompt(const Tab& tab,
                                            const std::string& kind) const;
  Tab* FindTab(const std::string& id) const;
  Tab* FindTab(airframe_tab_t* handle) const;
  Tab* TabFrom(const base::DictValue& params, const char* key) const;

  const raw_ptr<airframe_app_t> app_;
  const raw_ptr<Profiles> profiles_;
  const raw_ptr<Clients> clients_;
  const EmitCallback emit_;
  // The lib's tools (airframe_tools) and their names.
  base::ListValue tools_;
  std::set<std::string> tool_names_;
  std::map<std::string, std::unique_ptr<Tab>> tabs_;  // by id
  std::map<airframe_tab_t*, std::string> ids_;         // by handle
  std::map<std::string, Show> shows_;                // open ones, by id
  int next_call_ = 1;
  // FindFrom's searches, by id: the new tab, and its board's other tabs
  // and their pages (the one the agent used last first), how each links to
  // it (2: that address, 1: the same page with another query, 0: not), and
  // how many haven't answered.
  struct LinkSearch {
    std::string tab;
    std::vector<std::pair<std::string, std::string>> pages;
    std::vector<int> links;
    size_t left = 0;
  };
  std::map<int, LinkSearch> link_searches_;
  int next_search_ = 1;
  // As last told: some client can show a tab.
  bool can_show_ = false;
  // Saved profiles whose tabs changed since they were last written.
  TabStore store_;
  std::set<std::string> unsaved_;
  base::OneShotTimer save_timer_;
  // Saved profiles whose saved tabs haven't come back (the profile
  // couldn't open): not written over.
  std::set<std::string> unrestored_;
  bool quitting_ = false;
  base::RepeatingTimer memory_saver_timer_;
  std::unique_ptr<Boards> boards_;
  base::ScopedObservation<Clients, Clients::Observer> clients_observation_{
      this};
  base::WeakPtrFactory<Tabs> weak_factory_{this};
};

}  // namespace airside::server

#endif  // AIRSIDE_SERVER_TABS_H_
