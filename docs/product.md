# hand: human web control for agents, as a library

> **Working name: `hand`.** `libhand` / `hand.h` / `hand_*` / CLI `hand`
> (`hand click e12`, `hand fill e3 "hi"`). Alternatives: `glove` (the agent
> wears a human hand), `mitt`, `palm`, `reach`. Renaming is mechanical; pick
> before Phase 2 so the C symbols, socket and skill name don't change twice.

**The build plan for the library is in [`docs/lib.md`](lib.md).** This file
covers the product around it (Hand Server, Tewaza Desktop, CLI).

## Goal

Take what the Helium fork already does (human-paced native input, isolated
reading, simulated person, visible agent cursors, CLI) and ship it as an
**in-process library** that any macOS app can embed, the way libghostty
embeds a terminal:

* **The host draws the browser.** Tabs, sidebar, omnibox, split views:
  all host UI, in any style. The library hands out one `NSView` per tab.
* **Less detectable.** Chrome's full browser layer stays (`chrome/`,
  `ChromeContentBrowserClient`, `ChromeContentRendererClient`), so pages see
  real Chrome: `window.chrome`, PDF viewer, permissions, codecs. Input keeps
  going through `RenderWidgetHostViewMac`'s own path. No DevTools, no OSR.
* **Minimal RAM.** Savings come from the process model and the background-tab
  lifecycle, not from stripping things a page can observe.
* **A powerful CLI.** The same command language as `helium-agent` today, plus
  what an embedder makes possible: file uploads, JS dialogs, downloads,
  permission prompts, clipboard paste.

Decisions so far:

