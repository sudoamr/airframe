# The server API on the lib

Where each method, endpoint and event of the server API (`docs/api.md`) goes
once the server sits on `public/airframe.h`: the `airframe.h` call(s) behind it,
or **server** when the server does it alone (with what it does). The rule is
`docs/architecture.md`'s: the lib keeps only what a page could tell apart or
what an agent needs to act like a person.

The server keeps every id (`s_`, `t_`, `p_`): it hangs its ids on handles
with `airframe_*_set_userdata` and gets handles back from the events.

Status: the server does everything below on `airframe.h`: profiles (and
which tabs each has) in `server/profiles.cc`; tabs, tools, prompts, shows, stats,
`/thumb` and `/favicon` in `server/tabs.cc` and `server/router.cc`;
`/stream` in `server/tab_stream.cc`; installs in `server/installs.cc`, the
exit lookup and screening in `server/exits.cc`, browser import in
`server/browser_import.mm`, proxy passwords in `server/secrets.cc`, and
the Safe Storage password (given to the lib) in `server/safe_storage.cc`.
`airside server run` calls `airside_server_main` (`server/server_main.h`):
`cli/engine_mac.cc` from the framework, `app/main_linux.cc` in
`airside-engine`.
Nothing reaches into the lib: since step 4 the lib draws no window (Airside
shows tabs over `/stream`), and the tab window bridge is gone. The
server keeps its ids in its own maps, by handle.

Rows marked *(not in api.md)* are in the server's method list
(`server/router.cc`, `Methods()`) or endpoints (`server/server.cc`) but not
yet in `api.md`.

## Methods

