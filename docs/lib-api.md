# The server API on the lib

Where each method, endpoint and event of the server API (`docs/api.md`) goes
once the server sits on `public/tewaza.h`: the `tewaza.h` call(s) behind it,
or **server** when the server does it alone (with what it does). The rule is
`docs/architecture.md`'s: the lib keeps only what a page could tell apart or
what an agent needs to act like a person.

The server keeps every id (`s_`, `t_`, `p_`): it hangs its ids on handles
with `tewaza_*_set_userdata` and gets handles back from the events.

Status: the server does everything below on `tewaza.h`: sessions and
profiles in `server/sessions.cc`; tabs, tools, prompts, shows, stats,
`/thumb` and `/favicon` in `server/tabs.cc` and `server/router.cc`;
`/stream` in `server/tab_stream.cc`; installs in `server/installs.cc`, the
exit lookup and screening in `server/exits.cc`, browser import in
`server/browser_import.mm`, proxy passwords in `server/secrets.cc`, and
the Safe Storage password (given to the lib) in `server/safe_storage.cc`.
`tewaza server run` calls `tewaza_server_main` (`server/server_main.h`):
`cli/engine_mac.cc` from the framework, `app/main_linux.cc` in
`tewaza-engine`.
Nothing reaches into the lib: since step 4 the lib draws no window (Tewaza
Desktop shows tabs over `/stream`), and the tab window bridge is gone. The
server keeps its ids in its own maps, by handle.

Rows marked *(not in api.md)* are in the server's method list
(`server/router.cc`, `Methods()`) or endpoints (`server/server.cc`) but not
yet in `api.md`.

## Methods

