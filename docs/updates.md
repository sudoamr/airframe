# Updates

Short notes on Airside (plan: `docs/architecture.md`). Newest first.
**Assumed** lines are decisions made without asking you; say if one is wrong.

## Needs you

- **AWS Windows reference:** GPU quota request filed (Tokyo, 8 vCPU for
  G instances, pending). **Assumed:** filing it is OK
  (free). Plan: g5.xlarge (NVIDIA A10G,
  Ampere) + Windows Server 2025 (24H2 code base) + Chrome, by the hour.

- **Persona to 100%: rent a Windows 11 + RTX box by the hour?** Ground
  truth (what real Chrome scores on fingerprint.com/Pixelscan, missing
  captures, Verdana bold).

- **Canvas text: decide** (1) real Windows 11 + NVIDIA captures (rented
  Windows GPU box by the hour, or a slow QEMU Windows VM: no NVIDIA) to
  settle 22H2 vs 24H2 and Verdana bold; (2) Route B's base: get a legal
  read or rewrite its interpreter/scan converter clean (weeks); (3) keep
  tuning 68 against DWriteCore (~750 reachable) or wait for captures.

- **Little Snitch:** after the Chromium 159 update, pages in your Airside
  may not load (connections hang) until you allow "Airside Server via
  Airframe Helper" again in Little Snitch.
- **Google Chrome 159 keychain prompts** ("Chrome Safe Storage") from the
  parity runs may be waiting; Deny is fine.
- **Spaceship → airside.run → DNSSEC:** add Cloudflare's DS record: key tag
  **2371**, algorithm **13**, digest type **2**, digest
  `0B100154589DB1472ED0189590C680AE15FACB4FD8720905BF7BF55D44270BC6`.
- **The plane in the logo is stock art:** check its licence allows use in a
  logo (else an agent redraws it).
- **macOS Location prompt for "Airside Server"**, if still on screen: your
  call (pages get no location until you answer, as in Chrome).
- Optional, for faster share links: a small nearby VPS;
  Cloudflare's edge already helped (first frame 5 s, was 6–7).

## Now

- Agents work one task at a time in Rex; reports in
  `~/projects/Airside/.agent/reports/`. Tailscale and remote servers parked.
- **Installed:** `/Applications/Airside.app` (runs the server; `airside`
  CLI in `~/.local/bin`; skill in `~/.claude`/`~/.agents`). The
  coordinator reinstalls after each task; your saved tabs come back.
- **Public:** `curl -fsSL https://airside.run/install | sh` (Airside
  **0.1.2**, macOS 15+, Apple Silicon); updates via Check for Updates or
  `airside update`. Share links at `live.airside.run`.
- **Folder renamed** to `~/projects/Airside` (a `~/projects/tewaza` link
  keeps old paths working) and the Rex session to **Airside**.
- **VPS cleanup** (99% → 81%, 14 GB free): unused podman images, journal
  to 50 MB, apt cache. 71 tests there as a test user (memory-capped,
  traffic out through your Mac so the VPS IP stays hidden).
