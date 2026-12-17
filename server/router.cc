#include "airside/server/router.h"

#include <utility>

#include "base/functional/bind.h"
#include "airside/server/boards.h"
#include "airside/server/clients.h"
#include "airside/server/downloads.h"
#include "airside/server/lib_json.h"
#include "airside/server/network_log.h"
#include "airside/server/profiles.h"
#include "airside/server/shares.h"
#include "airside/server/tab_stream.h"
#include "airside/server/tabs.h"

namespace airside::server {

Router::Router(airframe_app_t* app,
               Profiles* profiles,
               Tabs* tabs,
               Clients* clients,
               Downloads* downloads,
               NetworkLog* network_log,
               Shares* shares,
               EmitCallback emit)
    : app_(app),
      profiles_(profiles),
      tabs_(tabs),
      clients_(clients),
      downloads_(downloads),
      network_log_(network_log),
      shares_(shares),
      emit_(std::move(emit)) {}

Router::~Router() = default;

void Router::Call(const std::string& method,
                  const base::DictValue& params,
                  ResultCallback callback) {
  if (Profiles::Handles(method)) {
    profiles_->Call(method, params, std::move(callback));
    return;
  }
  if (NetworkLog::Handles(method)) {
    std::move(callback).Run(network_log_->Call(method, params));
    return;
  }
  if (method == "network.fetch" && params.Find("like")) {
    // A logged request's method and headers (the lib adds its body).
    Result prepared = network_log_->PrepareFetch(params);
    if (!prepared.has_value()) {
      std::move(callback).Run(std::move(prepared));
      return;
    }
    tabs_->Call(method, prepared->GetDict(), std::move(callback));
    return;
  }
  if (Boards::Handles(method)) {
    tabs_->boards()->Call(method, params, std::move(callback));
    return;
  }
  if (Shares::Handles(method)) {
    shares_->Call(method, params, std::move(callback));
    return;
  }
  if (method == "tab.show" && params.Find("link") &&
      params.FindBool("link") != std::optional<bool>(false)) {
    shares_->ShowWithLink(params, std::move(callback));
    return;
  }
  if (tabs_->Handles(method)) {
    tabs_->Call(method, params, std::move(callback));
    return;
  }
  if (Downloads::Handles(method)) {
    downloads_->Call(method, params, std::move(callback));
    return;
  }
  if (Clients::Handles(method)) {
    clients_->Call(method, params, std::move(callback));
    return;
  }
  Result result =
      base::unexpected(Error{"unsupported", "unknown method " + method});
  if (method == "server.version") {
    result = base::Value(Version());
  } else if (method == "server.stats") {
    result = base::Value(Stats());
  } else if (method == "server.methods") {
    result = Methods();
  } else if (method == "server.quit") {
    // After the reply; will_quit saves.
    airframe_app_post(
        app_, 0,
        [](void* app) { airframe_app_quit(static_cast<airframe_app_t*>(app)); },
        app_.get());
    result = base::Value(base::DictValue());
  } else if (method == "server.restart" && restart_) {
    // After the reply: saved, gone, back (Service::Restart).
    std::move(callback).Run(base::Value(base::DictValue()));
    restart_.Run();
    return;
  }
  std::move(callback).Run(std::move(result));
}

base::Value Router::Methods() const {
  struct M {
    const char* name;
    const char* params;
    const char* doc;
  };
  static constexpr M kMethods[] = {
      {"server.version", "", "Engine and API version."},
      {"server.stats", "", "Tab/profile counts and memory by process type."},
      {"server.methods", "", "This list."},
      {"server.quit", "",
       "Stop the server. Saved profiles' tabs come back when it starts "
       "again."},
      {"server.restart", "",
       "Stop the server and start it again at once (server.restarting "
       "first): saved profiles' tabs come back with their ids and history, "
       "loading when used."},
      {"server.settings", "",
       "Memory Saver: how soon unused tabs are discarded."},
      {"server.set_settings", "memory_saver?",
       "Change memory_saver: off, moderate, balanced or maximum."},
      {"profile.list", "", "All profiles, each with its tab_ids."},
      {"profile.create", "temporary?, name?, proxy?, install?, from?",
       "Create a profile: a new Chrome install. install: {timezone, locale, "
       "languages, cores, memory_gb}, the rest generated. proxy: "
       "socks5://user:pass@host:port or http://... temporary: not saved, "
       "erased when its last tab closes. from: {browser, profile}, a "
       "browser profile's copy (made the first time)."},
      {"profile.rename", "id, name", "Rename a profile."},
      {"profile.close", "id",
       "Close the profile's tabs (a temporary profile is erased)."},
      {"browsers.list", "",
       "The Chromium browsers on the server's machine with profiles (Chrome, "
       "Dia, Arc, Helium, Brave, Edge...), and whether each is running."},
      {"profile.import", "browser, profile, name?",
       "Copy a browser's profile (cookies, site storage) into a new profile. "
       "It can be open (quit it for a complete copy); on a Mac, macOS asks "
       "once for its cookie key."},
      {"profile.reimport", "id",
       "Copy an imported profile again from its browser (its tabs "
       "closed)."},
      {"profile.set_proxy", "id, proxy|null, wait?",
       "Set or clear a profile's proxy, at any time: everything on the old "
       "route closes before the new one carries anything, and requests "
       "fail (never go direct) while the proxy can't be reached. A URL "
       "with a username and no password keeps the saved password. Its exit "
       "is looked up again (profile.updated); wait: answer once it's "
       "known."},
      {"profile.refresh_region", "id",
       "Look up the current IP region and apply local time and languages."},
      {"profile.set_wireguard", "id, path",
       "Use a WireGuard .conf file for this profile only. Replaces its "
       "proxy. Clear either route with profile.set_proxy and proxy: null."},
      {"profile.check_proxy", "id?, proxy?",
       "Try a proxy: log in, then find its exit {ip, country, timezone, "
       "os, os_matches, timezone_matches}. proxy: a URL to try (a URL "
       "without a password takes profile id's saved one); none: profile "
       "id's own (its exit is updated). Errors say what's wrong (can't "
       "connect, login refused)."},
      {"profile.delete", "id",
       "Delete a profile: its tabs close and its data is erased."},
      {"tab.list", "profile?, id?",
       "Tabs, optionally filtered by profile or id, in order. opened_by: the "
       "agent "
       "that opened it (its name, or its person: \"default\"). board: the "
       "board it's on, page: its page there."},
      {"tab.new",
       "profile?, url | page, control?, agent?, client?, wait?, wait_ms?, "
       "viewport?, board?, board_title?, from?, session?",
       "Open a tab in a profile: its id, a browser profile {browser, "
       "profile} (copied the first time), or {temporary: true, name?, "
       "proxy?, install?} (a new temporary profile). Pick a container for "
       "each tab unless reopening a page or following from. control: \"agent\" "
       "(the default: an agent's tab, named by agent) or \"person\" (a "
       "person's: they have the page until an agent's input comes; client: "
       "the client they opened it at, which owns it). wait, wait_ms: as "
       "tab.navigate's. viewport: {width, height}, the page that size from "
       "the start, as tab.set_viewport. board: join a session by id, "
       "even across containers. board_title: the latest open session with "
       "that title used in the last 12 hours, else a new one with it; "
       "neither: a new board, titled from its first page. from: the page "
       "its first page comes from on a board (a page's id, b_3.2, or a "
       "tab's, t_6: its page now); it goes on that board. page: a "
       "closed tab's page, opened again: the new tab is that page on its "
       "board, not a new one. session: the agent's run (the CLI sends its "
       "process): its tabs go on one board, until it's an hour idle; a tab "
       "without from comes from its board's page that links to its url, "
       "else from the page the agent used last."},
      {"tab.close", "id", "Close a tab."},
      {"tab.move", "id, index", "Move a tab within its profile's tabs."},
      {"tab.navigate", "id, url | page, agent?, wait?, wait_ms?, from?, queue?",
       "Load a URL like the address bar. wait: \"dom\" answers once the "
       "page can be used (DOMContentLoaded), \"load\" once it has loaded, "
       "\"none\" (the default) at once; at most wait_ms (30000), then with "
       "timed_out. With agent (or person, client): that agent's hand, as "
       "input: waits while paused (queue: false returns a paused error). from: "
       "the page the "
       "new one comes from on the tab's board (as tab.new's), instead of "
       "the page before it in the tab. page instead of url: back to a page "
       "of the tab's board (b_3.2): the tab's own through its history, as "
       "Back (what comes next branches from it); another tab's, its "
       "address, beside it."},
      {"tab.back", "id, agent?, wait?, wait_ms?, queue?",
       "Go back, as the toolbar's Back (not_found if there's nothing to go "
       "back to). agent, wait, wait_ms: as tab.navigate's."},
      {"tab.forward", "id, agent?, wait?, wait_ms?, queue?",
       "Go forward, as the toolbar's Forward. As tab.back."},
      {"tab.reload", "id, agent?, queue?",
       "Reload the page, as the toolbar's Reload; answers once it has "
       "loaded."},
      {"tab.open_window", "id",
       "Show the tab to a person: a client that can show tabs (Airside "
       "Desktop) opens it in a window."},
      {"tab.close_window", "id",
       "Send the tab back to the background (its windows close)."},
      {"tab.permission", "tab, decision, id?",
       "Answer the tab's permission prompt as a person: allow, allow_once "
       "(when Chrome offers \"Allow this time\"), block, dismiss."},
      {"tab.open_popup", "tab, id",
       "Open a pop-up Chrome's blocker held back (the tab's blocked_popups), "
       "as a person does from the \"Pop-ups blocked\" bubble."},
      {"tab.passkey_qr", "tab, id",
       "Fetch the current passkey dialog's QR for display on this Mac."},
      {"tab.dialog",
       "tab, accept?, text?, files?, username?, password?, remember?, id?",
       "Answer the tab's dialog (alert, confirm, prompt, beforeunload, file, "
       "upload, auth): accept (default true) or cancel; text for prompt(); "
       "files (absolute paths) for a file chooser; username and password to "
       "sign in; remember for \"Always allow\" (protocol); id: only that "
       "dialog (Tab.dialog.id)."},
      {"tab.menu", "tab, index?, label?, dismiss?, id?",
       "Pick from the tab's open menu (Tab.menu: a <select>'s or the context "
       "menu) as a person: the item at index, or the one with that label; "
       "dismiss: close it (Esc). id: only that menu."},
      {"tab.take", "tab, person?",
       "Take a local tab for agent input and return its state. An opened "
       "handoff stays with the person until Done."},
      {"tab.control", "tab, paused",
       "For people: paused true, the user takes the tab, as Pause does (the "
       "agent's input on it waits); false lets the agent continue on it."},
      {"tab.own", "tab, client?, mode?",
       "For people's clients, not agents: a client takes the tab (mode "
       "take, the default) or asks for it (request: it gets it when no one "
       "owns it). The owner's viewer sets the page's size; owning it takes "
       "the page from the agent, as Pause does. client: an id or label "
       "(default: the latest client that can show tabs, Airside)."},
      {"tab.disown", "tab, client?",
       "The client gives the tab up (or leaves the line for it): the next "
       "client in line owns it, else no one (its size stays)."},
      {"tab.go_to_page", "tab, page, client?",
       "For people's clients: the tab goes to a page of its board (a "
       "board's page id, b_3.7, the tab's own): one of its history entries "
       "as Chrome's Back and Forward menus do, else its address. It takes "
       "the tab from the agent, as the toolbar does; client: who takes it."},
      {"tab.viewport", "tab",
       "The page's size (innerWidth, innerHeight), its window (screenX, "
       "screenY, outerWidth, outerHeight), the screen's work area, and the "
       "size an agent set (set, or null), with warnings when a page could "
       "tell it apart from a person's window."},
      {"tab.set_viewport", "tab, width?, height?, reset?",
       "Resize the tab's window so the page is width x height CSS px, as a "
       "script resizing Chrome's window does (pages get resize events), "
       "until reset: true or the tab closes; it survives restarts. While a "
       "person's client owns the tab their viewer sets the size, and this "
       "one holds again once no one does. Answers as tab.viewport."},
      {"board.list", "profile?",
       "Sessions (runs of work: the tabs opened for one task, and how each "
       "page was reached), the latest used first: id, title, containers, "
       "created, active (unix seconds), closed, tabs (every tab it had), "
       "open_tabs, current {tab: page}, pages, pile (its latest pages with "
       "a shot)."},
      {"board.get", "id",
       "A session with pages: each {id, profile, tab, url, title, favicon, "
       "time, "
       "cause (open, go, person, link, back, forward), parent (the page it "
       "was reached from), shot (GET it: a JPEG of the page)}."},
      {"board.rename", "id, title",
       "Name the board (\"\": from its first page again)."},
      {"board.close", "id",
       "Close the board's tabs; it stays, with its pages, in the list."},
      {"board.forget", "id",
       "Close the board's tabs and delete it, its pages and their shots."},
      // The lib's tools go here, with `tab` added to their params.
      {nullptr, nullptr, nullptr},
      {"network.log", "tab, id?, filter?, type?, limit?",
       "The tab's network log, oldest first (its last 1000 requests): "
       "method, url, type, headers as sent and received, status, timing, "
       "sizes, redirects, failures, WebSocket messages. filter: a part of "
       "the URL; type: document, fetch, xhr, script, websocket..."},
      {"console.log", "tab, filter?, type?, limit?",
       "The tab's console (its last 1000 messages): console.*, uncaught "
       "exceptions, failed loads, CSP and mixed content, as text. type: a "
       "level (debug, info, warning, error)."},
      {"tab.show", "tab, message, wait?, link?",
       "Show the tab to the user (a card on screen) and wait until they're "
       "done with it: {\"outcome\": \"done\"|\"dismissed\"}. link: true "
       "or {ttl, uses}: also a one-time link to it (the show's link.url) "
       "that opens it in any browser, e.g. the user's phone, through their "
       "relay (share.create); with wait: false the show comes back at once "
       "with its link, and show.wait waits."},
      {"show.list", "", "Tabs being shown to the user."},
      {"show.wait", "id",
       "Wait until the show ends: {\"outcome\": \"done\"|\"dismissed\"}."},
      {"share.create", "tab, ttl?, uses?",
       "A one-time link to the tab {id, url, expires, ...}: it opens the tab, "
       "live, in any browser (the user's phone), through their own relay, "
       "where they can use it (sign in...). The first browser to open it is "
       "the only one that can. ttl: seconds (default 900); uses: browsers "
       "that may take it over (default 1). It ends on the page's Done, "
       "share.revoke, expiry, or the tab closing. Error unavailable while "
       "sharing isn't set up (sharing.status says why)."},
      {"share.list", "", "Links that haven't ended."},
      {"share.revoke", "id", "End a link now (its browser's view closes)."},
      {"sharing.status", "",
       "Share links' setup: enabled, relay, hostname, the relay link's "
       "state, the certificate, ready (and why not), shares."},
      {"sharing.configure", "enabled?, relay?, token?, hostname?, acme?",
       "Set up share links: relay (the person's relay: wss://<name>[/path] "
       "through Cloudflare, or host[:port] directly), token (from `airside "
       "relay token` there), hostname (links' name; default the relay's "
       "name; needed for an address), acme: production (default) or "
       "staging (Let's Encrypt's test CA)."},
      {"sharing.renew", "", "Ask for a new certificate now."},
      {"show.open", "id", "The user opened the shown tab (its window opens)."},
      {"show.done", "id", "The user is done; the caller continues."},
      {"show.dismiss", "id", "The user dismissed the card."},
      {"download.list", "profile?",
       "Downloads (of one profile), oldest first. A complete one's file: GET "
       "/download/<id>."},
      {"download.cancel", "id", "Cancel a download, waiting or in progress."},
      {"download.send", "id",
       "Give a complete download to the person: a client that can "
       "receive_download (Airside) saves it on their machine."},
      {"client.list", "",
       "The clients connected to /events, in the order they connected."},
      {"client.inspect", "id", "One client: who it is and what it can do."},
      {"client.set_label", "id, label|null",
       "Name a client for people (while it stays connected)."},
      {"client.reply", "call_id, result?, error?",
       "Answer a client.call_requested event sent to this client: result, "
       "or error {code, message}."},
  };
  base::ListValue list;
  for (const M& m : kMethods) {
    if (!m.name) {
      for (base::Value& tool : tabs_->ToolMethods()) {
        list.Append(std::move(tool));
      }
      continue;
    }
    list.Append(base::DictValue()
                    .Set("name", m.name)
                    .Set("params", m.params)
                    .Set("doc", m.doc));
  }
  return base::Value(std::move(list));
}

base::DictValue Router::Version() const {
  return base::DictValue()
      .Set("version", LibVersion())
      .Set("build", LibBuild())
      .Set("api", kApiVersion);
}

base::DictValue Router::Stats() const {
  std::optional<base::Value> memory = TakeJson(airframe_app_memory(app_));
  return base::DictValue()
      .Set("tabs", tabs_->count())
      .Set("profiles", profiles_->count())
      .Set("memory", memory && memory->is_dict() ? std::move(*memory)
                                                 : base::Value(base::DictValue()));
}

base::DictValue Router::OpenEvents(int connection, const std::string& query) {
  const std::string id = clients_->Connect(connection, query);
  UpdateTimers();
  return base::DictValue()
      .Set("type", "hello")
      .Set("client", id)
      .Set("state", State());
}

void Router::CloseEvents(int connection) {
  clients_->Disconnect(connection);
  UpdateTimers();
}

base::DictValue Router::State() const {
  return base::DictValue()
      .Set("server", Version())
      .Set("clients", clients_->List())
      .Set("profiles", profiles_->ProfileList())
      .Set("settings", profiles_->SettingsJson())
      .Set("tabs", tabs_->TabList(nullptr))
      .Set("boards", tabs_->boards()->List(nullptr))
      .Set("shows", tabs_->ShowList())
      .Set("sharing", shares_->Status())
      .Set("downloads", downloads_->List(nullptr))
      .Set("stats", Stats());
}

void Router::Thumbnail(const std::string& tab_id,
                       int width,
                       ImageCallback callback) {
  tabs_->Thumbnail(tab_id, width, std::move(callback));
}

void Router::TakeShot(const std::string& tab_id,
                      const ShotOptions& options,
                      ShotCallback callback) {
  tabs_->TakeShot(tab_id, options, std::move(callback));
}

std::optional<std::vector<uint8_t>> Router::Favicon(const std::string& tab_id) {
  // A board's page ("b_3.7"), or a tab.
  if (tab_id.find('.') != std::string::npos) {
    return tabs_->boards()->Favicon(tab_id);
  }
  return tabs_->Favicon(tab_id);
}

void Router::PageShot(const std::string& node_id, ImageCallback callback) {
  tabs_->boards()->Shot(node_id, std::move(callback));
}

std::optional<RequestHandler::DownloadFile> Router::Download(
    const std::string& id) {
  std::optional<Downloads::File> file = downloads_->FileFor(id);
  if (!file) {
    return std::nullopt;
  }
  return DownloadFile{file->path, file->filename, file->mime_type};
}

std::unique_ptr<Stream> Router::OpenStream(const std::string& tab_id,
                                           SendCallback send,
                                           base::OnceClosure ended) {
  if (!tabs_->Handle(tab_id)) {
    return nullptr;
  }
  return std::make_unique<TabStream>(
      tabs_, tab_id,
      base::BindRepeating(&Router::Call, weak_factory_.GetWeakPtr()),
      std::move(send), std::move(ended));
}

RequestHandler::ShareAccess Router::OpenShare(const std::string& token,
                                             const std::string& cookie,
                                             bool page,
                                             const std::string& peer) {
  return shares_->Open(token, cookie, page, peer);
}

std::unique_ptr<Stream> Router::OpenShareStream(const std::string& token,
                                                const std::string& cookie,
                                                const std::string& peer,
                                                SendCallback send,
                                                base::OnceClosure ended) {
  return shares_->OpenStream(token, cookie, peer, std::move(send),
                             std::move(ended));
}

void Router::UpdateTimers() {
  if (clients_->count() == 0) {
    stats_timer_.Stop();
    thumb_timer_.Stop();
    return;
  }
  if (!stats_timer_.IsRunning()) {
    stats_timer_.Start(FROM_HERE, base::Seconds(5),
                       base::BindRepeating(&Router::EmitStats,
                                           base::Unretained(this)));
    // Live tiles: a new thumbnail every ~2 s while someone is watching.
    thumb_timer_.Start(
        FROM_HERE, base::Seconds(2),
        base::BindRepeating(&Tabs::EmitThumbs, base::Unretained(tabs_.get())));
  }
}

void Router::EmitStats() {
  emit_.Run(base::DictValue().Set("type", "stats").Set("stats", Stats()));
}

}  // namespace airside::server