| Method | Lib call(s) | Server's part |
|---|---|---|
| `server.version` | `airframe_version` | adds its own version and API number |
| `server.stats` | `airframe_app_memory` | counts its tabs and profiles |
| `server.methods` | `airframe_tools` | its own methods, plus the lib's tools (with `tab` added to their params) |
| `server.quit` | `airframe_app_quit` | saves its state in `runtime.will_quit` |
| `profile.list` | – | server: its saved profiles (`profiles.json`) and temporary ones, with their tabs |
| `profile.create` | `airframe_profile_open` (a saved profile: its new folder; a temporary one: `path` NULL), lazily, on its first tab, with `install` and `proxy`; `airframe_profile_fetch` for the exit lookup; `airframe_machine_configurations`, `airframe_chrome_default_window`, `airframe_work_area`, `airframe_chrome_locale_for_country`, `airframe_region_for` to make the install; as `profile.import` for `from` | server: id, name, folder name ("Profile N"), the install generation, the exit lookup (skipped when `timezone` and `locale` are given) and the `{session}` exit screening (fetches with `"proxy"` set, one per candidate, from a probe profile), saving it (a saved one) |
| `profile.rename` | – | server |
| `profile.close` | `airframe_tab_close` for each tab; a temporary profile: `airframe_profile_delete` (erased) | server |
| `profile.set_proxy` | `airframe_profile_set_proxy` | server: saves the proxy (its password in the keychain on Mac, `secrets.json` elsewhere) and looks up the exit; lib: closes the old route before the new one carries anything |
| `profile.delete` | `airframe_profile_delete` | server: closes its tabs first (or lets `profile.closed` do it), forgets it |
| `tab.list` | `airframe_tab_state` | server: its tabs, by profile, in order |
| `tab.new` | `airframe_tab_new` (opening the profile first if needed; making a temporary profile, or copying a browser profile, as `profile.create`) | server: id, profile; `Tab` JSON = its ids + `TabState` |
| `tab.move` | – | server: the order of the profile's tabs |
| `tab.close` | `airframe_tab_close` (`as_person` false) | server |
| `tab.navigate` | `airframe_tab_navigate` | server |
| `tab.reload` | `airframe_tab_go` (`AIRFRAME_NAV_RELOAD`) | server: answers once `tab.updated` says the page loaded |
| `tab.back`, `tab.forward` | `airframe_tab_go` (`AIRFRAME_NAV_BACK`, `AIRFRAME_NAV_FORWARD`) | server: checks `can_go_back`/`can_go_forward`; waits as `tab.navigate`; an agent's call waits while the person has the page |
| `network.rule`, `network.rules`, `network.unrule`, `network.break`, `network.breakpoints`, `network.unbreak`, `network.wait`, `network.continue`, `network.fulfill`, `network.fail`, `network.body`, `network.fetch` | `airframe_call(tab, "network.*", ...)`: the lib keeps each tab's rules, breakpoints, held requests and bodies (they act inside the browser process, below the page) and makes their ids (`n_`, `b_`, `r_`) | server: strips `tab`; for `network.fetch` with `like`, adds the logged request's method and headers |
| `network.log`, `console.log` | – (`network.*` and `console.message` events) | server: each tab's ring buffers (`server/network_log.cc`), dropped with the tab |
| `tab.open_window` | – | server: `client.call_requested` "show_tab" to a client that can show a tab (Desktop opens its window on `/viewer/<tab>`); answers once its viewer connects. `window_open` = a `/stream` viewer is connected |
| `tab.close_window` | – | server: ends the tab's `/stream` viewers ('E' `hidden`) |
| `tab.permission` | `airframe_tab_answer` (the tab's `permission` prompt, `{"decision"}`) | server: finds the prompt's id |
| `tab.open_popup` | `airframe_tab_answer` (the `popup` prompt, `{"accept": true}`) | server: `blocked_popups` lists the prompts' ids |
| `tab.dialog` | `airframe_tab_answer` (the tab's dialog prompt) | server: finds the open dialog's id (or checks the given `id`); `not_found` if none |
| `tab.menu` | `airframe_tab_answer` (the tab's `select` or `context_menu` prompt, `{"index"}`, `{"label"}` or `{"accept": false}`) | server: finds the open menu's id |
| `download.list` | – | server: its downloads, by profile |
| `download.cancel` | `airframe_download_cancel` | server |
| `download.send` | – | server: `receive_download` to a client |
| `clipboard.read`, `clipboard.write` | `airframe_call(tab, "clipboard.*", ...)` | server: strips `tab` |
| `tab.control` | `airframe_tab_set_paused` | server: while a show of the tab is opened, records what the person will have after it |
| `tab.eval` | `airframe_call(tab, "tab.eval", ...)` | server: strips `tab`, forwards the rest |
| `tab.screenshot` | `airframe_call(tab, "tab.screenshot")` (or `airframe_tab_screenshot`, PNG) | server |
| `input.click`, `input.hover`, `input.type`, `input.press`, `input.scroll`, `input.pinch`, `input.drag`, `input.drop`, `input.draw` | `airframe_call(tab, "input.*", ...)` | server: strips `tab`; sets the tab's activity line ("Typing …") for viewers; `{"tab_closed": true}` when `tab.closed` (`keyboard`) comes during ⌘W |
| `tab.show` | `airframe_tab_set_paused` (true while the show is opened, unless the person had paused already; false again on Done) | server: the show flow, a card on a client that can show one, waiting for done or dismissed |
| `show.list` | – | server |
| `show.open` | `airframe_tab_set_paused` | server: pauses for the show and asks a client to show the tab, as `tab.open_window` |
| `show.done` | `airframe_tab_set_paused(false)` | server: answers the `tab.show` caller |
| `show.dismiss` | `airframe_tab_set_paused(false)` | server |
| `browsers.list` | – | server: browser import |
| `profile.import` | `airframe_profile_open` on the copied folder | server: copies the browser's profile, re-encrypting cookies with the Safe Storage password it gives the lib (`airframe_config_t.safe_storage_password`) |
| `profile.reimport` | `airframe_profile_close`, then `airframe_profile_open` again | server: as `profile.import` |

## Endpoints

| Endpoint | Lib call(s) | Server's part |
|---|---|---|
| `/rpc` | as the methods above | server: the transport, the method registry, JSON errors |
| `/events` | `runtime.event` | server: turns lib events into API events (below), the `hello` snapshot, the 5 s stats timer |
| `/download/<id>` | – (the file the lib saved where the server said) | server: reads and sends it |
| `/thumb/<tab>?w=` | `airframe_tab_screenshot` (JPEG, `width`, `last_frame`) | server: the ~2 s thumbnail timer while a client watches |
| `/favicon/<tab>` *(not in api.md)* | `airframe_tab_favicon` | server: `?v=` from `TabState.favicon.version` |
| `/stream/<tab>` *(not in api.md)*, `/viewer/<tab>` | `airframe_tab_capture_start` (BGRA, or SKIA and BGRA for the viewer's pixel regions) / `_ack` / `_stop`, `airframe_tab_person_input`, `airframe_tab_go`, `airframe_tab_navigate`, `airframe_tab_set_window_bounds` (the viewer's pane), `tab.hand` and `tab.cursor` events | server: the WebSocket, JPEG encoding, the stream's message format (`server/tab_stream.h`) |

## Events

| API event | From the lib | Server's part |
|---|---|---|
| `hello` | `airframe_tab_state` for each tab | server: the snapshot of its profiles, tabs, shows, stats |
| `profile.created` / `profile.updated` / `profile.deleted` | `profile.closed` (a temporary profile erased) | server (`profile.updated` also when its tabs open, close or move) |
| `tab.created` | `tab.opened` (page-opened tabs; the server makes the others itself) | server: gives it an id in the opener's profile |
| `tab.updated` | `tab.updated`, `prompt.opened`, `prompt.closed` | server: adds its ids, `window_open`, `activity`, and maps `TabState.prompts` back to `dialog`, `menu`, `permission_prompt`, `blocked_popups` |
| `download.created` / `download.updated` | `download.started` (the server saves it at once: `airframe_download_save` into `<home>/downloads/<profile>/`), `download.updated` | server: its ids and profile, routing to the person |
| – (`/stream`'s `B`) | `tab.copied` with `by: "person"` | server: to the tab's viewers, for the person's clipboard; the agent's copies go nowhere |
| `tab.closed` | `tab.closed`; `tab.close_suggested` (the server closes the tab if its profile has others) | server: adds `profile`, drops it from the profile (erasing a temporary profile with its last tab) |
| `tab.thumb` | – (`tab.updated` with `loading` false is a hint) | server: its thumbnail timer |
| `profile.created` / `profile.updated` | – | server |
| `profile.deleted` | `profile.closed` (`erased` true) | server |
| `show.created` / `show.updated` | – | server |
| `stats` | `airframe_app_memory` | server: its timer |
| `network.*`, `console.message` | the same events | server: into the tab's log, with `tab`; only to clients watching them (`/events?watch=`), `network.paused` and `network.resumed` to all |

## Also moving

What the server needs from the lib that isn't an API method:

| Need | Lib |
|---|---|
| Starting the engine | `airframe_main` with `airframe_config_t` and `airframe_runtime_t`; the server starts in `runtime.ready` |
| The socket thread reaching the engine | `airframe_app_post` |
| Links to other apps (`protocol` prompts accepted, `mailto:`) | `runtime.open_external` (server: open on the person's machine) |