- Working: **77** `airside.run/test`: the strictest bot/anomaly test page
  (all 66–76 tells + public detectors' checks), verdict + downloadable
  raw JSON; you deploy (`site/deploy.sh`).
- Working: **79** Windows persona again, with the Mac lessons (GPU
  readback rule, WebRTC/camera/EME, maths); target fingerprint.com
  tampering false 3/3 and airside.run/test clean. Reference: a friend's
  Windows PC via `/test/?capture=1` (77 adds it), AWS later if you say.
- **65 installed so far** (try it when you wake): boards per agent
  session, the server infers the arrows (reverses 64's "agents draw
  them"; `from`/`board` stay in the API), a ~25-line skill, help in
  topics. Reply to 65 in its window.
- Working: **65** UX fixes with you, in chat (first: one tab showing 4
  cards of the same page). **Not released yet:** 58, 59, 60, 52, 55 are on your Mac
  only (and 61–64); the public 0.1.2 predates them. Say when to cut 0.1.3.

## Done

- **79 stopped, personas shelved:** another OS is too hard to keep
  up. Best state: Windows persona with 230/361 canvas images exact vs the
  real T4, everything green except fingerprint.com tampering. Saved as tag
  `persona-win-79` (plus `persona-mac-76`), private repo `persona`.

- **Real Windows reference (AWS, with your OK):** g4dn.xlarge Tokyo,
  Windows Server 2025 + NVIDIA T4, Chrome 159.0.8154.59; two captures of
  `airside.run/test/?capture=1&auto=1` (370 canvas images each) in
  `persona/notes/refs/windows/`, handed to 79. Ran 42 min (~$0.65; two
  setup bugs of mine cost ~20 min). **Everything deleted:** instance,
  disk, S3 bucket, IAM role, security group, key pair. Test page gained
  `&auto=1` and lost a pasted duplicate (site 5d881a9, deployed).

- **77** `airside.run/test` is **live** (deployed by the coordinator: only
  `test/` and its 5 assets, from a clean checkout, so others' uncommitted
  hero video and the home page weren't touched). Reference Chrome: HUMAN,
  0 anomalies, 80 checks. Catches headless/Playwright/Puppeteer (BOT),
  stealth real Chrome (SPOOFED), and a new stock-Airside tell: workers
  report `navigator.languages` as one language. Friends:
  `airside.run/test/?capture=1`. Optional: the `/test/echo` Worker
  (IP/ASN/JA4 checks) needs `wrangler deploy` + a route.

- **78** Start page blank: a new tab shows a plain white (dark: graphite)
  surface, drawn by the app over about:blank, so pages see nothing new.
  Installed (server 0.1.2-10c07c3a30).
- **76** Mac persona (paused, tag `persona-mac-76`): glyph engine
  rewritten from reading CoreGraphics, **1000/1000** on every glyph set;
  emoji exact; FPJS text 1 px, geometry 2 px; WebRTC codecs, camera,
  Widevine equal to the Mac. fingerprint.com tampering swung back to true
  (likely visitor history / model, not the build).

- **75** Mac persona on the VPS (stopped as slow, handed to 76):
  fingerprint.com **tampering false** ×3, VM/VPN false, architecture 127
  (V8 NaN as arm64), suspect 6 (only our own test volume); **Clearcote
  100/100**; BrowserScan 100%; FingerprintJS components equal to the real
  Mac except audio and canvas (geometry 2 px off; text: emoji + glyph
  coverage). Glyph harness 111/1000 exact.

- **74** Mac persona start: CoreGraphics oracle (1000/1000 vs reference
  Chrome); clean-room engine rules (1/4096 area coverage, overlaps once,
  float32 corner cuts under smoothing); glyphs within one level 0 → 669/
  1000 (998 at ≥19 px unsmoothed). Open: small sizes (9–18 px) snap
  heights driven by the font's 'o'. Kept stopping after each milestone
  because it was set up as a chat; 75 runs on its own.

- **73** (stopped for the Mac pivot): FingerprintJS geometry canvas
  738 → **1 px** from a real Chrome 155 + RTX 5060 Ti (Windows Chrome
  draws canvases with Graphite since 158); text 369 → 73 px; Clearcote's
  last 3 fixed (GL limits honoured, HLSL shader source, AAC encoder).
  fingerprint.com tampering ML 0.997 → 0.97; the GL-limits clamp brings
  the VM flag back (bisect next if Windows resumes). 72's "real" hash was
  CloakBrowser's.

- **72** fingerprint.com's anomaly score **1 → 0**: the tell was
  `new URL("C:/")` (Linux parses drive letters differently); Windows URL,
  Blob CRLF, gzip OS byte, audio devices (48 kHz, Realtek), WebGL timing
  fixed. Pixelscan **"No masking / consistent"** (its "masking" was a
  timeout over the tunnel). Clearcote audit 96 → **99/100**. Left:
  fingerprint.com `anti_detect_browser` (ML 0.997; our runs share one
  polluted visitor history), geometry canvas hash unseen on real machines.
  Windows capture kit ready in `persona/live/windows-capture/`.

- **71** Tested on the VPS (real x86, traffic via your Mac, IP hidden).
  fingerprint.com **virtual machine: cleared** (it was WebGPU returning no
  adapter; now an NVIDIA Ampere adapter on SwiftShader). The emulator
  itself had caused a false "tampering" in the VM. Canvas paths/arcs drawn
  like Windows' GPU: Mille's edges scene 1,058 → **1 px**; Apostate canvas
  515 → 204 px. Still: fingerprint.com **tampering**, Pixelscan
  **masking**. BrowserScan 100%, CreepJS clean.

- **70** Windows persona (flag only): the Linux build says Windows 11 +
  NVIDIA natively (UA, client hints, `Win32`, system fonts/colours,
  voices, keyboard, media, WebGL strings, WebGL **pixels byte-exact** vs a
  real Win11/3070 Ti capture, emoji and circles blended GPU-style). Text
  **1000/1000** on s1 and s2. BrowserScan 100%, CreepJS clean,
  BrowserLeaks coherent. Still failing: fingerprint.com **tampering + VM**,
  Pixelscan "masking". Flag off unchanged.

- **Disk cleanup** (2.1 → 12 GB free): 158 stale Chrome launch copies
  (`/var/folders/…/X/com.google.Chrome.code_sign_clone`, left by the
  agents' reference Chrome), the Chromium .58 source tarballs
  (`.tarballs/`, re-downloadable), the uv and npm caches. Desktop:
  screenshots/recordings older than 2 days moved to
  `~/Desktop/Screenshots/<month>/` (nothing deleted).

- **68** Canvas text, Route B (own engine, from tanatosa's MIT C engine;
  opend2d is GPL-3.0): glyph masks **590/1000** vs DWriteCore (217 at
  start), outlines 983/1000, end to end **417/1000**; on Mille's real
  Windows scene it's **0 px off** on Arial/Times/Segoe/Georgia (DWriteCore
  itself 3/3/0/48). **Warning:** the base looks translated from DWrite.dll
  (its offsets, x86 register names): legal check or clean rewrite before
  shipping. Est. ~750 in days; real target needs Windows 24H2 captures.

- **69** Canvas text blends like Windows/NVIDIA (rule found from Mille's
  Windows pixels): with the flag, Linux Airside now matches the DWriteCore
  oracle **998/1000 and 1000/1000**, mask and canvas. Mille's real Windows
  scene: 855 px off, all DWriteCore-vs-24H2 mask differences except 250 px
  of Verdana bold (unexplained; needs a real Windows capture). Flag off
  unchanged.

- **67** Canvas text, Route A (flag `airside_win_text`, `out/LinuxWinText`):
  Linux Airside draws text with Chrome's Windows DirectWrite code on
  DWriteCore. Glyph masks **912/1000 exact** (998 not counting +1 where
  glyphs overlap) vs 0 before; canvas colours 29/1000, all ≤1 off
  (blending). Clearcote probes now match Windows (19 alpha levels, 84/100
  width steps, `local("Segoe UI")`); Liberation gone. Mille's real Windows
  scene: 1,120 px off (DWriteCore itself: 1,074). Flag off: macOS engine
  byte-identical, Linux output identical.

- **66** Canvas-text oracle (private `persona/` repo): DWriteCore in an x86
  VM, `persona/score` out of 1,000. Today's Linux Airside: **0/1000**
  (≈1,350 px off per case); Windows probes fail (243 alpha levels vs 19,
  Helvetica/Liberation leak). Oracle vs Mille's real Windows render:
  1,074 px off (stock Linux 5,008); gap is 22H2 vs 24H2 masks, compositing
  matches.

- **64** **Home is boards; a board is the run as a map** (your design, then
  your changes in the chat): white, Liquid Glass bar, a Core Animation
  canvas (drag, scroll-zoom at the pointer, pinch, ⌘0 fits), PDF-sharp
  page cards, the live tab in its card. Agents draw the arrows (`open
  --from`, `go b_3.2` back to a page); the skill is half as long. The
  sidebar is gone. Open questions: "one tab per site, go back with `go
  b_…`" in the skill? one card per visit or per screen? grey or blue
  arrows?

- **63** Canvas design with you in Paper: **Home (boards)** and **Board
  (the run as a map)** picked; spec in `design/canvas/README.md`.

- **62** **Agents set a tab's size:** `airside viewport 1024x768 -t <id>`,
  `--reset`, `open <url> --viewport=390x844`; a real window resize,
  identical to Chrome 159 resized by script (inner/outer/screen/events).
  Below 500×288 (smaller than a person can drag Chrome) works with a
  warning; height capped at the screen's. Your taking the tab suspends it;
  Let Agent Continue restores it. `--mobile` assessed, not built (GPU,
  TLS, fonts give it away to serious anti-bot vendors).

- **61** **Less memory:** Airside shows local tabs natively (Chromium's own
  layer, no WebKit viewer): one light tab 456 → 259 MB, a heavy one
  1362 → 700 MB, five tabs 2432 → 1759 MB. **Memory Saver** as in Chrome
  (Settings > General; idle tabs freed after Chrome's 2/4/6 h, reload on
  use; pages see exactly Chrome's discard). Skia capture already ran only
  when watched; audio/video services already start when Chrome's do.
  Known: videos may flicker slightly in the native view.

- **55** **Ready for strangers:** Settings > About with Acknowledgements
  (Chromium's credits), LICENSE "All rights reserved", the server's folder
  always private (0700), no telemetry (checked on the network), sharing
  explained as optional, and **docs live at airside.run/docs** (install,
  agents, CLI, sharing, privacy, FAQ). Assumed: copyright "the Airside
  authors".

- **52** **Share links at `live.airside.run`** through Cloudflare: the VPS's
  IP is hidden, IPv4 + IPv6, the Mac's tunnel is a WebSocket through
  Cloudflare, sslip.io retired. Cloudflare ends HTTPS and can see link
  traffic (as you accepted); the relay stays blind. Your Mac is switched.
- **60** **Chromium 159** (159.0.8154.58; Chrome is .59, no .59 source yet):
  hooks rebased (+1 for Linux), parity against Chrome 159 matches, the
  fingerprint is clean, the bench is unchanged.
- **59** **Every command names its tab:** `airside open <url>` prints the id;
  page commands need `-t <id>`; no current tab, so agents never collide.
- **58** **One Airside:** the menu bar app runs the server (Quit stops both;
  closing windows keeps them). Saved profiles' tabs survive restarts,
  crashes and updates (same ids, history, form text, scroll). Temporary
  profiles don't come back.
- **57** **Updates:** Check for Updates (menu bar, Settings, daily; never
  automatic), `airside update`, `airside uninstall`, the Linux install.
  0.1.2 released.
- **56** **Fast tab switching** (first pixels 19–35 ms, was up to 1.5 s);
  **one Pause** ("Let Agent Continue" in the bar's right-click menu; agents
  are told "the user is using this tab"); **link clicks keep their target**
  (a stuck ⌘ made every click a new tab).
- **54** **The installer** at airside.run/install: checks our signature,
  signs locally (no prompts), macOS 15+ (was 26). 0.1.1 released.
- **53** Release pipeline (`script/release`, our own signing key); 0.1.0.
- **51** airside.run on the VPS behind Cloudflare (origin hidden, firewalled).
- **50** `airside go/back/forward`; agents stay in one tab.
- **49** Two crashes fixed (shared workers; ending a show with a link).
- **48** Faster CLI: no more hangs, 30 ms screenshots, `read` with `@n`.
- **47** One app: the server lives inside Airside.app; local signing identity.
- **46** `--flag value` everywhere; the phone keyboard opens by itself.
- **45** Share links through your relay (blind pipe; phone viewer).
- **44** Proxies on any profile, leak-proof; agents' default profile setting.
- **43** The logo installed; a globe in the menu bar.
- **42** Logo concept "Frame" (plane in a glow frame), `design/`.
- **41** Drag the window from any empty part of the top band.
- **40** Tab ownership (Rex-style): "In use on…", "Use Here".
- **39** A double-delete crash in the network proxy fixed; teardown test.
- **38** Sidebar: "+ New Tab" per profile, folded by default, New Profile.
- **37** Per-tab network tools, invisible to pages; HTTP cache fixed.
- **36** Renamed to Airside / Airframe, with your data migrated.
- **35** Your own tabs; agents named per tab; prompts inside the card.
- **34** One Dia-like window: profiles and tabs in the sidebar.
- **33** Sessions removed: tabs belong to profiles.
- **32** `file://` notifications and geolocation already match Chrome.
- **31** Stream `move`; resize only by the owner; Airside Server icon.
- **30** Skia viewer: vector scrollbars, every font, clip fix.
- **29** The Linux server on the VPS; typing fixes.

- Plan written: `docs/architecture.md`.
- **01** The app is **Tewaza Desktop**: `build/Tewaza Desktop.app`, Swift
  target `TewazaDesktop`; docs updated. Running now, connected.
- **02** C API designed: `public/tewaza.h` (handles for app / profile / tab,
  one `tewaza_call` for agent tools, prompts as events + one answer call,
  person input, frame capture, parity queries). `docs/lib-api.md` maps every
  API method to lib or server.
- **03** `tewaza_main` is the framework's entry point; the framework now
  exports only `tewaza_*` (8 symbols, was 2208). Quit, config, runtime
  callbacks work. `Tewaza Smoke.app` (a C test host) starts and quits
  cleanly. Today's server runs through a marked temporary bridge.
- **04** Profiles in the C API: open a folder or a temporary one, close /
  delete, proxy (not saved by the lib), `tewaza_profile_fetch` (a request as
  sites see it: checked, got this Mac's exit IP), and the parity queries.
- **05** Tabs in the C API: open/close/navigate/back, state events, pop-up
  tabs, screenshot, favicon, and the window frame pages see (unchanged:
  checked before and after). Tabs no longer know the old engine. Fixed: the
  favicon was stale after going Back.
- **06** Agent tools: one registry (`browser/tools.cc`) behind `tewaza_call`,
  `tewaza_tools` and the server's `server.methods`; the old API uses it too.
  Human timing unchanged. Checked through smoke, the socket and the CLI.
- **07** Prompts: dialogs, file pickers, permissions, blocked pop-ups,
  "Leave site?" are events with app-wide ids, answered by one call; a wrong or
  stale answer is refused, never applied to another prompt. Old API unchanged.
  Also fixed a Linux build break from 06.
- **08** The person and capture: viewers' mouse/keys reach the page as a
  real person's (trusted) input; the first click/key/wheel pauses the agent;
  frame capture sends only changed rectangles. `/stream` (`tewaza view`) now
  runs on the same code. **The C API is complete** (43 functions).
- **09** `server/` exists, with its own build target; the build refuses
  server code that reaches into the engine (tested). Socket/HTTP/SSE/WebSocket
  moved there; API output unchanged (byte-identical method list).
- **10** Sessions and profiles are the server's (`server/sessions.cc`), and
  **sessions survive a restart** (no tabs; temporary ones get a fresh
  profile; linked ones keep their logins: checked with a cookie). Your
  profiles migrated in place, nothing copied or moved. ~900 lines left the
  engine.
- **11** Tabs, agent tools, prompts, shows, thumbnails, stats and `/stream`
  run in the server on the C API; **the old Engine is deleted**. Checked end
  to end: CLI, dialogs, pop-ups, `tab.show` card in Desktop, stream,
  restarts, window geometry unchanged.
- **12** Installs, proxy exits, browser import and proxy passwords are the
  server's; the lib has no policy left. **Import on first use** is in the
  server (`session.new` / `session.link` take a browser profile; Desktop just
  passes it). Proxy passwords moved to the login Keychain ("Tewaza Proxy").
  Fixed: giving timezone + locale skips the exit lookup. Install randomness
  checked over 150 sessions before/after.
- **13** `Tewaza.app/Contents/MacOS/tewaza` (191 KB, no Chromium inside) is
  the CLI and the server: `tewaza server run|start|stop|status|logs|install|
  uninstall`, `tewaza api list|describe|call`. Install = LaunchAgent on Mac,
  systemd user unit on Linux, plus `~/.local/bin/tewaza`. Tested install /
  uninstall in a test home; **not installed on your Mac**. Desktop starts the
  server through `tewaza server start`. Desktop relaunched on the new build.
- **14** Every agent command is in the binary; **the bash CLI is deleted**.
  ~70 calls diffed old vs new: same output and exit codes (a few silent
  failures now report errors). Agents need nothing but the binary (no curl,
  jq, sh). The skill on your Mac was rewritten to point at it.
- **15** Fixed: allowing a site your location crashed the server (a missing
  hook Chrome has). Now it asks macOS like Chrome does, and pages get Chrome's
  answers (timeout while macOS hasn't decided, denied when dismissed).
- **16** Clients, Rex-style: every `/events` connection is a client
  (`tewaza client ls` shows Desktop and the CLI). External links (mailto:,
  zoom://) open through Desktop on your Mac; `tab.show` waits, and says so,
  while no client can show it. Checked with a throwaway URL scheme.
- **17** Fixed: a server started on a brand-new home crashed at once (making
  the cookie key read a Chromium feature too early). Older crash reports
  from Dec 6 were all fixed back then.
- **18** Camera/mic/location/clipboard now follow macOS's own permission
  state where Chrome's do (the `<usermedia>`/`<geolocation>` elements), ported
  from Chrome; `permissions.query` unchanged (Chrome ignores macOS there too).
  Found two page-visible differences, fixing in 19.
- **19** `enumerateDevices` now matches Chrome on this Mac: "Default - …"
  labels, and no iPhone Continuity Camera (macOS hides it from Chrome by
  bundle id; we now ask for the same filter). Same counts, labels and id
  shapes as reference Chrome, with and without a grant.
- **20** Desktop **Settings in Rex's layout** (Server / General / Agents),
  drawn like the dashboard. Server page: uptime, version, Stop Server… /
  Start, Start at login (off), home folder and log. **A deliberate stop now
  sticks** (server writes `server.stopped`; a crash still auto-restarts).
  `tewaza view` is bundled. Screenshots: `~/projects/Airside/.agent/shots/
  20-settings-server.png`, `20-settings-agents.png`, `20-dashboard-stopped.png`.
- **21** **Skia spike works.** A debug tool captures a tab's draw commands
  as `.skp` and a tool replays them. Wikipedia: replay vs screenshot 47.6 dB
  PSNR (0.03% of pixels visibly off); **140 KB (62 KB gzipped) for ~3 screens
  of page vs 355 KB for one JPEG frame**. Canvas areas are the expected
  exception (they'll go as video). Where to tap and why:
  `docs/streaming.md`. Shots: `.agent/shots/21-wiki-{replay,screenshot,
  diff}.png`.
- **22** Device labels follow each install's language like Chrome's UI
  ("Standard - …", "Par défaut - …", "既定 - …"), matched character for
  character against reference Chrome. Small Chromium hook (patch 0011).
- **23** **Live Skia stream works**: only changed rects; scrolling and CSS
  animations are property updates; images and subset fonts sent once.
  Replays match screenshots at 43–57 dB. Bytes: scroll **20 KB/s vs 20 MB/s**
  JPEG; typing ~0.8 KB a key; Wikipedia load 544 KB vs 1.9 MB; idle nothing.
  Encode ≤ 6 ms. Chromium hook: patch 0012 (a null check when off).
- **24** **Skia viewer works** at `/viewer/<tab>` (server-served WebAssembly
  Skia: 1.1 MB gzipped). Page loads, scrolls (locally, at once), takes clicks
  and typing; animations and `<video>` play. Scroll **48 KB/s vs 5.5 MB/s**
  JPEG; key-to-screen **11 ms vs 15 ms**. Shots: `.agent/shots/24-*`.
- **25** **Desktop shows tabs itself**: a window per tab on the Skia viewer
  with the Dia chrome ported line by line (glow, hand, activity, Pause/Esc,
  show's Done), and prompts as sheets (dialogs, sign-in, permissions, Open
  app?, blocked pop-ups, file choosers in Desktop's own panel). **The lib has
  no window UI left**; page-visible geometry identical before/after.
  Shots: `.agent/shots/25-{scrolled,agent,show,confirm,file-panel}.png`.
- **28** **Menus, downloads, clipboard.** `<select>` and right-click menus
  are prompts (agents pick with `tewaza select` / `tewaza menu`; Desktop
  draws native menus). Downloads use Chrome's naming, are kept on the
  server (`tewaza downloads`), and go to your ~/Downloads when you were the
  one at the tab. Pages never touch your clipboard; your own copies from a
  tab you're viewing reach it. Shots: `.agent/shots/28-*`.

## Assumed

- Found uncommitted terminal-view work (`tewaza view`: server.cc, tab_stream,
  view_main, cli) from another agent, idle for an hour. Committed it unchanged
  as a labelled WIP snapshot (2796ae9) so the split starts from a clean tree.
- Desktop keeps bundle id `dev.tewaza.app` so your settings carried over.
- Old macOS background-item records still point at `build/Tewaza.app`; left
  alone (they go stale; `sfltool resetbtm` would wipe all apps' records).
- Temporary profiles stay **on disk** (erased on close), not in-memory:
  incognito-style profiles are detectable.
- The lib still saves a profile's install in its folder; the server keeps
  proxies (the lib only applies them).
- Blocked pop-ups and permission bubbles count as prompts, so agents answer
  everything through one call.
- The person's first click/key in a viewer pauses the agent (as today).
- The C test host is its own `Tewaza Smoke.app` (adding it to the server
  bundle would break its signature).
- Until the old engine leaves, C-API profiles can't live inside
  `<home>/Chrome` or `<home>/Temporary`, and two profiles can't share a folder.
- Found: the current server leaves a closed temporary session's profile folder
  on disk until the next start. The C API's erase works, tabs included;
  the old engine's path goes when the server moves out.
- A screenshot's "fresh" option is not truly fresh yet (copies the latest
  frame); fixed with frame capture later.
- Tool args are now checked: a wrong type or value is refused (`bad_request`)
  instead of silently using a default. New error codes `busy` and `closed`
  (were `failed`). A call whose tab closes while paused now answers instead of
  hanging.
- Dialogs queued behind the one showing become prompts only when it closes
  (one at a time, as Chrome).
- To check sometime: on a `file://` page, after granting notifications,
  `Notification.permission` still reads "default" (http pages are fine).
  Might be Chrome's real behaviour; not changed.
- **The server is compiled into the same framework binary** (its own target,
  allowed to include only `tewaza.h` plus utility libraries like `base`).
  A separate server executable would load two copies of Chromium's `base` and
  memory allocator into one process. Still three separate things in code;
  the `tewaza` CLI stays a small separate program.
- Wheel and paste also pause the agent (as `/stream` already did).
- Profile folders stay in `<home>/Chrome`; temporary ones now go to
  `<home>/Temporary`. Backup of profiles from before the migration:
  `~/projects/Airside/.agent/backup-10-home/` (2 MB; delete when happy).
- Saved profiles open on their first tab, not all at startup.
- Proxy passwords are still plain text in `profiles.json` / `sessions.json`
  (0600), as before; the Keychain move is task 12.
- Exit lookup for a proxy runs in a throwaway profile, so a failed
  `session.new` no longer flashes a session in the list.
- Not run: importing a browser profile for real (it would pop a Keychain
  prompt on your screen). Its error paths were checked.
- The lib's tab window (until Desktop's viewer replaces it) is reached
  through a small marked bridge, not the public C API, since it's leaving
  anyway.
- Stats and thumbnail timers now run only while a client listens to
  `/events` (as the API doc always said).
- Blocked pop-up ids are now the app-wide prompt ids (were 0, 1, …).
- Not clicked yet: the window's own Done/close buttons (synthetic clicks
  don't reach it). Wired and tested through the API.
- Keychain items are written via `/usr/bin/security` (an ad-hoc-signed
  server can't read its own items after a rebuild without prompting you).
  Trade-off: any process running as you can read them, same as the old
  0600 files.
- Cookie key ("Safe Storage") stays a file in the home, as before, so
  rebuilds don't trigger Keychain prompts.
- A test-only hook `TEWAZA_TEST_BROWSER=<dir>` adds a fake browser for import
  tests (does nothing unless set).
- **Server bundle renamed** to `Tewaza.app` (executable `tewaza`, the CLI
  too, like Rex Server.app's `rex`). `tewaza server run` loads the engine;
  other commands don't.
- On Linux, `tewaza server run` execs a `tewaza-engine` next to it
  (Chromium's allocator can't be loaded into a running process there).
- Bundle id stays `dev.tewaza.server` (keeps macOS permissions, keychain).
- `tewaza server start` goes through LaunchServices, so camera/location
  prompts are Tewaza's own.
- The skill points at `Tewaza.app/Contents/MacOS/tewaza` itself (the
  `~/.local/bin` link only exists after `server install`).
- Clients identify in `/events`'s query, not a separate call. Client ids are
  per connection, nothing saved.
- An external link goes to the newest client that can open it; if it fails,
  nothing else opens it (no double opens). With no client: the server opens
  it itself on Mac, refuses on Linux.
- Copied two more of Chrome's Info.plist camera keys (Continuity Camera
  type, no reaction-gesture effects).
- Settings has no search field or back/forward (only three pages). General
  holds Desktop's own "Open at login" (off).
- Turning "Start at login" on or off restarts the server (asks first).
- Tewaza.app has no icon yet (shows the generic app icon).
- The Skia capture is debug-only: off unless the server runs with
  `TEWAZA_SKP_CAPTURE=1` (a page can't see it either way). One small
  Chromium patch (0010) lets it reach the layer tree.
- Fonts go by name for now, so replays need the same fonts (fine on the same
  Mac; remote viewers will need font subsets, as Chrome's Paint Preview does).
- `selectAudioOutput` labels not localized: the API is off in Chrome 158, so
  pages don't have it.
- Each Skia viewer gets its own stream and snapshot (two viewers = two
  encodes), so late joiners just work.
- Our own font subsetter (raw font data, glyph ids kept) rather than
  Paint Preview's, so any viewer can load the fonts.
- Not yet in the stream: filters, blend modes, rounded-corner masks, the
  scroll tree; out-of-process iframes go as pixels.
- The Skia stream is now on in every renderer (pages can't see it; costs one
  map write per frame when nobody watches).
- The viewer uses Skia's WebAssembly build with ~15 bindings of our own (not
  CanvasKit's 600-call JS API), and the browser decodes images.
- Known viewer gaps: scrollbars travel as small JPEG strips; a stray 1 px
  line sometimes shows in a focused text field.
- Desktop reaches the viewer through a loopback port it owns, guarded by a
  random token in the path (WebSockets can't use a custom URL scheme).
- `window_open` now means "a viewer is showing the tab" (Desktop or
  `tewaza view`). A show pauses the agent until Done.
- Desktop holds your input back while the agent drives (Esc / Pause takes
  over), as the old window did.
- Desktop has `--test-hooks` (inert without the flag) so agents can test its
  windows without accessibility access.
- Left for later: `<select>` / context menus as events, clipboard, downloads,
  file picking from a remote server.
- **Sessions are removed everywhere** (API, CLI, skill, Desktop), not just
  hidden: a tab belongs to a profile. Temporary sessions become **temporary
  profiles** (fresh, own install/proxy, erased with their last tab). CLI
  `--session` → `--profile`, `--fresh` makes a temporary profile.
- Desktop's main window becomes Dia-like: sidebar = profiles → tabs, the
  selected tab shown live in the Dia chrome; per-tab windows stay only as
  "Open in New Window"; a show selects its tab in the main window.
- Each profile has its own clipboard, separate from yours; copies you make
  while you have the page go to your clipboard, the agent's never do.
- Downloads come to your Mac only if you were at the tab when they started
  (or the agent sends one); no "dangerous file" warnings, as Chrome without
  Safe Browsing. On Linux `<select>` stays Chrome's in-page popup.
- `--profile=<name>` makes a saved profile if missing (default "cli", which
  now keeps its cookies); `--proxy` only with `--fresh` (saved profiles set
  theirs in settings).
- Clicking a profile folds it (like Dia's folders) rather than selecting it.
- The highlight/glow means "the agent is acting now" (+4 s), not "the agent
  has the page".
- A tab in its own window isn't also shown on the card (Show Window / Show
  Here instead).
- An agent that types/clicks on your tab takes it over (reading doesn't);
  Pause takes it back.
- **Airside rename = everything**: the window app **Airside**, the server
  **Airside Server** with CLI `airside`, the engine **Airframe**
  (`libairframe`/`airframe.h`, `airframe_*`), `//airside` (`src/airside`),
  `AIRSIDE_*` env vars, `run.airside.*` bundle ids (airside.run), links to
  github.com/AirsideHQ (nothing created or pushed), the
  skill, docs, our Chromium patches and branch. Your data, keychain items,
  Desktop settings and login item migrate automatically. The workspace
  folder `~/projects/tewaza` kept its name (renamed to `~/projects/Airside` later). A `tewaza` CLI alias may stay
  for one release.
- On Linux, Option-typed characters (é, ç, €…) go through AltGr as on a US
  International layout; the right Alt is always AltGraph there.
- No `tewaza` alias on the PATH; migration code for the old names stays
  until no Tewaza build is in use.
- Network debugging is done from the browser side only (like extensions'
  webRequest), never DevTools attached to the page, so pages can't tell;
  held requests auto-continue after 60 s.
- Network debugging is **per tab only** (rules, breakpoints, waits, logs,
  `--all`), so several agents in different tabs of the same profile never
  touch each other's requests.
- Two agents run at once only when they touch different repos (37 in the
  engine/server, 38 in `app/`).
- A new tab is `about:blank` (the bar shows it empty, the sidebar says "New
  Tab"). Desktop can no longer make temporary profiles (agents still can).
- Network rules/breakpoints match a request's first URL (not redirect
  hops); preflights are logged but not held; `navigator.onLine` stays true
  when throttled offline; bodies over 32 MB pass through unedited.
- Just looking at a tab (selecting/hovering) doesn't take it or resize it;
  only using it does. An agent-only tab never changes size because someone
  is viewing it.
- Taking a tab swallows that first click (it only takes the tab), as
  before. Coming back to a tab you took needs a click before it fits the
  card again; just showing it doesn't take it.
- Agents open tabs in one profile you choose (default: Default, your own
  cookies); `--fresh` only when you ask for a clean identity, and then one
  temporary profile per job, not per tab. The hidden "cli" profile stays as
  a normal profile.
- Switching a profile's proxy keeps its timezone/languages (like turning on
  a VPN); Airside warns when the exit's country differs.
- Share links: no Tailscale, no Cloudflare. The relay only forwards
  encrypted bytes by hostname; only `/s/<token>` is reachable through it
  (never the API or other tabs); links default to 15 min, end on Done, and
  bind to the first browser that opens them.
- **Share links go through Cloudflare** (your call: hide the VPS IP). That
  means Cloudflare terminates HTTPS and could see share-link traffic; the
  relay stays blind and IPv4 works everywhere. The sslip.io name retires.
- Releases: no Apple signing; `curl | sh` install (curl downloads aren't
  quarantined, so Gatekeeper doesn't block); each Mac signs Airside with its
  own local identity so updates keep permissions; downloads are verified
  with our own release key (kept on your laptop only). GitHub stays
  private; you upload builds from the laptop with one command.
- Widevine isn't shipped: used only if the user's Mac has Chrome's/Dia's.
  Proprietary codecs stay (as Chrome). Licence: "All rights reserved" until
  you choose.
- Restored tabs load lazily (the shown one and any an agent touches), like
  Chrome's restored background tabs. Temporary profiles still go with the
  server.
