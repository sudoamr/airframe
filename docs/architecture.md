# Architecture: Airframe, Airside Server, Airside

Three separate things, like Rex's server and app, with the engine as a library
in the spirit of libghostty. Home: https://airside.run; code:
https://github.com/AirsideHQ.

```text
         Airside Server: `airside` (the server and the CLI; runs with Airside)
         ┌──────────────────────────────────────────────────────────┐
         │ Airframe (in-process; the server owns the main loop)     │
         │ profiles and their tabs · proxies · installs · import    │
         │ API: /rpc · /events · /stream/<tab> · server.methods     │
         │ clients: who's connected, what each can do               │
         └──────────────▲───────────────▲───────────────▲───────────┘
                        │ unix socket   │ Tailscale     │
               Airside (people)    airside CLI    agents (skill)
```

## Names

* **Airframe** (`libairframe`): the engine. C++, with a C API in
  `public/airframe.h` (`airframe_*`, `AIRFRAME_*`). On a Mac it is
  `Airframe.framework`, with its helpers (`Airframe Helper (Renderer)` ...).
  GN: `//airside:airframe`.
* **Airside Server** (`Airside Server.app`, executable `airside`): the
  server and the CLI in one binary, like `rex`. `airside server run` loads
  the engine; other commands (`airside ls`, `airside api call` ...) don't.
* **Airside** (`Airside.app`): the Swift app (`~/projects/Airside/app`). For
  people only; it holds no browser state. On a Mac the server ships inside
  it (`Contents/Helpers/Airside Server.airside`), as Rex's does: Airside
  installs it as `<home>/Server/Versions/<version>-<build>/Airside
  Server.app` with `Versions/Current` pointing at it, and
  `~/.local/bin/airside` and the skill use the path through `Current`
  (app/README.md).
* **One Airside on a Mac:** the app and its server are one thing with one
  version and one lifecycle. The menu bar app runs the server (a separate
  process for the engine, started through LaunchServices); Quit Airside
  stops it (its tabs saved), closing windows doesn't. Open at login opens
  Airside, which starts the server; there's no server-only login item. The
  CLI opens Airside (`open -g`) when it finds no server. Updating is
  replacing Airside.app and opening it again: the server restarts with it,
  on the new version, and its tabs come back. Linux runs the server alone
  (systemd).
* The code lives in `//airside` (`src/airside`); env vars are `AIRSIDE_*`,
  bundle ids `run.airside.*`.
* Before Airside the project was called Tewaza. The first `airside` command
  moves its data over (`~/Library/Application Support/Tewaza` to `Airside`,
  `~/.config/tewaza` to `airside`, the caches, the login item, Desktop's
  settings and the agent skill). That code goes once nobody runs a Tewaza
  build.

## The rule for what goes in the lib

Something belongs in libairframe only if a page could tell the difference (does
this tab look like real Chrome?) or an agent needs it to act like a person
(input, reading, what just happened). Naming, grouping, saving, policy,
outside services, and anything a person looks at live outside it.

## libairframe (minimal)

* Keeps: Chromium embedding (content embedder, helpers, Mac NSApplication),
  profiles as folders given an Install, tabs, page-visible parity
  (window.chrome, fonts, voices, Widevine, mocks, permissions mechanics,
  WebAuthn), the person and the driver, prompts held as events with answer
  calls (dialogs, auth, file choosers, permissions, external protocols),
  frame and Skia paint-op capture, injecting the person's input, the proxy
  mechanism (relay, WebRTC over SOCKS).
* In Mac Release builds the renderer links Chromium's Apéritif before
  Airframe. It initializes the sandbox first and lets macOS page in framework
  fixups instead of dirtying them per renderer. The build checks library load
  order. `--disable-features=AperitifHelpers` selects the old dlopen helper.
* The window frame pages see is data (Chrome's by default:
  `tab_window_state.h`, Chromium patch 0008). Nothing goes on screen.
* New: `airframe_profile_fetch`, a request through a profile's network as sites
  see it (for exit lookups in the server).