| Method | Lib call(s) | Server's part |
|---|---|---|
| `server.version` | `tewaza_version` | adds its own version and API number |
| `server.stats` | `tewaza_app_memory` | counts its tabs and sessions |
| `server.methods` | `tewaza_tools` | its own methods, plus the lib's tools (with `tab` added to their params) |
| `server.quit` | `tewaza_app_quit` | saves its state in `runtime.will_quit` |
| `session.list` | – | server: its sessions |
| `session.new` | `tewaza_profile_open` (`path` NULL, `install`, `proxy`) for a temporary profile, lazily, on its first tab; `tewaza_profile_fetch` for the exit lookup; `tewaza_machine_configurations`, `tewaza_chrome_default_window`, `tewaza_work_area`, `tewaza_chrome_locale_for_country`, `tewaza_region_for` to make the install | server: the session, the install generation, the exit lookup (skipped when `timezone` and `locale` are given) and the `{session}` exit screening (fetches with `"proxy"` set, one per candidate, from a probe profile), refusing an exit it can't locate; a browser profile is copied on first use, as `profile.import` |
| `session.close` | `tewaza_tab_close` for each tab, `tewaza_profile_close` for its temporary profile (erased) | server: forgets the session |
| `session.rename` | – | server |
| `session.link` | as `profile.import` for a browser profile not copied yet | server: which profile its new tabs open in (open tabs keep theirs); a browser profile is copied on first use |
| `profile.list` | – | server: its saved profiles (`profiles.json`) |
| `profile.create` | `tewaza_profile_open` (a new folder, `install`, `proxy`); `tewaza_profile_fetch` and the parity queries as in `session.new`; `tewaza_profile_install` to save what it runs as | server: id, name, folder name ("Profile N"), install generation, exit lookup, saving it |
| `profile.set_proxy` | `tewaza_profile_set_proxy` | server: saves the proxy (its password in the keychain on Mac, `secrets.json` elsewhere) |
| `profile.delete` | `tewaza_profile_delete` | server: closes its sessions' tabs first (or lets `profile.closed` do it), forgets it |
| `tab.list` | `tewaza_tab_state` | server: its tabs, by session |
| `tab.new` | `tewaza_tab_new` (opening the session's profile first if needed) | server: id, session; `Tab` JSON = its ids + `TabState` |
| `tab.close` | `tewaza_tab_close` (`as_person` false) | server |
| `tab.navigate` | `tewaza_tab_navigate` | server |
| `tab.open_window` | – | server: `client.call_requested` "show_tab" to a client that can show a tab (Desktop opens its window on `/viewer/<tab>`); answers once its viewer connects. `window_open` = a `/stream` viewer is connected |
| `tab.close_window` | – | server: ends the tab's `/stream` viewers ('E' `hidden`) |
| `tab.permission` | `tewaza_tab_answer` (the tab's `permission` prompt, `{"decision"}`) | server: finds the prompt's id |
| `tab.open_popup` | `tewaza_tab_answer` (the `popup` prompt, `{"accept": true}`) | server: `blocked_popups` lists the prompts' ids |
| `tab.dialog` | `tewaza_tab_answer` (the tab's dialog prompt) | server: finds the open dialog's id (or checks the given `id`); `not_found` if none |
| `tab.menu` | `tewaza_tab_answer` (the tab's `select` or `context_menu` prompt, `{"index"}`, `{"label"}` or `{"accept": false}`) | server: finds the open menu's id |
| `download.list` | – | server: its downloads, by session |
| `download.cancel` | `tewaza_download_cancel` | server |
| `download.send` | – | server: `receive_download` to a client |
| `clipboard.read`, `clipboard.write` | `tewaza_call(tab, "clipboard.*", ...)` | server: strips `tab` |
| `tab.control` | `tewaza_tab_set_paused` | server: while a show of the tab is opened, records what the person will have after it |
| `tab.eval` | `tewaza_call(tab, "tab.eval", ...)` | server: strips `tab`, forwards the rest |
| `tab.screenshot` | `tewaza_call(tab, "tab.screenshot")` (or `tewaza_tab_screenshot`, PNG) | server |
| `input.click`, `input.hover`, `input.type`, `input.press`, `input.scroll`, `input.pinch`, `input.drag`, `input.draw` | `tewaza_call(tab, "input.*", ...)` | server: strips `tab`; sets the tab's activity line ("Typing …") for viewers; `{"tab_closed": true}` when `tab.closed` (`keyboard`) comes during ⌘W |
| `tab.show` | `tewaza_tab_set_paused` (true while the show is opened, unless the person had paused already; false again on Done) | server: the show flow, a card on a client that can show one, waiting for done or dismissed |
| `show.list` | – | server |
| `show.open` | `tewaza_tab_set_paused` | server: pauses for the show and asks a client to show the tab, as `tab.open_window` |
| `show.done` | `tewaza_tab_set_paused(false)` | server: answers the `tab.show` caller |
| `show.dismiss` | `tewaza_tab_set_paused(false)` | server |
| `browsers.list` | – | server: browser import |
| `profile.import` | `tewaza_profile_open` on the copied folder | server: copies the browser's profile, re-encrypting cookies with the Safe Storage password it gives the lib (`tewaza_config_t.safe_storage_password`) |
| `profile.reimport` | `tewaza_profile_close`, then `tewaza_profile_open` again | server: as `profile.import` |

## Endpoints

| Endpoint | Lib call(s) | Server's part |
|---|---|---|
| `/rpc` | as the methods above | server: the transport, the method registry, JSON errors |
| `/events` | `runtime.event` | server: turns lib events into API events (below), the `hello` snapshot, the 5 s stats timer |
| `/download/<id>` | – (the file the lib saved where the server said) | server: reads and sends it |
| `/thumb/<tab>?w=` | `tewaza_tab_screenshot` (JPEG, `width`, `last_frame`) | server: the ~2 s thumbnail timer while a client watches |
| `/favicon/<tab>` *(not in api.md)* | `tewaza_tab_favicon` | server: `?v=` from `TabState.favicon.version` |
| `/stream/<tab>` *(not in api.md)*, `/viewer/<tab>` | `tewaza_tab_capture_start` (BGRA, or SKIA and BGRA for the viewer's pixel regions) / `_ack` / `_stop`, `tewaza_tab_person_input`, `tewaza_tab_go`, `tewaza_tab_navigate`, `tewaza_tab_set_window_bounds` (the viewer's pane), `tab.hand` and `tab.cursor` events | server: the WebSocket, JPEG encoding, the stream's message format (`server/tab_stream.h`) |

## Events

| API event | From the lib | Server's part |
|---|---|---|
| `hello` | `tewaza_tab_state` for each tab | server: the snapshot of its sessions, profiles, shows, stats |
| `session.created` / `session.updated` / `session.closed` | – | server (`session.updated` also when a page opens a tab in it: `tab.opened`) |
| `tab.created` | `tab.opened` (page-opened tabs; the server makes the others itself) | server: gives it an id in the opener's session |
| `tab.updated` | `tab.updated`, `prompt.opened`, `prompt.closed` | server: adds its ids, `window_open`, `activity`, and maps `TabState.prompts` back to `dialog`, `menu`, `permission_prompt`, `blocked_popups` |
| `download.created` / `download.updated` | `download.started` (the server saves it at once: `tewaza_download_save` into `<home>/downloads/<session>/`), `download.updated` | server: its ids and session, routing to the person |
| – (`/stream`'s `B`) | `tab.copied` with `by: "person"` | server: to the tab's viewers, for the person's clipboard; the agent's copies go nowhere |
| `tab.closed` | `tab.closed`; `tab.close_suggested` (the server closes the tab if its session has others) | server: adds `session_id`, drops it from the session |
| `tab.thumb` | – (`tab.updated` with `loading` false is a hint) | server: its thumbnail timer |
| `profile.created` / `profile.updated` | – | server |
| `profile.deleted` | `profile.closed` (`erased` true) | server |
| `show.created` / `show.updated` | – | server |
| `stats` | `tewaza_app_memory` | server: its timer |

## Also moving

What the server needs from the lib that isn't an API method:

| Need | Lib |
|---|---|
| Starting the engine | `tewaza_main` with `tewaza_config_t` and `tewaza_runtime_t`; the server starts in `runtime.ready` |
| The socket thread reaching the engine | `tewaza_app_post` |
| Links to other apps (`protocol` prompts accepted, `mailto:`) | `runtime.open_external` (server: open on the person's machine) |
