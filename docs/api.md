# Airside Server API (v0)

The contract between **Airside Server** (`airside server run`: on a Mac `Airside Server.app`, a
background app that embeds Airframe, the engine library) and its clients: **Airside**
(menu bar + dashboard), the `airside` CLI (`airside api list|describe|call` reaches
every method below), scripts. The app and the server are built separately and only meet here.

## Transport

- HTTP/1.1 over a Unix domain socket:
  `~/Library/Application Support/Airside/server.sock` (mode 0600; only this user).
- `~/Library/Application Support/Airside/server.json` exists while the server runs:
  `{"pid": 123, "version": "0.1.0", "build": 1, "api": 0, "socket": "<absolute path>"}`.
- `server.stopped` in the same dir says the last server stopped on purpose:
  `{"pid": 123, "time": 1796000000.0}`. The server writes it when it stops cleanly
  (`server.quit`, `airside server stop`, Quit, SIGTERM), before it removes `server.json`,
  and deletes it when it starts. A crash leaves `server.json` behind and writes no marker,
  and so does `server.restart` (it's back in a moment). Clients that start the server by
  themselves don't when the marker is there: after their connection drops, they wait until
  `server.json` is gone or its pid has exited, then look for the marker. On a Mac the
  server is Airside's (it runs while Airside does): Airside quits when its server stops on
  purpose, and a server Airside started (`AIRSIDE_APP_PID`) stops when Airside goes.
  systemd treats the clean exit the same way (it restarts only after a failure).
- `app.json` in the same dir (a Mac): `{"pid", "path"}`, where Airside is and its pid while
  it runs. `airside server start`, and any `airside` command that finds no server, open it
  (`open -g`: in the menu bar), and it starts the server.
- Override all of these with env `AIRSIDE_HOME=<dir>` (they live in that dir).
- No TCP port. Clients: `curl --unix-socket <sock> http://localhost/...`.

## Endpoints

| Endpoint | Method | Body / response |
|---|---|---|
| `/rpc` | POST | `{"method": "tab.new", "params": {...}}` → `{"result": ...}` or `{"error": {"code": "not_found", "message": "..."}}` (HTTP 200 either way) |
| `/events?kind=…&name=…` | GET | `text/event-stream`. One `data: <json>` line per event, then a blank line. The first event is always `{"type": "hello", "client": "c_3", "state": <State>}` (full snapshot, and this connection's client id), so a client never needs to poll. The query says who the client is (see Clients). |
| `/viewer/<tab_id>` | GET | `text/html`: a page that shows the tab live and takes the person's mouse and keyboard (docs/streaming.md, "The viewer"), with its scripts and WebAssembly Skia at `/viewer/<file>`. It streams from `/stream/<tab_id>` (a WebSocket, `server/tab_stream.h`); while a stream is open the tab's `window_open` is true, and the stream ends with an `E` message (`closed`: the tab closed; `hidden`: `tab.close_window` or its show ended). |
| `/download/<download_id>` | GET | A complete download's file, with its type and `Content-Disposition: attachment; filename*=UTF-8''<name>`. 404 until it is complete. |
| `/thumb/<tab_id>?w=320` | GET | `image/png` or `image/jpeg`, the tab's last frame scaled to width `w`. 404 if none yet. Cheap: clients may refetch when they get `tab.thumb`. |
| `/shot/<page_id>` | GET | `image/jpeg`: a page of a board as it was (see Boards), 480 px wide. 404 if it has none (yet). Its `Page.shot` carries a version (`?v=3`) that changes with each new shot. |
| `/favicon/<tab_id or page_id>` | GET | `image/png`: the tab's favicon, or a board's page's. 404 if none. |
| `/tab/<tab_id>/shot?format=jpeg&quality=80&scale=css&max=1568` | GET | A screenshot of the viewport, as bytes (`image/jpeg`, `image/png` or `image/webp`; `format`), for agents: `scale=css` (the default) is CSS px, 1x, what vision models want; `device` is device px (2x on a Retina Mac). `max`: scaled down to fit that many px on the long side (0, the default: as it is). `quality`: JPEG and WebP. Headers: `X-Airside-Size: 1200x900`, `Server-Timing: capture;dur=<ms>`. A compositor copy of the latest frame, as Chrome's tab capture (the page can't tell); a tab with nothing rendered fails within 3 s. Errors as JSON (`{"error"}`): 404 no such tab, 503 nothing to show, 400 a bad format. |

Error codes: `bad_request`, `not_found`, `unsupported`, `internal`, `too_large`
(a result over 1.5 GB); for calls to clients also `client_unavailable`,
`timeout`, and whatever the client answered.

Replies of any size arrive (a big `tab.eval` result, `network.body`, a
download): the server queues what a connection hasn't read yet, however
much, and the socket's pace is the backpressure. Requests may be up to 64 MB.

## Objects

```jsonc
// Profile: cookies, logins, storage, and its tabs. A saved profile stays across
// restarts; a temporary one is erased when its last tab closes, when it's deleted,
// or when the server stops.
{"id": "p_work", "name": "Work", "temporary": false, "tab_ids": ["t_1", "t_2"] /* in order */,
 "proxy": "socks5://user@host:1080" /* or null; no password */, "install": Install,
 "exit": Exit /* or null: no proxy, or not known yet (see Proxies) */,
 "imported_from": {"browser", "browser_name", "profile", "cookies", "at", ...} /* or null */}

// Tab: one page, in a profile.
{"id": "t_1", "profile": "p_work", "url": "https://example.com/", "title": "Example",
 "loading": false, "favicon": "https://example.com/favicon.ico" /* or null */,
 "loaded": true /* false: a tab that came back after a restart, or that Memory Saver discarded, and hasn't loaded its page yet (it does once a viewer shows it or an agent's call uses it; see Tabs survive restarts and Memory Saver). Its url and title are its page's */,
 "discarded": true /* only while Memory Saver has discarded it */,
 "window_open": false /* a client shows it: a viewer of it is connected (Desktop's tab window, airside view) */,
 "control": "agent" | "person" /* who has the page: the person while paused, while a show of it is opened, or from the start when they opened it (tab.new control); the agent's input waits, except on a tab the person opened and didn't pause (see Who has the page) */,
 "paused": false /* the person took the page from the agent (Pause, viewer input, tab.control) */,
 "handoff": false /* a show of this tab is open until Done or dismissal */,
 "last_human": {"action": "scroll", "at": 1796000000, "since_action": true} /* optional: last gesture, Unix seconds, whether since the last agent action */,
 "agent": "claude" /* or null: who drives it, for people: the agent that last used input on it, by the name it gave (see Who has the page) */,
 "opened_by": "claude" /* or null: the agent that opened it (tab.new), or whose page opened it (a pop-up, a link to a new tab): its name as `agent`, else its `person` ("default"); null for a person's tab. The CLI's `ls` marks yours */,
 "owner": {"client": "c_3", "label": "Airside on MacBookPro"} /* or null: the client a person took the tab at; the page follows its viewer's size (see Who has the page) */,
 "opener": {"tab": "t_3", "behind": false} /* or null: the tab whose page opened it (a link to a new tab, a pop-up); behind: it opened behind that tab (a ⌘-click), as Chrome does, so a client doesn't switch to it */,
 "activity": "Typing “hello”" /* what the agent's input is doing now, or "" */,
 "fullscreen": false /* the page went fullscreen (requestFullscreen); Esc leaves */,
 "agent_viewport": {"width": 390, "height": 844} /* or null: the page size an agent set (tab.set_viewport; see The page's size) */,
 "board": "b_3" /* the board it's on (see Boards) */, "page": "b_3.7" /* or null: its page there, the node of the board's log it is at */,
 "dialog": Dialog /* or null: what the page is waiting for a person to answer */,
 "menu": Menu /* or null: the open <select>'s menu or context menu */,
 "blocked_popups": [{"id": 0, "url": "https://…"}] /* Chrome's popup blocker held these back */,
 "permission_prompt": PermissionPrompt /* or null: a site's permission request */}

// Board: one run of work, the tabs opened for it (see Boards).
{"id": "b_3", "profile": "p_default", "title": "Find a ryokan in Kyoto",
 "titled": true /* named (tab.new's board_title, board.rename); false: from its first page */,
 "created": 1796000000.0, "active": 1796000300.0 /* unix seconds: last a tab on it went somewhere, opened, closed or was acted on */,
 "closed": false /* board.close */, "tabs": ["t_1", "t_4"] /* every tab it had, closed ones too */,
 "open_tabs": ["t_4"], "current": {"t_4": "b_3.6"} /* each open tab's page */,
 "pages": 6, "pile": [Page] /* its latest pages with a shot, latest first, up to 3 */}

// Page: a page a tab of a board went to (a node of its log).
{"id": "b_3.6", "tab": "t_4", "url": "https://www.booking.com/…", "title": "Hotels in Kyoto",
 "favicon": "/favicon/b_3.6" /* or null */, "time": 1796000200.0,
 "cause": "open" | "go" | "person" | "link" | "back" | "forward",
 "parent": "b_3.1" /* or null: the page it was reached from */,
 "shot": "/shot/b_3.6?v=2" /* or null */}

// PermissionPrompt: Chrome's bubble, not modal (the page keeps working).
{"id": 8 /* its prompt id */, "title": "example.com wants to", "requests": ["Use your camera"], "types": ["VideoCapture"],
 "allow": "Allow while visiting the site", "allow_once": "Allow this time" /* when offered */,
 "block": "Never allow"}

// Dialog: as Chrome shows it (title, message, button labels).
{"id": 7 /* its prompt id */, "kind": "alert" | "confirm" | "prompt" | "beforeunload" | "file" | "upload" | "auth" | "protocol" | "repost" | "passkey" | "cast",
 "title": "example.com says", "message": "Are you sure?",
 "accept": "OK", "cancel": "Cancel" /* absent for alert */,
 "default_button": "cancel" /* when Cancel is the default (Return) */,
 "default": "…" /* prompt only */,
 "mode": "open" | "open_multiple" | "folder" | "directory" | "save", "types": ["image/*", ".pdf"] /* file only */}

// Menu: a <select>'s list (Mac, where Chrome shows a native menu) or the
// context menu of a right click. Modal to the tab, as Chrome's native menus.
{"id": 9 /* its prompt id */, "kind": "select" | "context_menu",
 "x": 8, "y": 10 /* where it opens: CSS px in the viewport, at 100% zoom */,
 "items": [{"type": "option" | "checkable_option" | "group" | "separator" | "submenu" | "command",
            "label": "Banana" /* options in a group start with spaces, as AppKit indents them */,
            "enabled": true, "checked": true /* only when */, "command": "copy" /* context menu */}],
 /* select: */ "bounds": {"x", "y", "width", "height"} /* the <select> */, "selected": 1, "font_size": 13, "right_aligned": false,
 /* context_menu: */ "link_url", "link_text", "src_url", "selection_text" /* when there */, "editable": false}

// Download: something a page downloaded, kept in its profile (see Downloads).
{"id": "d_12", "profile": "p_work", "tab_id": "t_3" /* or null */,
 "url": "https://example.com/report.pdf", "filename": "report.pdf" /* Chrome's name */,
 "mime_type": "application/pdf",
 "state": "waiting" | "in_progress" | "complete" | "cancelled" | "interrupted",
 "total_bytes": 52114 /* 0: unknown */, "received_bytes": 52114,
 "save_as": false /* a person asked where to save it (Save Link As…) */,
 "page_url": "https://example.com/", "path": "<home>/downloads/p_work/report.pdf",
 "error": "NETWORK_FAILED" /* interrupted */,
 "for_person": false /* a person was at the tab: it goes to them when complete */,
 "delivered": {"client": "c_2", "saved": true, "path": "/Users/example/Downloads/report.pdf"} /* or {"client", "error"}, or null */,
 "created": 1796000000.0}

// Stats
{"tabs": 10, "profiles": 3, "memory": {"browser": 0, "renderer": 0, "gpu": 0, "other": 0,
 "total": 0} /* bytes, physical footprint by process type */}

// Client: a connection holding /events (see Clients).
{"id": "c_3", "kind": "desktop", "name": "Airside", "version": "0.1.0",
 "host": "MacBookPro", "can": ["show_tab", "open_url"], "label": null,
 "connected": 1796000000.0}

// Settings: the server's (server.settings)
{"memory_saver": "balanced" /* "off", "moderate", "balanced" (the default) or "maximum": how soon
   Memory Saver discards a tab no one uses (see Memory Saver) */}

// State: everything, sent in "hello"
{"server": {"version": "0.1.0", "build": 1, "api": 0}, "settings": Settings, "clients": [Client], "profiles": [Profile],
 "tabs": [Tab], "boards": [Board], "shows": [Show], "downloads": [Download], "stats": Stats, "sharing": Sharing}
```

## Methods

| Method | Params | Result |
|---|---|---|
| `server.version` | – | `{"version", "build", "api"}` |
| `server.stats` | – | `Stats` |
| `server.methods` | – | `[{"name", "params", "doc"}]` (self-description) |
| `server.quit` | – | `{}` then the server exits (saved profiles' tabs come back when it starts again) |
| `server.restart` | – | `{}`, then `server.restarting` to everyone; the server stops and starts again at once (on a Mac through `Versions/Current`, the installed version), and its tabs come back (see Tabs survive restarts). `airside server restart` waits for it |
| `server.settings` | – | `Settings` |
| `server.set_settings` | `{"memory_saver"?}` | `Settings` (`settings.updated` to everyone). `memory_saver`: `"off"`, `"moderate"`, `"balanced"` or `"maximum"` |
| `profile.list` | – | `[Profile]`, in order |
| `profile.create` | `{"temporary"?: false, "name"?, "proxy"?, "install"?}` or `{"from": {"browser", "profile"}, "name"?}` | `Profile`. `temporary`: not saved, erased when its last tab closes (or `profile.delete`). `name`: default the folder's ("Profile 3"), or "Temporary". `proxy` and `install`: see Proxies, Installs. `from`: a browser profile's copy, made the first time (see Browser profiles) |
| `profile.rename` | `{"id", "name"}` | `Profile` |
| `profile.set_proxy` | `{"id", "proxy": url\|null, "wait"?: false}` | `Profile`: set at once, at any time, saved in the profile; nothing goes on over the old route (see Proxies, "Changing a proxy"). A URL with a username and no password keeps the password saved for that same proxy. Its `exit` is null until it's looked up again (a `profile.updated`); `wait: true` answers once it is, with `warning` if it couldn't be (why: can't connect, login refused...) |
| `profile.check_proxy` | `{"id"?, "proxy"?}` | `{"exit": Exit}`: logs in to the proxy, then finds its exit. `proxy`: a URL to try (without a password: `id`'s saved one, as above); none: profile `id`'s own, whose `exit` is updated. The `proxy` error says what's wrong, plainly: "can't connect to the proxy at host:port: connection refused", "the proxy refused the username or password"... |
| `profile.set_wireguard` | `{"id", "path"}` | `Profile`: replace this profile's route with an absolute WireGuard .conf path; proxy: null on profile.set_proxy clears either route |
| `profile.refresh_region` | `{"id"}` | `Profile`: refresh the IP-based regional preferences through the current connection |
| `profile.close` | `{"id"}` | `{}`: closes its tabs (a temporary profile is erased) |
| `profile.delete` | `{"id"}` | `{}` (closes its tabs, erases its data) |
| `profile.import` | `{"browser", "profile", "name"?}` | `Profile`: a new copy of a browser profile (see Browser profiles) |
| `profile.reimport` | `{"id"}` | `Profile`: copied again from its browser (`busy` while it has tabs) |
| `browsers.list` | – | `[{"id", "name", "running", "profiles": [{"dir", "name", "email"}]}]`: the Chromium browsers on this Mac with profiles |
| `tab.list` | `{"profile"?, "id"?}` | `[Tab]`: by profile, each profile's in order |
| `tab.new` | `{"profile"?, "url", "control"?, "agent"?, "client"?, "wait"?, "wait_ms"?, "viewport"?, "board"?, "board_title"?, "from"?, "page"?}` | `Tab`, last in its profile (once its page is ready, with `wait`, as `tab.navigate`). `profile` (the container) is required unless `from` or `page` identifies the original container: an id; a browser profile `{"browser", "profile", "name"?}` (its copy, made the first time, see Browser profiles); or `{"temporary": true, "name"?, "proxy"?, "install"?}`, a new temporary profile made for it (as `profile.create`). `control`: `"agent"` (the default: an agent's tab, named by `agent`, see Who has the page) or `"person"` (a person opened it: they have the page, and the connected client `client`, where they opened it, owns it). `viewport`: `{"width", "height"}`, the page that size from the start, as `tab.set_viewport`. `board`: a session id (independent of the tab’s container); `board_title`: the latest open board with that title used in the last 12 hours, else a new board with it; neither: a new board titled from its first page (see Boards). `from`: the page its first page comes from (a Page's id, or a tab's id: its page now); the tab goes on that page's board. `page`: a Page of a closed tab, opened again (instead of `url`): the new tab is that Page, on its board, not a new one (a bad request if its tab is open: `tab.go_to_page`) |
| `board.list` | `{"profile"?}` | `[Board]`, the latest used first |
| `board.get` | `{"id"}` | `Board` with `nodes: [Page]`, in the order they came |
| `board.rename` | `{"id", "title"}` | `Board` (`""`: titled from its first page again) |
| `board.close` | `{"id"}` | `Board`: its tabs close; it stays, with its pages, in the list (`closed: true`; a `board_title` doesn't find it again) |
| `board.forget` | `{"id"}` | `{}`: its tabs close, and it goes with its pages and their shots (`board.forgotten`) |
| `tab.close` | `{"id"}` | `{}` (a temporary profile's last tab: the profile is erased) |
| `tab.move` | `{"id", "index"}` | `Tab`: moves it to `index` among its profile's tabs |
| `tab.navigate` | `{"id", "url" \| "page", "wait"?: "none", "wait_ms"?: 30000, "agent"?, "person"?, "client"?, "from"?}` | `Tab`, as typed in the address bar. `from`: the page the new one comes from on the board (as `tab.new`'s, on the tab's board), instead of the page before it in the tab. `page` instead of `url`: back to a page of the tab's board (`b_3.2`): the tab's own through its history, as Back, so what comes next branches from it; another tab's, its address, beside it. `wait`: `"dom"` answers once the new page can be read and used (DOMContentLoaded), `"load"` once it has loaded, `"none"` at once; at most `wait_ms`, then with `"timed_out": true`. A dialog (a "Leave site?") answers at once, with the Tab's `dialog`. With `agent`, `person` or `client` (named as input names it, see Who has the page) it is that agent's hand: it drives the tab under that name, takes a tab the person opened, and waits while the person has the page (paused, or shown), as input does. The CLI's `go`. |
| `tab.back`, `tab.forward` | `{"id", "wait"?, "wait_ms"?, "agent"?, "person"?, "client"?}` | `Tab`: as the toolbar's Back and Forward, with `tab.navigate`'s waits. `not_found` when there's nothing to go back (or forward) to. Within one document (a fragment, `pushState`) no new page loads; the answer comes within a second. |
| `tab.reload` | `{"id"}` | `Tab`: reloads as the toolbar's Reload ("Confirm Form Resubmission" after a POST), and answers once the page has loaded (at most 60 s; 3 s if it doesn't start loading) |
| `tab.open_window` | `{"id"}` | `Tab`: a client that can `show_tab` (Airside) shows the tab in a window, where the person's mouse and keyboard reach it as a person's (see Clients). The answer comes once its viewer is connected (`window_open`), at most 5 s after the client said yes. `client_unavailable` with no such client. |
| `tab.close_window` | `{"id"}` | `Tab` (back to the background: every viewer of the tab ends, and Desktop's window closes) |
| `tab.take` | `{"tab", "person"?}` | `Tab`: give the agent control, including on a paused tab. An opened handoff returns `paused`. The CLI’s `take` also reads the page. |
| `tab.control` | `{"tab", "paused"}` | `Tab`: for people. `paused: true`: the person takes the page (Pause; the agent's input waits); `false` lets the agent continue (Airside's "Let Agent Continue"). During an opened show, it's what the person has after Done. |
| `tab.own` | `{"tab", "client"?, "mode"?: "take"\|"request"}` | `Tab`: for people's clients, not agents. The client takes the tab (`take`, the default), or asks for it (`request`: it owns it if no one does, else when the owner lets go). Owning it takes the page from the agent, as Pause; the page follows the size of the client's viewer. `client`: an id or label; default the client that can `show_tab` and connected last (Airside). See Who has the page. |
| `tab.disown` | `{"tab", "client"?}` | `Tab`: the client gives the tab up (or leaves the line for it); the next in line owns it, else no one (the page keeps its size). |
| `tab.viewport` | `{"tab"}` | `Viewport`: the page's size and its window now, and the size an agent set (see The page's size) |
| `tab.set_viewport` | `{"tab", "width", "height"}` or `{"tab", "reset": true}` | `Viewport`: the tab's window resized so the page is `width`×`height` CSS px (100 to 8192), as a script resizing Chrome's window, until `reset` (its profile's window again) or the tab closes; it comes back after restarts. While a client owns the tab, its viewer sets the size, and this one holds again once no one does (see The page's size) |
| `tab.permission` | `{"tab", "decision", "id"?}` | `{}`: answers the permission prompt (only prompt `id`, if given: `allow`, `allow_once`, `block`, `dismiss`). Until then requests wait, as in Chrome. Camera and microphone then also need macOS's permission for Airside Server.app. |
| `tab.open_popup` | `{"tab", "id"}` | `{}`: opens a blocked pop-up as a person does from Chrome's "Pop-ups blocked" bubble. |
| `tab.dialog` | `{"tab", "accept"?: true, "text"?, "id"?}` | `{}`: answers the tab's dialog (OK/Leave, or Cancel with `accept: false`; `text` for `prompt()`; `files`, `username`/`password`, `remember` by kind, see Dialogs). With `id`, only that dialog (what a person saw). Error `not_found` if there is none. |
| `tab.menu` | `{"tab", "index"? \| "label"? \| "dismiss"?: true, "id"?}` | `{}`: picks from the tab's open menu as a person: the item at `index`, or the enabled one with that `label` (exactly, else ignoring case and spaces); `dismiss` closes it (Esc). With `id`, only that menu. `not_found` if none is open, `bad_request` for an item that can't be picked. See Menus. |
| `download.list` | `{"profile"?}` | `[Download]`, oldest first (see Downloads) |
| `download.cancel` | `{"id"}` | `Download` (waiting or in progress) |
| `download.send` | `{"id"}` | `Download`: gives a complete download to the person, as when it started at their tab (see Downloads); `client_unavailable` with no client that can `receive_download` |
| `client.list` | – | `[Client]`, in the order they connected (see Clients) |
| `client.inspect` | `{"id"}` | `Client` |
| `client.set_label` | `{"id", "label": text\|null}` | `Client`: a name for people; `""` or null removes it |
| `client.reply` | `{"call_id", "result"?, "error"?: {"code", "message"}}` | `{}`: answers a `client.call_requested` (one of `result` and `error`) |

### Installs

Every profile is a different Chrome install: it gets one when created and
keeps it. `Profile` shows it as `install`:

```
{"timezone": "Asia/Tokyo", "locale": "ja", "languages": "",
 "cores": 10, "memory_gb": 16,
 "window": {"x": 22, "y": 55, "width": 1200, "height": 1040}}
```

| Field | Pages see it as | New install |
|---|---|---|
| `timezone` | `Intl`, `Date`, in pages and workers | the current IP region’s, else this machine’s (`""`) |
| `locale` | Chrome's UI language: `Intl`'s default locale, form controls and validation messages, voices' names | the IP country's language (as Chrome would pick it), else `""` = en-US |
| `languages` | `navigator.languages`, `Accept-Language` | `""` = Chrome's default for the locale |
| `cores`, `memory_gb` | `navigator.hardwareConcurrency`, `navigator.deviceMemory`, `Sec-CH-Device-Memory`, V8's heap limit | a configuration this machine's chip was sold in |
| `window` | `screenX`/`screenY`, `outerWidth`/`outerHeight` | Chrome's default, zoomed, or a size of its own |

Give any of them in `install` to choose at creation. With both timezone and locale specified the initial lookup is skipped. Otherwise Airside looks up country and time zone over the chosen route (ipinfo.io, then ipapi.co). Direct lookups skip OS classification and do not store the IP. If both services fail, direct profiles and saved profiles can still be created with local defaults. Temporary proxied profiles require a working exit.

Whatever the install, pages see a stock Mac's fonts and voices: none the
person using this machine installed, and the voices list as a Mac in the
install's language shows it.

### Proxies

**The exit's OS.** With an HTTP or SOCKS proxy, the site's TCP connection
comes from the exit device, and sites read its OS from the TCP SYN (passive
OS fingerprinting). A Mac browser behind an Android or Windows exit is
flagged (fingerprint.com: `vpn_methods.os_mismatch`). Most residential exits
are Linux/Android or Windows; about 1 in 25 are Apple devices. Put
`{session}` where the provider's sticky-session token goes
(`http://groups-RESIDENTIAL,session-{session},country-JP:pass@proxy.apify.com:8000`)
and `profile.create` tries exits, 8 at a time, until one's device runs this
machine's OS, then keeps that exit (usually under a minute).
`Profile.exit`: `{ip, country, timezone, os, os_matches, timezone_matches,
country_matches}`. `timezone_matches`: the exit's clock shows the same time
as the profile's (its install's time zone, else this machine's);
`country_matches`: the exit's country is the install's region's (only when
the install has a region). Sites compare these with the IP.

A proxy is a URL: `socks5://user:pass@host:port` (also `socks5h://`, `socks://`)
or `http://user:pass@host:port`. `Profile` shows it without the
password. The server keeps the password in the login keychain on a Mac
(items "Airside Proxy", one per saved profile's id), in `secrets.json`
(mode 0600) elsewhere; never in `profiles.json`. A temporary profile's stays
in the server's memory and goes with it. All of the profile's traffic goes through it, names resolved by the
proxy. Airside runs a small local SOCKS5 relay in front of it (Chromium itself
can't log in to a SOCKS5 proxy), so the network stack sees a plain SOCKS5
proxy on 127.0.0.1.

WebRTC follows the proxy too, so a page sees one address:

- SOCKS5: WebRTC's UDP goes through the proxy (UDP ASSOCIATE). STUN answers
  with the proxy's address; peers connect to it. The proxy must support UDP
  ASSOCIATE (most SOCKS5 proxies do; some residential ones don't, and then
  WebRTC gets no UDP at all, never this machine's address).
- HTTP: an HTTP proxy carries no UDP, so the tab gets Chrome's WebRTC policy
  `disable_non_proxied_udp` (as with Chrome's `WebRtcIPHandling` policy):
  only TURN over TCP through the proxy, never a direct UDP path.

**Any profile, at any time.** Any saved or temporary profile can have a
proxy, a browser profile's copy too (Airside copies a browser profile
first). Changing the route or refreshing the region updates the clock, browser languages and country-specific formatting preferences on successful lookup. Process startup settings (including the UI locale) apply in new renderers. A failed lookup leaves existing preferences alone.

**WireGuard.** The Mac bundle includes airside-wireguard, a userspace device with an authenticated loopback SOCKS listener per profile. Choose a .conf with Address, DNS, a peer endpoint and AllowedIPs. Keep the file in place: only its path is saved. Pages use TCP and tunnel DNS; UDP forwarding is not supported. No system network changes or config shell hooks. On restart the route stays blocked until the helper is available.

**Changing a proxy** never mixes routes. Everything that used the old
route closes before anything goes over the new one:

1. The old route's local relay goes, and with it every connection through
   the old proxy: pooled sockets, HTTP/2 sessions, WebSockets, WebRTC's
   UDP. Its port closes too, so a request made meanwhile fails instead of
   going anywhere.
2. The new route's relay takes connections but holds them, while the
   network service gets the new config. Then requests still out on the old
   route fail as on a network change (`ERR_NETWORK_CHANGED`; a WebSocket
   closes with 1006, so the page's own reconnect goes over the new route),
   the host cache is cleared, and the socket pools, HTTP/2 and QUIC
   sessions and preconnects are closed (`CloseAllConnections`).
3. Then the new relay lets its connections go on. A request held by a
   breakpoint before it left goes over the new route when it continues.

Open tabs get the new route's WebRTC policy (above) for their next
connections. What step 2 can't reach, when going from no proxy to one: a
download already running, a WebSocket of a worker (not of a tab's frame),
and a WebRTC call already connected; they keep their direct connection
until they end. Reload the tab to be sure.

**Fail closed.** With a proxy, the profile's traffic goes only through it:
if the proxy can't be reached or refuses the login, requests fail (Chrome's
error page: `ERR_SOCKS_CONNECTION_FAILED`, `ERR_PROXY_CONNECTION_FAILED`);
nothing falls back to a direct connection. Removing the proxy
(`profile.set_proxy` with null) is the only way to go direct.

### Browser profiles

A person's own Chrome, Dia, Arc, Helium, Brave, Edge... profile can become a
Airside profile (Mac only): its cookies (signed-in sites), site storage and
HSTS are copied, not shared, and its cookies re-encrypted with Airside's key.
Reading the browser's cookie key asks the person once, in a keychain prompt.
`browsers.list` lists them. `tab.new` takes one as `profile`, and
`profile.create` as `from`: `{"browser": "dia", "profile": "Profile 3"}` (its
`browsers.list` id and dir). The first time, the server copies it into a new
saved profile ("Dia – Work", `imported_from` set); later ones use that
copy. `profile.import` always makes a new copy. The install is the
browser's languages and window, and this machine's own hardware. Errors:
`bad_request` (unknown browser), `import` (the copy failed: no such
profile, no access to its key...).

### Dialogs

Pages open dialogs through Chrome's own dialog code
(`//components/javascript_dialogs`), so they behave as in Chrome:
`alert()`, `confirm()`, `prompt()` stop the page's script until a person
answers; "Leave site?" appears when a page with a `beforeunload` handler (and
a user gesture) is left. A tab that is not visible gets Chrome's background-tab
rules (alert returns, confirm/prompt are suppressed, with Chrome's console
warning). The open dialog is the tab's `dialog` (a `tab.updated` event
announces it); answer it with `tab.dialog`. While it is open, input and
`tab.eval` fail with error `dialog`. In Airside's tab window it is a
sheet the person answers (through `tab.dialog`, with its `id`); so is the
permission prompt (`tab.permission`), and blocked pop-ups are a button in its
bar (`tab.open_popup`).

`<input type=file>` opens a `file` dialog (Chrome's FileSelectHelper rules:
only in a visible tab); answer with `files` (absolute paths). A folder upload
lists every file and then asks Chrome's "Upload N files to this site?"
(`upload`). In Desktop's tab window the person picks in Desktop's own file
panel, and the paths are the answer (the server reads them on its own Mac:
same machine for now).

HTTP authentication (`auth`, also for a proxy: `"proxy": true`) follows
Chrome's flow: for a page, a blank page commits and the "Sign in" prompt
waits over it; `username` and `password` sign in (into the network context's
auth cache, then the page reloads), cancel shows the server's own 401 page.
Answering one prompt answers the others waiting for the same realm.

Links to other apps (`zoommtg:`, `slack:`…) follow Chrome's external
protocol rules: one launch per user interaction, `mailto:` opens at once,
others ask "Open <app>?" (`protocol`, with `app`, `url`, and `remember` when
Chrome offers "Always allow"; Cancel is the default button), and nothing
happens when no app on the Mac handles the scheme. Accepting opens the app
where the person is: a client that can `open_url` (see Clients), else this
Mac (a Linux server refuses); `remember: true` saves the "Always allow"
choice in the profile.

Passkeys (WebAuthn, macOS): a `passkey` dialog asks to create or use a
passkey for the site. For requests allowing hybrid transport, Desktop shows
Chromium's one-time QR code. Scan with a nearby phone and approve there;
Bluetooth must be on. Launch the packaged app from Finder or with `open` so
macOS can request Bluetooth access. The dialog's `phone` state is `permission`
(accept with `text: "phone"` to request access), `denied`, `off`, `qr` or
`connecting`. Only in `qr` can Desktop fetch `tab.passkey_qr` with `tab` and
prompt `id`. The payload isn't in Tab JSON or exposed through share links.

Use This Mac / Continue requests local verification. Without a team-signed
keychain group, local passkeys are software keys saved in the Airside profile
(see `browser/mocks/README.md`), not synced iCloud passkeys.
With several saved passkeys a second dialog lists `accounts`; accept with
`text` set to one of them (default: the first).

### Menus

On a Mac, Chrome shows a `<select>`'s list as a native menu; a right click
shows Chrome's context menu. Here both are held as the tab's `menu` (a
`tab.updated` announces it) and picked from with `tab.menu`. Like the native
menus they are modal: while one is open, input fails with error `menu`
(`tab.eval` still works). A `<select>` gets the pick as from AppKit's menu
(`input` and `change` events). On Linux the page draws its own `<select>`
list, as Chrome does there, so it is not a menu.

The context menu has Chrome's items for what was clicked, those a tab here
can do (`command`): a link (`open_link_in_new_tab`,
`open_link_in_new_window`, `save_link_as`, `copy_link_address`), an image
(`open_image_in_new_tab`, `save_image_as`, `copy_image`,
`copy_image_address`), an editable field (`undo`, `redo`, `cut`, `copy`,
`paste`, `paste_and_match_style`, `select_all`), a selection (`copy`,
`search_web`), or the page (`back`, `forward`, `reload`,
`view_page_source`). New tabs open in the same profile. The page hears the
menu close as in Chrome. In Airside's tab window, while the person
has the page, the menu is a native menu where they clicked.

### Downloads

What becomes a download is Chrome's decision, so pages see what they would
in Chrome: a link with `download` (its name only for the same origin), a
response with `Content-Disposition: attachment` or one no page shows, "Save
Link As…". The file gets Chrome's name for it and goes to
`<home>/downloads/<profile>/` (" (1)" added if the name is taken). Each one
is a `Download` in its profile, with `download.created` and
`download.updated` events (progress at most twice a second). Agents list
them (`download.list`), wait for `complete`, and fetch the file from
`/download/<id>` (or read `path` on the same machine). They last until their
profile goes (deleted, or a temporary one erased) or the server stops.

A download that starts while a person is at its tab (a client shows it, or
they have the page) goes to them once complete: `receive_download` to the
client that can and connected last (see Clients). `download.send` does that
for any complete download. Airside saves it in the person's
Downloads folder, as Chrome does, or asks where for "Save … As…", and
answers `{"saved": true, "path"}` (`saved: false` if they cancelled the
panel); the Download's `delivered` says what happened.

### Clipboard

Pages copy to and paste from the server's own clipboard, never the person's.
Each profile has its own: a page pastes only what its profile copied. The agent
reads and writes it with `clipboard.read` and `clipboard.write` (then
`input.press Meta+v` pastes as a person). What the person copies while they
have the page (they paused the agent, or a show is open) goes to their own
clipboard: the tab's viewers get it as a `B` message, and Airside
puts it on the Mac's pasteboard. What the person pastes in their viewer
(⌘V) goes into the page and the profile's clipboard. The agent's copies
never reach the person's clipboard.

### Input (a person's hands)

Every input method takes `tab` and `person` (a name: same name, same simulated
person, see `browser/input/person.h`), and `agent` or `client` to name the
agent for people (see Who has the page). A target is `"x,y"` (CSS px in the
viewport), `"css=<selector>"` (open shadow roots too) or `"@<n>"`, an element
`tab.read` numbered (as long as its page lives). Actions take as long as the
person needs; the reply comes when they're done: `{}`, or `{"tab_closed":
true}`.

With `wait` (`"dom"` or `"load"`, as `tab.navigate`'s; default `"none"`), an
input call that makes the page navigate (a link, a form, a script) answers
once the new page is ready (at most `wait_ms`, 30000): clicks (but not into
a text field: `input.click` answers `"field": true` then) and Enter, Space
or a shortcut give the page 150 ms to start one. The reply then says what happened, for the
agent's next step: `{"navigated": true|false, "tab": Tab, "opened": Tab /* a
tab it opened */, "focus": "email" /* the type of the field with focus */,
"timed_out": true /* still loading */}`. A dialog the input brought up
answers at once (the Tab's `dialog`).

People's timing: the person (`browser/input/person.h`) types as a fast
typist (75-105 WPM across people, with their own rhythm, rollover and
pauses) and reaches with a hand on a trackpad (Fitts's law: a short reach is
about 120 ms). Text over 100 characters goes in as a paste, as a person
pastes what they copied (`paste`).

| Method | Params | Does |
|---|---|---|
| `input.click` | `target, count?, hold_ms?, button?: "left"\|"right", when?` | Reach and click. `when`: a selector; the hand waits on the target until it matches, then reacts. |
| `input.hover` | `target` | Reach onto the target. |
| `input.type` | `text, paste?` | Type into the focused element (accents via dead keys). `paste`: put it on the profile's clipboard and press ⌘V instead; default: only for text over 100 characters. |
| `input.press` | `keys` | A key or chord: `Enter`, `Meta+a`, `Shift+Tab`. Chrome's shortcuts work as in Chrome on macOS: the page gets the key first, then ⌘R / ⇧⌘R reload (asking "Confirm Form Resubmission" after a POST), ⌘[ ⌘] ⌘← ⌘→ back/forward, ⌘. stop, ⌘= ⌘- ⌘0 zoom, the Edit menu (⌘A ⌘C ⌘X ⌘V ⌘Z). ⌘W is reserved (the page never sees it) and closes the tab after the page's beforeunload; the result is then `{"tab_closed": true}`. |
| `input.scroll` | `dy, dx?, at?` | Two-finger trackpad swipes. |
| `input.pinch` | `scale, at?` | Two-finger pinch zoom (2 in, 0.5 out). |
| `input.drop` | `target, files` | Drop one or more local files (absolute paths on the server) on a target that accepts file drops. Returns an error if the page refuses. |
| `input.drag` | `from, to, hold_ms?` | Press, move, release; `hold_ms` long-presses first. Page drags stay in the tab. |
| `input.draw` | `points: [[x, y], ...]` | A freehand stroke with the button held. |
| `tab.eval` | `js, timeout_ms?` | JavaScript in an isolated world (invisible to the page); the result is its last expression's value (or what it `return`s). A promise is awaited (`await` works at the top) for up to `timeout_ms` (30000; then error `timeout`); an exception is error `failed` with its message. |
| `tab.read` | `limit?` | The page for an agent, in one call: `{"title", "url", "text", "cut", "refs", "scroll": {"y", "height"}, "viewport": {"width", "height"}}`. `text` is what the page shows, in reading order, one line per block (`#` headings, `-` list items), with the elements a person acts on numbered in place: `[12 link: Osaka]`, `[3 button: Search]`, `[7 email: Email = ""]`, `[9 select: Country = "France" (France \| Japan)]`, `[10 checkbox: I agree = off]`. Their numbers are targets (`"@12"`) and stay with their elements while the page lives. Hidden elements are left out; frames too. At most `limit` characters (12000; 0: all), `cut` if there was more. |
| `tab.screenshot` | – | `{"png"}` (base64, device px). Agents: `/tab/<id>/shot` is binary and smaller. |
| `clipboard.read` | – | `{"text", "html", "png"}` (each when copied; png in base64): what the tab's profile copied last |
| `clipboard.write` | `text` | `{}`: puts `text` on the profile's clipboard |

### Who has the page

A tab is an agent's or a person's from the start: `tab.new` opens an
agent's tab (`control: "agent"`; the CLI's `open`), or a person's with
`control: "person"` (Airside's New Tab). A tab a page opens (a
pop-up, a link to a new tab) is the person's if they had the opener's page,
else the agent's; a person's opens in the same window, as in Chrome, so the
opener's owner owns it (below), and Airside shows it unless it opened behind
(`Tab.opener`).

- **The person's tab:** they have the page (`control: "person"`,
  `paused: false`), and it follows the size of the client they opened it
  at (its owner, below), as a window being resized. When an agent's input comes (`input.*`), the agent
  takes the page, with the glow, as on its own tabs; the person takes it
  back with Pause (or Esc), `tab.control {paused: true}`, as on any tab.
  Reading (`tab.eval`, `tab.screenshot`, `clipboard.read`) takes nothing.
- **The agent's tab:** the agent has the page until the person takes it:
  Pause (or Esc) in Airside, or their click, key, scroll or paste in a
  viewer (below), or a show of it is opened. With `paused: true` or an
  opened handoff, API input normally waits. The CLI uses `queue: false`
  on `input.*`, `tab.navigate`, `tab.back`, `tab.forward` and `tab.reload`:
  a paused action returns an error immediately instead of running later
  on a page the person might have changed.
- **Giving it back:** the person can let the agent continue with
  `tab.control {paused: false}`, or the agent can use `airside take -t <id>`
  (`tab.take`) to resume and read the page. An opened show stays with
  the person until Done or dismissal. The viewer can take control again.
- **Activity:** `ls`, `read` and `take` show the last user gesture even after
  control returns. `last_human` stores only a category (click, keyboard,
  scroll, navigate, pause or take), a time and a flag in memory, never
  keystrokes or a history. Repeated gestures don't each trigger an event.

**Who owns the tab.** As in Rex, where a block follows the size of the
client that owns it, a tab can have one owner, a client (`Tab.owner`):
where a person took it. The page then follows the size of that client's
viewer (its `/stream`'s `size` and `move`), as a Chrome window a person
resizes. Another client's viewer shows the page scaled to fit, and its size
is kept for when it owns the tab. With no owner the page keeps its size: an
agent's tab doesn't change because someone looks at it.

- **Taking it:** a person's click, key, scroll, paste or toolbar use in a
  viewer makes its client the owner. So does `tab.own` (Airside calls it for
  Pause, "Use Here", and input it holds back while the agent has the page),
  and a person's `tab.new` with `client`. `request` only takes a tab no one
  owns. Owning a tab is the person taking the page: if the agent had it, it
  is paused (`paused: true`), as Pause does.
- **The line:** every claim puts the client in line. When the owner lets go
  (`tab.disown`), disconnects, or its last viewer of the tab closes, the tab
  goes to the client in line that took it last, else the one that asked last,
  else no one. A viewer without an `/events` connection of its own (`airside
  view`) is a client while it's connected (see Clients).
- **Ending:** when the agent has the page again (Let Agent Continue,
  `tab.control {paused: false}`, its input on a person's tab, a show's Done) no one owns
  the tab, no one is in line, and the page keeps its last size (or takes the
  size an agent set, see The page's size).
- Agents don't own tabs: a tab a person took is theirs, and input waits (or
  takes a person's tab, above).

`agent` names who drives the tab, for people (Desktop's sidebar and the
activity line, in the agent's own color). Each input call names it, by the
first of: its `agent` param; its `client` param, a connected client's id
(its label, else its name); its `person` (the CLI's `AIRSIDE_PERSON`), unless
that's `"default"`. None of them: `agent` is null. `tab.new` names an
agent's tab the same way.

The CLI has no current tab: every command that acts on a tab names it
(`-t <id>`), as every call here does, so agents running at once (even
under the same `AIRSIDE_PERSON`, in the same profile) never act on each
other's tabs. `airside open` prints the new tab's id first, and output
about a tab something opened gives its id. `airside help` lists which
commands take a tab.

### The page's size

An agent can give its tab another page size, to test a site at other
screen sizes (responsive layouts, mobile breakpoints): `tab.set_viewport
{"tab", "width": 390, "height": 844}` (the CLI's `airside viewport 390x844
-t <id>`, or `open <url> --viewport=390x844` from the start). It's a real
resize of the tab's Chrome window, not emulation: the page gets `resize`
events and `matchMedia` changes, and `innerWidth`/`innerHeight`,
`outerWidth`/`outerHeight` (the page plus Chrome's 87 px of tab strip and
toolbar, nothing at the sides), `screenX`/`screenY`, `visualViewport` and
`documentElement.clientWidth` all say what a Chrome 159 window resized to
that page size says. `screen.*` stays the real display, the device pixel
ratio stays 2, and it stays a desktop Chrome (no touch, no mobile user
agent). `tab.read` and shots show the new size.

The window is resized as a script resizing Chrome's window on a Mac does
(AppleScript's `set bounds`, measured with Chrome 159): its top-left stays,
moved left or up only as far as it takes to stay on the screen's work area.

- **Smaller than a person can drag Chrome's window** (500×375 outside, so
  a page under 500×288): allowed, as a script can make Chrome's window that
  small, but a site could take it for automation. `warnings` says so.
- **Wider than the work area:** allowed (Chrome's window then runs past
  the screen's edge, as only a script makes it), with the same warning.
- **Taller than the work area:** macOS keeps Chrome's window within it, so
  the page is at most the work area's height less 87 (997 on a 1728×1117
  MacBook screen with the menu bar); `warnings` says so.

It lasts until `reset: true` (the profile's window again, size and place),
or the tab closes, and comes back with the tab after a restart. Each tab
has its own; other tabs keep theirs.

**People.** The agent's size holds whenever no client owns the tab. A
viewer that doesn't own it shows the page scaled to fit, centred on its
background (Airside's native view and the viewer page alike). When a person
takes the tab (a click in it, Pause, Use Here), their viewer sets the size,
as before; the agent's size is kept, and holds again once no one owns the
tab (Let Agent Continue). `tab.set_viewport` meanwhile keeps the size for
then, and its answer names the owner. While the page is fullscreen the size
waits too.

```jsonc
// Viewport
{"width": 390, "height": 844 /* the page now: innerWidth, innerHeight */,
 "window": {"x": 22, "y": 55, "width": 390, "height": 931} /* screenX, screenY, outerWidth, outerHeight */,
 "work_area": {"x": 0, "y": 33, "width": 1728, "height": 1084} /* screen.avail* */,
 "set": {"width": 390, "height": 844} /* or null: its profile's window */,
 "owner": {"client", "label"} /* while a client owns the tab and its viewer sets the size */,
 "fullscreen": true /* only while the page is */,
 "warnings": ["390x844 is smaller than a person can make Chrome's window on a Mac ..."] /* when a page could tell */}
```

### Showing a tab to the user

`tab.show` puts a small card on screen (drawn by a client that can
`show_tab`: Airside): the tab's live thumbnail and a message. The user clicks it to open the tab in a window, does
what the message asks, and presses Done (or closes the window); or dismisses
the card. The call answers then. While a show is opened the person has the
page (`control: "person"`; the agent's input waits), and the window shows the
message and Done instead of Pause.

| Method | Params | Result |
|---|---|---|
| `tab.show` | `{"tab", "message", "wait"?: true, "link"?: true \| {"ttl"?, "uses"?}}` | `{"outcome": "done"\|"dismissed"}` (or the `Show` at once with `wait: false`). `link`: also a share link to the tab (the Show's `link`; see Share links) |
| `show.list` | – | `[Show]` |
| `show.wait` | `{"id"}` | `{"outcome"}` once the show ends (after `tab.show` with `wait: false`) |
| `show.open` | `{"id"}` | `Show` (the person has the page; a client shows the tab, as `tab.open_window`) |
| `show.done` | `{"id"}` | `Show` (the window closes, the agent has the page again; the caller continues) |
| `show.dismiss` | `{"id"}` | `Show` |

`Show`: `{"id": "s_7", "tab_id": "t_3", "message": "Sign in to continue",
"state": "waiting"|"opened"|"done"|"dismissed", "created": 1796000000.0,
"waiting_for": "client", "link": {"id": "sh_2", "url", "expires", "warning"?}}`
(`link` when it has one). `waiting_for` is there while the show waits and
no connected client can `show_tab`: it stays waiting, and the card appears
when one connects (a `show.updated` without it). Events: `show.created` /
`show.updated` with `show`; the hello state has `shows`. Closing the tab
dismisses its show.

### Share links

A one-time link that opens one tab, live, in any browser, the person's
phone above all, through their own relay and hostname (docs/sharing.md): to
sign in, enter a code, pass a challenge. `https://<hostname>/s/<token>`.

| Method | Params | Result |
|---|---|---|
| `share.create` | `{"tab", "ttl"?: 900, "uses"?: 1}` | `Share`, with `warning` if the relay isn't connected right now. `ttl`: seconds (30 to a day); `uses`: how many browsers may take it (1 to 10). `unavailable` while sharing isn't set up or has no certificate (the message says what's missing) |
| `share.list` | – | `[Share]`: links that haven't ended |
| `share.revoke` | `{"id"}` | `{"id"}`: ends it now |
| `sharing.status` | – | `Sharing` |
| `sharing.configure` | `{"enabled"?, "relay"?, "token"?, "hostname"?, "acme"?}` | `Sharing`: `relay` the relay: `wss://<name>[/path]` through Cloudflare (path `/.tunnel` if none), or its `host[:port]` directly (443); `token` one from `airside relay token` there (`ar1.<id>.<secret>`; never sent back), `hostname` the links' name (empty: the relay's name; a relay given as an address needs one), `acme`: `production` (the default) or `staging` (Let's Encrypt's test CA) |
| `sharing.renew` | – | `Sharing`: asks for a new certificate now |

```jsonc
// Share
{"id": "sh_2", "url": "https://relay.example.com/s/Kx…", "tab_id": "t_3", "show_id": "s_7" /* a show's */,
 "created": 1796000000.0, "expires": 1796000900.0, "uses": 1, "used": 0 /* browsers that took it */,
 "state": "waiting" | "opened" /* a browser has it */ | "open" /* and shows it now */,
 "opened_from": "203.0.113.9"}

// Sharing
{"enabled": true, "relay": "relay.example.com", "token": true /* one is set */,
 "hostname": "relay.example.com", "hostname_set": false, "acme": "production",
 "link": {"state": "off" | "connecting" | "connected" | "retrying" | "refused", "message"?, "since"?},
 "certificate": {"state": "none" | "requesting" | "valid" | "error", "hostname", "staging", "expires", "error"?},
 "ready": true /* links work now */, "why": "…" /* when not */, "shares": [Share]}
```

- **One browser:** the first browser to open a link is bound to it (a
  cookie) and is the only one that can open it, its files and its stream;
  another gets a page saying it was opened elsewhere. With `uses` above 1,
  another browser can take it over (the first one's view ends).
- **What it reaches:** the link's tab and nothing else. Through the relay
  only `/s/<token>…` answers; every other path is 404. Its view is the
  tab's `/stream` (a client of its own, "Shared link on <address>"), whose
  `rpc` can only answer the tab's prompts (`tab.dialog`, `tab.permission`,
  `tab.menu`; anything else is `forbidden`) and whose toolbar can't go to an
  address.
- **Who has the page:** opening it takes the tab as Airside does (see Who
  has the page): its client owns the tab, the page follows the browser's
  screen, and the agent waits; a show's link opens the show (`opened`)
  without asking Airside to show it. Done (in the page) is the show's Done;
  without a show, it hands the page back to the agent if the link took it.
- **It ends** on Done, the show's end, `share.revoke`, its expiry, the tab
  closing, or the server stopping; the browser's view says which (`E`'s
  reason: `done`, `dismissed`, `revoked`, `expired`, `closed`, `stopped`,
  `moved`).

### Network

Each tab's network and console, for agents debugging a site, from the
browser side only (as Chrome's webRequest sees requests for extensions),
never DevTools attached to the page: a page sees nothing but the outcome,
and a held request only as time, like a slow network. Requests that no rule
or breakpoint touches go to the network as before (the HTTP cache, CORS,
Chrome's TLS and HTTP/2 untouched). What can't be identical is in
`docs/chrome-parity.md`.

**Everything is per tab.** The log, rules, breakpoints, held requests,
throttling and console belong to one tab; a rule never touches another
tab's requests, even in the same profile. Ids (`r_12` requests, `n_3` rules,
`b_2` breakpoints) are unique in the server, and an id from another tab is
`not_found`, so a mistyped one can't release someone else's request. `all`
removes only the tab's own. Rules and breakpoints last until removed or
the tab closes (navigating keeps them); a closing tab's held requests go on.

The log: the tab's frames, their dedicated workers, and the shared and
service workers serving it. A worker serving several tabs: its requests are
logged in each of them, and none of their rules or breakpoints apply (no one
can tell whose a request is). Rules and request breakpoints match the URL a
request starts with (not where it is redirected); response breakpoints the
URL it ends at. CORS preflights are logged, not held or edited.

| Method | Params | Result |
|---|---|---|
| `network.log` | `{"tab", "id"?, "filter"?, "type"?, "limit"?}` | `[Request]`, oldest first: the tab's last 1000. `filter`: a part of the URL |
| `network.body` | `{"tab", "id", "request"?}` | `{"id", "mime_type", "size", "truncated", "body"` or `"body_base64"}`: the response body as the page got it (or the request's, `request: true`); kept up to 10 MB each, 64 MB per tab (oldest dropped first). `not_found` if none |
| `console.log` | `{"tab", "filter"?, "type"?, "limit"?}` | `[Message]`: the tab's last 1000 (`type`: a level) |
| `network.rule` | `{"tab", "url", "method"?, "type"?, ...Edits}` | `Rule` (`{"id": "n_1", "url", ...}`): until removed, edits, mocks, blocks, fails or throttles matching requests |
| `network.rules` | `{"tab"}` | `[Rule]` |
| `network.unrule` | `{"tab", "id"}` or `{"tab", "all": true}` | `{"removed": [ids]}` |
| `network.break` | `{"tab", "url", "method"?, "type"?, "stage"?: "request" \| "response", "timeout_ms"?: 60000}` | `Breakpoint` (`{"id": "b_1", ...}`): holds matching requests before they leave (request) or before the page gets their response (response); each goes on by itself after `timeout_ms`, so a forgotten breakpoint can't hang a tab |
| `network.breakpoints` | `{"tab"}` | `{"breakpoints": [Breakpoint], "held": [Paused]}` |
| `network.unbreak` | `{"tab", "id"}` or `{"tab", "all": true}` | `{"removed": [ids]}` |
| `network.wait` | `{"tab", "timeout_ms"?}` | `Paused`: the tab's oldest held request, now or when one is (`timeout` after `timeout_ms`; none: until the tab closes) |
| `network.continue` | `{"tab", "id", ...Edits, "new_url"?, "method_to"?}` | `{"id"}`: at the request stage, request edits go now, response edits when it comes, and `status` + `body` answer it without the network; at the response stage the page gets it edited |
| `network.fulfill` | `{"tab", "id", "status"?: 200, "headers"?, "body"?}` | `{"id"}`: a response without the network (or instead of the held one) |
| `network.fail` | `{"tab", "id", "reason"?: "ERR_FAILED"}` | `{"id"}`: fails it with Chrome's net error |
| `network.fetch` | `{"tab", "url", "method"?, "request_headers"?, "request_body"?, "like"?, ...Edits}` | `{"id", "status", "headers", "body"` or `"body_base64", "size"}`: a request through the tab's profile's own network (its cookies, proxy, Chrome's TLS), from the browser, so the page sees nothing; logged in this tab only. `like`: a logged request's method, headers and body |

**Edits**, the same for rules, continue and fetch:

```jsonc
{"set": [{"path": "user.name", "value": "\"Bo\""}],  // or {path: value}; a value is JSON, else a string.
                                                    // Paths: a.b[0].c, ..name (every key so named), *
 "replace": [{"old": "free", "new": "pro"}],         // every occurrence, plain text
 "headers": {"X-Debug": "1", "ETag": null},          // null removes one
 "status": 503,
 "body": "...", "body_base64": "...",
 "request": false,  // true: set, replace, headers and body edit the request instead
 "block": true,     // fails as Chrome's blocker does: ERR_BLOCKED_BY_CLIENT
 "fail": "ERR_CONNECTION_REFUSED",
 "throttle": "slow-3g"}  // offline, slow-3g, fast-3g, slow-4g, fast-4g (DevTools' presets)
```

A rule (or a request-stage continue) with `status` and `body` is a mock:
nothing is sent. A JSON path edit changes only that value's text in the
body; everything else stays byte for byte. Status and header edits of rules
and request-stage continues go in below CORS and the cache, as if the
server had sent them (an `Access-Control-Allow-Origin` you add counts;
`Set-Cookie` is stored); a response breakpoint's edits reach the page
after CORS.

```jsonc
// Request: a log entry
{"id": "r_12", "url", "method", "type": "document" | "stylesheet" | "script" | "image" | "font" | "media" | "fetch" | "xhr" | "websocket" | "ping" | "preflight" | "manifest" | "other" ...,
 "initiator": "https://example.com", "referrer", "frame": "main" | "sub", "worker": "dedicated" | "shared" | "service" | "worker" /* a worker's script */, "shared": true /* several tabs' */,
 "time": 1796000000.0, "headers": {...} /* the page's */, "sent_headers": {...} /* as they left: Cookie, Accept-Encoding... */,
 "body_size", "rules": ["n_1"],
 "state": "pending" | "paused" | "done" | "failed", "paused": "request" | "response", "resumed_by": "continue" | "fulfill" | "fail" | "timeout" | "page",
 "status": 200, "status_text", "response_headers": {...} /* as received, Set-Cookie too; joined by \n */, "mime_type",
 "protocol": "h2" | "h3" | "http/1.1" | "websocket", "remote": "1.2.3.4:443", "cached": true, "service_worker": true,
 "timing": {"dns", "connect", "ssl", "send", "wait", "headers"} /* ms */, "edited": true, "mocked": true,
 "redirects": [{"url", "status", "headers"}], "size", "encoded_size", "ms",
 "error": "ERR_NAME_NOT_RESOLVED", "blocked": true, "canceled": true,
 "messages": [{"dir": "sent" | "received", "opcode": "text" | "binary", "data" | "data_base64", "size", "time"}] /* WebSocket, the last 200 */}

// Paused: a held request
{"id": "r_12", "stage": "request" | "response", "request": {"url", "method", "type", "headers", ...},
 "response": {"status", "headers", "mime_type", "size"} /* response stage; its body: network.body */, "timeout_ms"}

// Message: the console, as text (no object previews: those need the renderer's inspector)
{"level": "debug" | "info" | "warning" | "error", "text": "Uncaught TypeError: ...", "source": "https://.../app.js", "line": 17,
 "frame": "main" | "sub", "time", "kind": "network" /* "Failed to load resource" */ | "crash" /* the renderer died */}
```

The console has `console.*` output, uncaught exceptions with their place,
CSP and mixed content warnings (as the page's renderer reports them), and
Chrome's "Failed to load resource" lines. Workers' own console output isn't
there (Chrome sends it only to DevTools).

**Events.** A client that asks gets the tab's events as they happen:
`/events?watch=network,console` (and `&tab=t_3` for one tab's only):
`network.request` (`request`), `network.sent`, `network.redirect`,
`network.response`, `network.done`, `network.failed`, `network.ws` (a
WebSocket message), each with `id`, and `console.message`; all with `tab`.
`network.paused` (`Paused`) and `network.resumed` (`id`, `by`) go to every
client.

### Clients

Every connection that holds `/events` open is a client (as in Rex): Airside,
the CLI while `airside client ls` runs, an agent's own program. It
says who it is in `/events`' query, all optional, percent-encoded:

```
GET /events?kind=desktop&name=Airside%20Desktop&version=0.1.0&host=MacBookPro&can=show_tab,open_url
```

- `kind`: `desktop`, `cli`, `agent`, ...
- `name`, `version`: the program.
- `host`: the machine it runs on (`gethostname`).
- `can`: what the server may route to it, comma-separated:
  - `show_tab`: show a tab to a person (the card and the tab's window:
    `client.call_requested` "show_tab" `{"tab_id"}`, answered `{"shown": true}`
    once the window is open);
  - `open_url`: open a link in another app on the person's machine;
  - `receive_download`: save a download on the person's machine
    (`client.call_requested` "receive_download" `{"download_id",
    "profile", "tab_id", "filename", "url", "mime_type", "page_url",
    "size", "save_as"}`; the client fetches `/download/<download_id>` and
    answers `{"saved": true, "path"}`; it has 10 minutes, for a Save panel);
  - `pick_file`: later.
- `label`: a name for people, as `client.set_label` sets it.
- `watch`: `network`, `console` (comma-separated) for those events, and
  `tab`: of one tab only (see Network).

A tab's viewer (`/stream`) is a client's: its `hello` names the client
(`client`: Airside puts its id in the viewer's URL, `/viewer/<tab>?client=c_3`).
One that names none (`airside view`, the viewer page in a browser) is a
client of its own while it's connected, from its hello's `kind`, `name`,
`version` and `host` (`kind: "view"`, `name: "airside view"`); it can't be
asked anything. Taking a tab there makes that client its owner (see Who has
the page).

The server gives it an id (`"c_3"`, in the hello's `client`) for as long as
it stays connected; reconnecting makes a new one, and a label lasts as long
as the connection (send it again in the query). Values are cut at 256 bytes.
Events to everyone: `client.connected` (`client`), `client.updated`
(`client`, after `client.set_label`), `client.disconnected` (`id`).

**Calls to a client.** When the server needs a client to do something, it
sends that client alone `{"type": "client.call_requested", "call_id":
"call_4", "action": "open_url", "args": {...}}`. The client does it and
answers with `client.reply {"call_id", "result"}` (anything, `null` for
nothing) or `{"call_id", "error": {"code", "message"}}` (`not_supported`,
`refused`, ...). Unanswered after 10 s, the call fails with `timeout`; if
the client disconnects first, `client_unavailable`. A reply to a call that
is over fails with `not_found`.

**Routing:**

- `tab.show`: to the clients that can `show_tab`, from the `show.*` events;
  with none connected the show waits (`waiting_for`, above).
- `tab.open_window` and `show.open`: "show_tab" to the client that can
  `show_tab` and connected last, unless a viewer shows the tab already.
- Downloads a person started, and `download.send`: `receive_download` to
  the client that can and connected last (see Downloads).
- Links a page opens in another app (`mailto:`, `zoommtg:` ...; Chrome's
  external protocol rules have said yes): `open_url` with `{"url",
  "tab_id"}`, to the client that can `open_url` and connected last. Airside
  opens it with the Mac's default app for it and answers
  `{"opened": true}`, or `not_found` when no app handles the scheme. If the
  client goes away before it answers, the next one gets it. With none
  connected, a Mac server opens it itself; a Linux server doesn't open it
  (logged).

## Events

`{"type": ...}` plus a payload:

| Type | Payload |
|---|---|
| `hello` | `client`, `state` |
| `profile.created` / `profile.updated` / `profile.deleted` | `profile` / `profile` / `id` (`profile.updated` also when its tabs open, close or move: its `tab_ids`, and when its exit is known) |
| `settings.updated` | `settings` |
| `tab.created` / `tab.updated` | `tab` |
| `tab.closed` | `id`, `profile` |
| `board.created` / `board.updated` | `board` (`board.updated` when its title, tabs, pages or pile change) |
| `board.page` | `board` (its id), `page`: a page was added to the board's log, or changed (its title, favicon, a new shot) |
| `board.forgotten` | `id`, `profile` |
| `tab.thumb` | `id` (a new thumbnail is available) |
| `stats` | `stats` (about every 5 s while a client is connected) |
| `show.created` / `show.updated` | `show` |
| `download.created` / `download.updated` | `download` |
| `sharing.updated` | `sharing` (share links' setup, relay link or certificate changed) |
| `share.created` / `share.updated` | `share` |
| `share.ended` | `id`, `reason` |
| `client.connected` / `client.updated` | `client` |
| `client.disconnected` | `id` |
| `client.call_requested` | `call_id`, `action`, `args` (to one client only; see Clients) |
| `network.paused` / `network.resumed` | `tab`, and the `Paused` / `id`, `by` (see Network) |
| `network.*`, `console.message` | `tab`, … only to clients that watch them (see Network) |
| `server.restarting` | – (the server stops to start again: `server.restart`; clients wait for it rather than start one) |

## Saved profiles

Tabs belong to profiles. The server keeps its saved profiles in its home
directory, so they survive a restart:

- `profiles.json`: each saved profile's id, name, folder (`Chrome/Default`,
  `Chrome/Profile N`), install, proxy (without its password: see Proxies),
  exit and `imported_from`, in order, and the id counter. The folders hold
  the profiles' cookies, logins and storage, encrypted with the password in
  `Safe Storage` (0600), which the server keeps and gives the lib.

After a restart every saved profile comes back with all its data and its
tabs (below). Temporary profiles are not saved: their folders (the lib's
`<home>/Temporary`) are erased, with their tabs. Ids are never reused.

### Tabs survive restarts

A saved profile's tabs are kept in its folder, `Airside Tabs.json`, written
(atomically) a second after they change and when the server stops: a crash
loses a second or two. For each tab, in order: its id, url, title, favicon,
its history as Chrome's session restore keeps a tab (the current entry and up
to 6 on each side, each with its page state: scroll position and form fields,
a POST's passwords left out), and Airside's own: `agent`, `opened_by`,
`opener`, whether the person had the page (`paused`, or their own tab),
and the page size an agent set (`agent_viewport`).

When the server starts (`server.restart`, an update, a crash, a reboot), every
saved profile's tabs come back before the socket opens, with the same ids
(so the ids agents kept and Airside's selection still point at them), in
order, `"loaded": false`. As Chrome's restored background tabs, a tab loads
only once it's needed: a viewer shows it, or an agent's call uses it (input,
`tab.eval`, `tab.read`, screenshots, network, navigation, reload), which
loads it and waits for its page (DOMContentLoaded) first. Thumbnails don't
load it (there's none until it has loaded). It loads as Chrome loads a
restored tab: the page sees a restore (`PerformanceNavigationTiming.type`
`back_forward`, `performance.navigation.type` 0, as Chrome 158), with its form
fields and scroll position back, its history (Back works), its
sessionStorage, and the profile's session cookies (Chrome set to "Continue
where you left off").

What doesn't come back: temporary profiles and their tabs; open dialogs,
prompts and menus; shows and share links; held network requests, rules and
logs; downloads in progress; the pages' live state (JavaScript, media,
WebSockets), as in Chrome. Ownership (`owner`) starts over: no client owns
a restored tab. A tab the person had paused (or their own tab) stays theirs.

## Sessions

The v0 wire and storage names remain `board` / `boards`, and a tab’s container
is its `profile`. Each new tab needs an explicit container, even inside a
session. A link or reopened page keeps its original container. No default
container is created. A session’s `containers` lists its participating IDs;
`profile` is only present on single-container sessions for compatibility.
Each container stores just its own history and screenshots. A shared group ID
joins these histories for the graph and session-wide rename, close and delete.
Deleting a container drops its part, leaving the other tabs and pages intact.

A session is one run of work: the tabs opened for one task, and how each page
was reached. Home shows sessions. The sidebar shows tabs and a preview
of the page graph. The preview opens the full graph.
Every tab is on one board:

- `tab.new`'s `from` (a page on a board, or a tab: its page now), `board`
  (an id) or `board_title` (found or started, above).
- A tab a page opens (a link to a new tab, a pop-up) goes on its opener's
  board.
- An agent's run: `tab.new`'s `session`, which the CLI's `open` sends (the
  agent's process, the first above the shell; `AIRSIDE_SESSION` to set it).
  Its tabs go on one board until it has been idle for an hour.
- Otherwise a new board: a person's New Tab, an agent's first `open`.
  It's titled from its first page (a search's query, else the page's title)
  until someone names it (`board.rename`).

**The page log.** Each page a tab goes to (a navigation to another document
that commits) is a Page: url, title, favicon, time, cause, and its parent,
the page it was reached from: `from`'s page, else the page before it in its
tab, else, for a tab's first page, the page its opener was on. An agent's tab
no page opened, without `from`, comes from its board's page that links to
its address (each open tab's page is looked at in an isolated world, as
`tab.eval`; a link inside a redirect's address counts), else from the page
the agent read or acted on last. Causes: `open` (`tab.new`), `go`
(an agent's `tab.navigate`), `person` (the address bar, a person's New Tab),
`link` (the page went there: a link, a form, a script), `back`/`forward` (to
a page the log hadn't seen). Back to a page seen before is that Page again,
so the next page branches from it, and nothing is lost when Chrome's history
drops the pages after it. A reload, or the same address again in the tab
(typed, or an agent's `go` without `from`), is the same Page. A closed tab's
Page opened again (`tab.new`'s `page`, Airside's card)
is that Page, now the new tab's. A script's redirect, or a page that goes on by
itself within 3 s with no one acting on it, stays one Page. Pages within a
document (`pushState`, a fragment) update its Page. `about:blank` isn't a
page. A board keeps at most 1000 pages.

**Shots.** Each Page has a small JPEG (480 px wide), `/shot/<page>`. A
second after load and after agent actions, the server draws the JPEG and
PDF from the same recording. Video, canvas, WebGL and missing recordings
can require a copy of the tab's frame. It also copies the last frame as
the tab leaves the page (before the server's own navigations
and an agent's clicks, and when a navigation starts). A discarded or
unloaded tab takes none.

**Kept.** A saved profile's boards, pages and shots are in its folder,
`Airside Boards.json` and `Airside Shots/`: they outlive their tabs (closed
tabs' pages stay on the board) and restarts, and restored tabs come back on
their board, at their page. A temporary profile's are in memory and go with
it. A board none of whose tabs is open goes 30 days after it was last
active; a profile's shots are kept under 200 MB (64 MB for a temporary one),
the oldest pages' of boards with no open tab going first.

## Memory Saver

Rendering optimizations are independent of discarding. An unwatched agent
page stays visible to scripts, with its original viewport, device scale,
DOM, input and animation frame clock. It skips offscreen prepainting.

On macOS, after one second without a pixel consumer, eligible agent tabs
can also release their picture tiles. Chromium keeps the drawing commands;
it does not unload the page. This does not free all graphics memory: video,
canvas, WebGL and subframes can have their own resources. Active viewers,
playing video, audible pages, media capture, picture-in-picture, fullscreen,
PDFs and debug Skia capture are excluded from this release policy.

The first screenshot after release waits for a newly presented frame before
copying actual compositor pixels. Concurrent requests share this wait; if
presentation fails or times out (two seconds), the copy fails rather than
returning an empty surface. Opening a viewer or taking control restores
normal painting. Burst copies keep the tiles warm. On macOS, after a cold
copy of an eligible unwatched page, Airside asks the compositor to return
to Core Animation layers while the image encodes. Warm copies still share
a delayed redraw. For A/B testing, start the server with
`--disable-features=AirsideEarlyCopyRedraw` to delay cold redraws too, or
`--disable-features=AirsideOnDemandRaster` to keep viewport tiles allocated.

Chromium may reuse a compatible same-site renderer within a container,
subject to its main-frame and memory thresholds. Tabs keep independent
documents and session storage, but can share a main thread and crash fate.
A container is still a separate browser context.

After tile release, if **all** tabs using a renderer are eligible unwatched
agents, the renderer can also return unused allocator pages. It waits for
agent calls to finish and checks that JS allocation has quieted. Large JS
bursts can trigger an earlier incremental V8 collection, rate-limited across
the renderer. This neither unloads live objects nor changes page visibility.
Viewers, calls, media, edits and downloads on a sibling tab also block this
policy. For A/B testing, `--disable-features=AirsideIdleReclaim` disables
both extra steps; `--disable-features=AirsideIdleHeap` disables only the
extra V8 opportunity.

A tab is idle when no viewer shows it and no call uses it. In `balanced`
(the default) and `maximum`, eligible person-opened pages stop painting after
about 5 seconds idle. This may fire a visibility change; returning to a warm
tab shows its live document again. If it stays idle:

- `balanced`: discard after 15 minutes, or start trimming after 30 seconds
  while the server process tree exceeds 512 MiB. This is a soft budget:
  active or protected pages may exceed it. The Mac client isn't counted.
- `maximum`: start discarding after 15 seconds regardless of memory use.
- `moderate`: no early hiding, discard after 6 hours. `off`: neither.

Agent tabs and explicit pauses retain long timeouts (6, 4 and 2 hours for
moderate, balanced and maximum). Sleep time doesn't count. Checks are
periodic and the oldest eligible tabs go first, in batches. Discarding
reloads the page on next use; in-memory JS state is lost. It stays in its place with its id, url,
title and favicon, `"loaded": false, "discarded": true`, and loads again the
way a restored tab does (above): a viewer shows it, or an agent's call
waits for its page first. The page then sees what Chrome's discarded tabs
see: `document.wasDiscarded`, `PerformanceNavigationTiming.type`
`back_forward` and `performance.navigation.type` 0 (Chrome 159), its form
fields, scroll position, history and sessionStorage back, and no unload
events when it went.

Kept as Chrome keeps them: a tab that plays or just played sound (a
minute), shows picture-in-picture, is a PDF or not a web page, has
notifications allowed, uses the camera, microphone or screen, Bluetooth or
USB, or has text the person or agent typed; and one that changed its title
or favicon while no one watched, or was shown again more than 15 times (5 in
`moderate`). Also kept: a tab with an open prompt, a call waiting on it, or
an agent's network rules, an in-progress download, a beforeunload handler,
a POST result, or fullscreen content. A tab the browser declines to discard
isn't tried again until it's used.

Before profiles held tabs there were sessions, kept in `sessions.json`. A
server that finds that file drops it at start: it keeps its id counter, and
a temporary session's proxy password leaves the keychain. Saved profiles are
unaffected. Old clients' `session.*` calls get `unsupported`.

## Rules

- Thumbnails are produced only while some client holds `/events` open, at most every ~2 s
  per tab. A tab frozen to save memory keeps its last thumbnail.
- The server keeps running when clients disconnect. Clients never own state.
- New fields may be added; clients must ignore unknown fields and event types.