* Removed: sessions, the profile list (`profiles.json`), ids and names, the
  socket API, stats/thumbnail timers, the show/request flow, all window UI
  (tab window chrome, glow overlay, NSAlert sheets), random install
  generation, exit lookup, browser import, proxy storage.
* Run modes: the server owns the loop (`airframe_main`). Attach (Mac) and tick
  (libghostty-style wakeup + `airframe_app_tick`) can come later for other
  hosts.

## airside (server + CLI), C++ in the same tree

* Uses only `public/airframe.h` (GN include rules enforce it).
* Daemon: `airside server run|start|stop|restart|status|logs|install|uninstall`
  (through Airside on a Mac, systemd on Linux; `cli/`). On a Mac the binary is
  `Airside Server.app/Contents/MacOS/airside` and `server run` dlopens the framework;
  on Linux `server run` execs `airside-engine` beside it (Chromium's malloc
  shim must be in the executable).
* Owns profiles (saved across restarts, or temporary) and their tabs (a
  saved profile's tabs survive restarts: same ids, history, loaded when
  used);
  proxies (credentials in the Keychain on Mac); exit lookup; install
  generation; browser import with import on first use.
* API: `/rpc`, `/events`, `/stream/<tab>`; `airside api list|describe|call`
  from one method registry.
* Client registry (who's connected, what each can do) and routing:
  `tab.show` goes to a client that can show a tab; downloads and external
  links go to the person's machine (like `rex open`).
* Same code on Mac and Linux, headless everywhere.

## Remote: Tailscale, as Rex does it

* Tailscale runs inside `airside` as its own tailnet device (libtailscale),
  e.g. `macbook-airside`.
* Serve over Tailscale: HTTPS at `https://<name>.<tailnet>.ts.net`.
* Limit access to your Tailscale account: check the caller (WhoIs) on every
  connection.
* Tags, custom control server, preferred hostname; pairing by QR code.
* `-S <server>` in the CLI; Desktop has Remote Servers.

## Share links: a tab on the person's phone, through their own relay

An agent hands the person a one-time link to a tab (`airside show --link`),
which opens it, live, on their phone. The person runs a tiny relay on a
public machine (`airside relay`, the same binary, no engine); their Mac's
server keeps a tunnel to it, gets its hostname's certificate from Let's
Encrypt, and serves the link's page and that tab only. The relay routes by
SNI and never sees inside. The project's relay sits behind Cloudflare
(`live.airside.run`, the VPS's address hidden): Cloudflare handles the
links' HTTPS and can see their traffic; the Mac's tunnel comes through it
as a WebSocket. docs/sharing.md.

## Streaming tabs to people: Skia

* The server captures each tab's layer tree and Skia paint ops, and sends only
  what changed, with images and fonts as cached resources.
* `<video>`, canvas and WebGL areas go as video.
* Desktop replays with Skia (WebAssembly Skia served by the server, so
  versions always match); it can scroll and pinch locally.
* The person's input goes back to the server and reaches the page as a real
  person's input.
* Same Mac: Airside shows the tab's own composited output instead
  (AIRFRAME_FRAME_LAYER: the GPU process's CAContext, hosted in a
  CALayerHost), with no web view or Skia; the stream is for phones, share
  links and remote viewers (docs/streaming.md, "Same Mac").

## Airside

* Dashboard, menu bar, onboarding.
* Settings in Rex's layout: Server (status, stop, pair, version, Tailscale),
  Remote Servers, Agents (skill), Proxies.
* Tab viewer with the Dia chrome, glow and cursor around the page (its
  hosted layer on this Mac, the Skia stream from elsewhere).
* Draws prompts from events: dialogs, permissions, `<select>`, context menus,
  file pickers. Bridges clipboard, uploads, downloads, IME.
* Connects to several servers.

## Order

1. Define the engine's C API and the boundary; split the window app from
   the server and its CLI.
2. Move policy out of the lib into the server; daemon commands; client
   registry.
3. Skia streaming spike: one tab, replayed in a test viewer.
4. Desktop's tab viewer on the stream; delete the window code from the lib.
5. Prompts and file pickers drawn in Desktop; clipboard, downloads.
6. Tailscale: embedded device, account check, pairing, Remote Servers.
7. Linux server on the same code.