* The engine is an in-process lib (`libhand`). Our own product embeds it in
  **Hand Server**, a background app that runs it Rex-style. **Tewaza Desktop** (menu
  bar + dashboard) and the CLI are clients of that server. See
  [Tewaza Desktop and Hand Server](#tewaza-desktop-and-hand-server).
* Keep `chrome/` with host-backed windows.
* macOS first (the native input path is AppKit-specific). Keep `hand_core`
  portable so a Linux backend stays possible.

Non-goals: OSR rendering (background tabs render
detached in real views, as Helium's do today), Windows.

## Where the code stands today

| File | Size | Depends on | Destination |
|---|---|---|---|
| `person.cc/.h` | 760 | `base::TimeDelta`, `gfx::PointF/RectF`, `base::RandDouble`, `base::Hash` | **hand_core** (no Chromium) |
| `page_script.cc/.h` | 700 | string helpers only (it's JS source) | **hand_core** |
| CLI parsing + command table (in `agent_service.cc`) | ~400 of 1300 | `base::Value` | **hand_core** |
| `tab_driver.cc/.h` | 2400 | `content/public`, `helium_native_input.h`, **2 chrome/ spots** | **hand_content** |
| `content/…/helium_native_input*` + hooks in `RenderWidgetHostViewMac`, `RenderWidgetHostImpl`, `popup_menu_helper_mac.mm` | | content internals | stays a content patch (rename `hand_native_input`) |
| `agent_overlay.cc/.h` | 540 | `views::Widget` over the browser window | split: interface in **hand_content**, Views impl (Helium) + CALayer impl (lib) |
| `agent_server.cc/.h` | 150 | `net/server`, unix socket | **hand_content** (transport) |
| `agent_service.cc/.h` | 1300 | `Browser`, `TabStripModel`, `ProfileManager`, prefs | split: registry/dispatch → **hand_content**; tabs/windows/profiles → `TabProvider` impls |
| Settings page (`agent_page/*`, `helium_agent_handler`) | | WebUI | Helium only |

The two `chrome/` touch points in `tab_driver.cc`:

* `PlaceIfDetached()` reads the window frame and the shown tab's view origin
  from `BrowserWindowInterface` / `TabStripModel`.
* `UpdateAttention()` calls `TabStripModel::SetTabNeedsAttention`.

Both become calls on a small `TabHost` delegate.

## Architecture

```
┌──────────────────────────────────────────────────────────────────┐
│ Host app (Swift/ObjC): its own window, tab UI, sidebar, omnibox  │
├─────────────────────────── hand.h (C ABI) ───────────────────────┤
│ hand_embed    app lifecycle · profiles · tabs → NSView · host    │
│               callbacks · CALayer cursor overlay · TabHost impl  │
├──────────────────────────────────────────────────────────────────┤
│ hand_content  TabDriver · AgentRegistry + dispatch · socket      │
│               server · TabHost / TabProvider / CursorOverlay     │
│               interfaces                                         │
├──────────────────────────────────────────────────────────────────┤
│ content patch hand_native_input (RenderWidgetHostViewMac hooks)  │
├──────────────────────────────────────────────────────────────────┤
│ hand_core     person model · page scripts · command grammar ·    │
│               snapshot format  (plain C++20, builds in seconds)  │
└──────────────────────────────────────────────────────────────────┘
        Helium fork = another consumer of hand_content (Views impls),
        so the existing browser keeps working as the regression test.
```

### hand_core (no Chromium)

* Own tiny types (`hand::Duration`, `hand::Point`, `hand::Rect`, an RNG
  interface) with zero-cost adapters to `base::`/`gfx::` in hand_content.
* `person`: traits per agent name, reach/correction model, keyboard fingers,
  swipe model. **Pure functions of (traits, RNG, request) → timed events.**
* `page_script`: the isolated-world JS (snapshot outline, targets, values).
* `command`: argv grammar, flag parsing, help text, exit codes. Today this is
  spread through `AgentService::HandleCli`. One table drives the CLI, the C API
  and the help text.
* Standalone build (CMake or GN-standalone) with unit tests, plus a
  **replay check** against `prototype/detect/sessions/`: generate the same
  gestures from the model and compare distributions (`analyze.py`) with
  recorded human sessions. Tuning `person` then takes a few seconds, not a
  4-hour Chromium build.

### hand_content (content/ only)

```cpp
// What TabDriver needs from whoever owns the tab's window.
class TabHost {
 public:
  virtual bool IsShown() = 0;                    // page-visible, in a window
  virtual gfx::Rect WindowFrame() = 0;           // screen DIP
  virtual gfx::Point ShownViewOrigin() = 0;      // where a shown tab's view sits
  virtual void SetAttention(bool) = 0;           // "an agent is working here"
  virtual std::unique_ptr<CursorOverlay> CreateOverlay() = 0;
};

// What the agent registry needs to list/open/close tabs and profiles.
class TabProvider {
 public:
  virtual std::vector<TabRecord> Tabs() = 0;
  virtual void NewTab(const NewTabParams&, TabCallback) = 0;
  virtual void CloseTab(TabId) = 0;
  virtual void Focus(TabId) = 0;
  virtual std::vector<ProfileRecord> Profiles() = 0;
  virtual void CreateProfile(const std::string&, ProfileCallback) = 0;
  virtual bool DeleteProfile(const std::string&) = 0;
};
```

* `TabDriver` loses its `chrome/` includes and takes a `TabHost*`.
* `AgentRegistry` (the generic part of `AgentService`): agents, colours, refs,
  idle cleanup, tool dispatch through `hand_core::command`.
* `AgentServer`: the unix socket, unchanged apart from the name.
* Helium implements `TabHost`/`TabProvider` on `TabStripModel`/`Browser`
  (moving today's code). The library implements them on its own tab registry.

### hand_embed (the library)

**How tabs exist without Chrome's windows (approach A, start here).** Run
`ChromeMain` with `--no-startup-window` and Helium's first-run and
session-restore disabled. Keep `ProfileManager`, `ChromeBrowserMainParts`,
`ChromeContentBrowserClient` and extension systems. Create each tab with
`content::WebContents::Create(profile)` plus
`TabHelpers::AttachTabHelpers()`, so per-tab Chrome behaviour (PDF, autofill,
password manager, permissions, extension content scripts, uBlock filtering)
is real. A lib `WebContentsDelegate` sends popups, `window.open`, close
requests, fullscreen, file choosers and JS dialogs to host callbacks.
Permission prompts go through a custom `PermissionPrompt` factory, also to
the host.

**Approach B (only if A breaks too much):** a `Browser` per host window with
a lib `HostBrowserWindow : BrowserWindow`, mostly stubs, delegating geometry
to the host. That gives extensions a real `chrome.tabs` view and
`TabInterface`. Cost: a ~150-method interface that churns every milestone,
and code that `static_cast`s `BrowserWindow` to `BrowserView`. Decide in the
Phase 4 spike.

**macOS embedding requirements:**

* The host's `NSApplication` must be the library's `HandApplication` (or
  conform to `CrAppProtocol`/`CrAppControlProtocol`). Chromium's event
  handling depends on it.
* The library owns the run loop: `hand_app_run()` runs Chromium's
  NSApplication-based message pump, and host AppKit UI works normally inside
  it. No external-pump mode: it's a known source of input lag.
* The bundle carries the framework and the helper apps
  (`<App> Helper`, `(Renderer)`, `(GPU)`, `(Plugin)`). `scripts/package-host.sh`
  assembles and signs them.

**Each tab's view** is a lib `HandTabView` (`NSView`). It contains the
`WebContentsViewCocoa` plus a non-hit-testing `CALayer` overlay for agent
cursors. The page can't see that overlay; it isn't in the page's compositor
frame. A host can turn off the drawn cursor and get cursor events instead.

**Window geometry is a fingerprint.** `outerWidth/outerHeight`, `screenX/Y`
and `screen.avail*` come from the `NSWindow` the view sits in. A
chromeless host gives `outerHeight == innerHeight`, a known kiosk/headless
tell. The library takes the host's real window frame and **reported
browser-chrome insets** (defaulting to plausible values), and reuses
`PlaceDetachedView` for tabs that aren't in a window.

### hand.h sketch

```c
typedef struct hand_app_s*     hand_app_t;
typedef struct hand_profile_s* hand_profile_t;
typedef struct hand_tab_s*     hand_tab_t;
typedef struct hand_agent_s*   hand_agent_t;

typedef enum { HAND_MEMORY_DEFAULT, HAND_MEMORY_LEAN } hand_memory_e;

typedef struct {
  void (*title)(void* ud, hand_tab_t, const char* title);
  void (*url)(void* ud, hand_tab_t, const char* url);
  void (*favicon)(void* ud, hand_tab_t, const uint8_t* png, size_t len);
  void (*loading)(void* ud, hand_tab_t, bool loading, double progress);
  void (*audio)(void* ud, hand_tab_t, bool audible);
  void (*attention)(void* ud, hand_tab_t, bool agent_working);
  // Host decides where a new tab/popup goes; return NULL to block.
  hand_tab_t (*new_tab)(void* ud, hand_tab_t opener, const char* url,
                        hand_disposition_e, hand_tab_t created);
  void (*close_request)(void* ud, hand_tab_t);
  void (*permission)(void* ud, hand_tab_t, hand_permission_e,
                     const char* origin, hand_reply_t);
  void (*dialog)(void* ud, hand_tab_t, hand_dialog_e, const char* message,
                 const char* default_text, hand_reply_t);
  void (*file_chooser)(void* ud, hand_tab_t, const hand_file_chooser_s*,
                       hand_reply_t);
  void (*download)(void* ud, hand_tab_t, const hand_download_s*);
  void (*fullscreen)(void* ud, hand_tab_t, bool on);
  void (*crashed)(void* ud, hand_tab_t);
} hand_tab_callbacks_s;

typedef struct {
  const char* user_data_dir;
  const char* app_name;           // socket/info-file namespace for the CLI
  bool        agent_socket;       // expose the CLI socket
  hand_memory_e memory;
  hand_tab_callbacks_s tab;
  void* userdata;
} hand_app_config_s;

int        hand_main(int argc, char** argv);  // first thing in main()
hand_app_t hand_app_new(const hand_app_config_s*);
void       hand_app_run(hand_app_t);
void       hand_app_quit(hand_app_t);

void hand_profile_open(hand_app_t, const char* name,
                       void (*cb)(void* ud, hand_profile_t), void* ud);
// list / create / delete …

hand_tab_t hand_tab_new(hand_profile_t, const char* url, void* tab_ud);
void*      hand_tab_view(hand_tab_t);                 // NSView*
void       hand_tab_set_shown(hand_tab_t, bool shown);  // visibility state
void       hand_tab_set_window_chrome(hand_tab_t, hand_insets_s);
void       hand_tab_navigate(hand_tab_t, const char* url);
void       hand_tab_back(hand_tab_t);   /* forward, reload, stop, zoom … */
void       hand_tab_close(hand_tab_t);

// Agents: one entry point, the same grammar as the CLI (hand_core::command).
hand_agent_t hand_agent_get(hand_app_t, const char* name);
void hand_agent_exec(hand_agent_t, int argc, const char* const* argv,
                     void (*done)(void* ud, int exit_code, const char* text,
                                  const uint8_t* png, size_t png_len),
                     void* ud);
```

## Tewaza Desktop and Hand Server

The product built on the library: a background **server** that owns the
browser, and a **Mac app** that shows what it's doing. Same split as Rex:
the server keeps sessions running whether or not anything is looking, and
the app is a client.

```
                ┌──────────────────────────────────────────────────┐
  hand CLI ───► │ Hand Server.app   (LSUIElement: no Dock icon)    │
  agents   ───► │  libhand: Chromium, profiles, sessions, agents   │
                │  tabs render in the background, detached         │
                │  opens real windows on request                   │
                │  HTTP over unix socket: /rpc + /events (SSE)     │
                └────────▲──────────────────────────▲──────────────┘
                         │ rpc, events, thumbnails  │
                ┌────────┴──────────────┐   ┌───────┴──────────┐
                │ Tewaza Desktop        │   │ other clients    │
                │ menu bar item + menu  │   │ (scripts, hosts) │
                │ dashboard window      │   └──────────────────┘
                └───────────────────────┘
```

Why split:

* Agents keep working when the app is quit or crashes. The CLI works with
  no UI open.
* The server is our own app, so the library's embedding requirements
  (`HandApplication`, run loop, helper apps) cost nothing here.
* One browser process tree is shared by every agent and session, not one
  per client. That matters for RAM.

### Model

| Thing | What it is | Lifetime |
|---|---|---|
| **Profile** | A Chromium profile: cookies, logins, storage, extensions | Until deleted |
| **Session** | A named piece of agent work ("book flights", "pi: research"). Holds tabs. Started by an agent (`hand session new`) or from the app | Until closed |
| **Tab** | A page in a session, driven by agents | Until closed |
| **Agent** | A name (`--agent=pi`) with its own person traits, cursor and colour. Can work in several sessions | While connected |

A session is either:

* **Linked to a profile.** It uses that profile's cookies and logins, shared
  with every other session linked to the same profile and with the user's own
  windows of it. Use this for "log in once, let agents use it".
* **Unlinked (default).** It gets a fresh **temporary on-disk profile**,
  deleted when the session closes. Don't use an off-the-record profile here:
  incognito is detectable (for example, `navigator.storage.estimate()`
  reports a much smaller quota), and a fresh normal profile is not. A session
  can be linked later; its tabs move to the linked profile on their next
  navigation.

Each session also gets a **virtual window**: a plausible, stable window
frame and chrome insets that its detached tabs report to pages
(`PlaceDetachedView`). When a real window opens for one of its tabs, it
opens at that frame, so the page doesn't see its window jump.

### Hand Server

* **Install and launch** (like Rex): Tewaza Desktop ships the server and installs
  it to
  `~/Library/Application Support/<bundle id>/Server/Versions/<v>/Hand Server.app`.
  The app or the CLI starts it on demand (`open -g`, or a LaunchAgent
  registered with `SMAppService` for start-at-login). It stays alive while
  sessions exist. With no sessions and no clients it can exit after a grace
  period (configurable).
* **Endpoint:** `~/Library/Application Support/hand/server.sock`, mode 0600,
  plus `server.json` (pid, version, socket). The transport stays HTTP over the
  unix socket, so the CLI stays `sh` + `curl`:
  * `POST /rpc`: `{"method": "session.new", "params": {…}}` → result or error.
  * `GET /events`: Server-Sent Events, e.g. `tab.created`, `tab.updated`
    (title, url, favicon, loading), `tab.closed`, `session.*`,
    `agent.status` ("pi · clicking ‘Sign in’"), `server.stats`.
  * `GET /thumb/<tab>?w=320`: JPEG of the tab's last frame.
* **Self-describing API** (like `rex api`): `server.methods` returns every
  method with its arguments, result and description. `hand api list`,
  `hand api describe session.new` and `hand api call …` read it, so the CLI
  never lags the server.
* **Methods (v1):**
  `server.version`, `server.stats` (tab count, footprint per process type),
  `server.methods`;
  `profile.list|create|delete`;
  `session.list|new|close|rename|link` (`link` takes a profile or `null`);
  `tab.list|new|close|open_window|close_window`;
  `agent.list|exec` (`exec` takes the CLI grammar from `hand_core::command`).
* **Thumbnails:** produced only while a client subscribes to them (the
  dashboard or menu is open). They come from a compositor copy of the tab's
  last frame, at most every ~2 s per visible tile, scaled down. A tab frozen
  by the RAM plan is **not** woken for a thumbnail; it shows its last frame.
  Later: share IOSurfaces for live 30 fps tiles.
* **Real windows:** `tab.open_window` opens a server-owned window for the
  tab, at its session's virtual-window frame. It has minimal chrome (title,
  URL, back/forward, "Return to background"). Your own mouse and keyboard go
  straight into the real view, as in Helium. The page sees what it would see
  when a person switches to a background tab: it becomes visible and focused.
  Agents can keep driving while it's open, and their cursor shows on it.
  Closing the window puts the tab back in the background.

### Tewaza Desktop

SwiftUI. A `MenuBarExtra` (window style) and a dashboard `Window`. It runs as
an accessory (menu bar only), and shows a Dock icon only while the dashboard
is open. It's only a client: quitting it changes nothing for agents.

**Menu bar item:** the logo and the number of open tabs, e.g. `◉ 10`. It
tints while any agent is acting.

**Menu (the right side of the sketch):** one row per session, most recently
active first:

```
┌──────────────────────────────────────────┐
│ [thumb]  Book flights          pi        │
│          3 tabs · typing in “From”       │
│ [thumb]  Research: laptops    claude     │
│          5 tabs · idle 2 min    {Work}   │
│ …                                        │
├──────────────────────────────────────────┤
│ Open Dashboard…                     ⌘D   │
│ New Session…                             │
│ Pause All Agents                         │
│ Server: 10 tabs · 1.4 GB        Quit…    │
└──────────────────────────────────────────┘
```

The thumbnail is the session's most recently driven tab. `{Work}` marks a
session linked to a profile. Clicking a row opens the dashboard on that
session.

**Dashboard (the window in the sketch):**

* **Sidebar: sessions.** Name, agent(s), tab count, and the linked profile
  or "temporary". Context menu: rename, link to profile…, close session. A
  "Profiles" section at the bottom manages profiles (create, delete, open a
  window to log in by hand).
* **Grid: the selected session's tabs** as live thumbnails. Each tile shows
  favicon, title, the agent's status line and a coloured border while an
  agent drives it. **Click a tile → the server opens a real window for that
  tab** (`tab.open_window`). Context menu: close tab, copy URL, move to
  session.
* Footer: server stats (tabs, RAM by process type), pause/resume agents.

Everything comes from `/events` and `/thumb`. The app keeps no state of its
own, so several clients see the same thing.

## The CLI

* Rename `helium-agent` to `hand`, and keep `helium-agent` as an alias
  for a while. It talks to Hand Server's socket, and starts the server if
  it isn't running (exit 69 only if that fails). `--server=<socket>` /
  `HAND_SERVER=` target another server, e.g. the Helium fork's own socket.
* **Sessions:** `hand session new "Book flights" [--profile=Work]` prints
  the session id. `--session=<id|name>` / `HAND_SESSION=` puts an agent's
  commands in that session (new tabs open there). Also `hand session list`,
  `close`, `rename`, `link <session> <profile|none>`.
* **Server:** `hand server start|stop|status`, plus `hand api list|describe|call`.
* Commands that come for free once the library owns the delegate:
  * `upload T file…`: answers the file chooser a click on `T` opens. The
    click is real; only the macOS panel is skipped, the same way `<select>`
    menus are held today.
  * `dialog accept|dismiss ["text"]`: JS `alert/confirm/prompt/beforeunload`.
  * `permission allow|deny <kind>`: the prompt the page just raised.
  * `downloads`, `download-wait`: list, wait, and report the path.
  * `paste "text"` sets the pasteboard and types ⌘V. Long text arrives the
    way a person would paste it.
  * `key-hold Shift 800`: a key held down (games, shortcuts, range select).
  * `drag A B --via=x,y…`, `drag A B --hold=…`: shaped drags for sortable
    lists and canvases.

## RAM plan

Per-tab memory is mostly renderer processes. Measure first, then change only
what a page can't observe.

| Knob | Observable by page? | Notes |
|---|---|---|
| Same-site agent tabs share a renderer (`--process-per-site` for agent profiles, `--renderer-process-limit`) | No | biggest win with many agent tabs |
| Turn off the spare renderer (`SpareRendererForSitePerProcess`) | No | saves one idle renderer |
| Idle agent tabs follow normal background-tab lifecycle (hidden → throttled → frozen → discarded) instead of "kept rendering" | Only as a normal background tab | wake on `exec`. Arguably *more* human than always-rendering |
| Discard idle agent tabs after N min | `document.wasDiscarded` on wake (normal Chrome) | reload on next command |
| Drop on-device model / optimization guide / other background services | No | much already gone in ungoogled |
| Limit back/forward cache entries | Barely (fewer `pageshow.persisted`) | keep bfcache on |
| `--jitless`, `--lite-mode`, disable WASM | **Yes** (timing, feature checks) | **don't** |

`HAND_MEMORY_LEAN` turns on the safe rows. A harness
(`scripts/mem-bench.sh`) opens N agent tabs over a fixed site list through
the CLI. It records `footprint` per process type for the Helium baseline vs
the library in DEFAULT and LEAN, and writes a table to `docs/mem/`.

## Detection acceptance gate

Every phase that touches the browser layer must pass a **fingerprint parity**
run: the same pages (`prototype/detect/`, plus public fingerprint suites)
loaded in stock Helium and in a library host, with the JSON diffed. Any new
difference is a bug unless it's explained here. Covers: `navigator.*`,
`userAgentData`, `window.chrome`, plugins/PDF, `canPlayType`, permissions
states, window/screen geometry, visibility/focus sequences, input event
traits (pressure, wheel phases, coalescing, key locations).

## Phases

1. **Name + layout.** Pick the name. Create top-level `//hand/{core,content,embed}`
   in the patch set (`patches/hand/`), applied after Helium's patches. The
   Helium fork keeps building throughout.
2. **Extract hand_core.** Move `person`, `page_script` and the command grammar.
   Add own geometry/time/RNG types and adapters. Standalone build, unit tests,
   replay check against `prototype/detect/sessions`. *No Chromium build
   needed.*
3. **Decouple hand_content.** Add the `TabHost`/`TabProvider`/`CursorOverlay`
   interfaces. Move `TabDriver` off `chrome/`, and split `AgentService` into
   `AgentRegistry` (generic) + `HeliumTabProvider` (Browser/TabStripModel) +
   the Views overlay. Helium behaves identically (CLI smoke test + detector
   run).
4. **Embedding spike (the risky part).** Framework target with exported C
   entry points, `HandApplication`, helper packaging, `--no-startup-window`
   boot, approach-A tabs in a bare `NSWindow`. Checklist: pages load, PDF,
   uBlock, permission prompt, file chooser, download, fullscreen,
   `window.open`, extension content scripts, crash recovery, agent CLI works,
   **parity gate passes**. Outcome: keep A, or add B for extension `tabs` APIs.
5. **hand.h + Hand Server.** Stabilise the C API. Build Hand Server on it:
   the session/profile model, virtual windows, `/rpc` + `/events` + `/thumb`,
   `server.methods`, `tab.open_window` with the CALayer cursor overlay, and
   on-demand launch.
6. **Tewaza Desktop.** Menu bar item and menu, the dashboard (sessions sidebar, tab
   grid, profiles), server install/launch, start at login. It can be built
   earlier against a mock server that speaks the same API, since it only
   talks to the socket.
7. **CLI v2.** Rename, add sessions, `server`, `api`, `upload`, `dialog`,
   `permission`, `downloads`, `paste`, `key-hold`, shaped drags. Update
   `skills/helium-browser` → `skills/hand`.
8. **RAM.** Add the mem-bench harness and baseline, then LEAN mode knob by
   knob, each passing the parity gate.
9. **CI.** Extend `Track upstream`/`Verify patches` to build the framework
   and Hand Server, and run parity + CLI smoke on the build. Release Tewaza Desktop
   with the server inside.

## Risks

* **Chrome assumes Browser windows.** Many features reach for
  `BrowserView`/`BrowserWindow` (extension popups, some permission UIs,
  find bar, profile pickers). Approach A has to route or stub each one. The
  Phase 4 checklist finds them early.
* **Rebase cost.** Approach B's `BrowserWindow` churns every milestone. Keep
  the content hooks as small as today's.
* **NSApplication ownership.** Hosts must adopt `HandApplication`. That
  rules out embedding in apps that already own a different NSApplication
  subclass. This doesn't apply to Hand Server, which is our own app.
* **Windowless rendering.** Hand Server usually has no windows at all, so
  every agent tab is detached. Phase 4 must confirm that detached tabs
  render, take input and report their virtual window consistently, with
  nothing ever on screen.
* **Licensing.** Helium is GPL-3.0, so a library built from it and the apps
  linking it in-process are GPL-3.0 too.
* **No such thing as undetectable.** The goal is "a real Chrome with a person
  at it". Sites' terms and human checks still apply: the skill keeps
  "stop and ask the user" for captchas.
