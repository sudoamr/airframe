> **Updates since this plan was written (Dec 2026):**
> * The project is named **tewaza**. In this document, `hand` / `libhand` / `hand_*` mean `tewaza`.
> * **No Helium code.** The base is plain Chromium 158.0.8127.88 (lite source layers), not the Helium tree. D4's "start on the Helium tree" and every
>   "have" in the capability map now mean *designed before, re-implemented here from scratch*.
>   The Helium fork is only a map of which Chromium internals matter.
> * The repo is `//tewaza` inside `src/`, with hook patches in `patches/chromium` (D5, as built).
> * Product docs (server, app, CLI): `product.md`.

# Building the lib

> **Decision (Dec 5, supersedes D1/D3 below): no Chrome browser layer.** tewaza is an
> embeddable library on Chromium's `content` layer (Blink, V8, net, media, compositing).
> No `//chrome`: no tab strip, browser windows,
> omnibox, settings, sync or extensions UI. Our own app (menu bar + dashboard, see
> `product.md`) is the only UI and drives the library. `//tewaza` implements the content
> embedder (`ContentMainDelegate`, `ContentBrowserClient`, `ContentRendererClient`,
> `BrowserMainParts`, `WebContentsDelegate`, a Mac `NSApplication`, packaging) plus the agent
> engine and the C API. First milestone target: `content_shell` (Chromium's own minimal
> embedder) builds and runs. Cost of dropping `//chrome`: everything a page sees from Chrome's
> layer must be provided by us where we want it (`window.chrome`, PDF viewer, permission
> prompts and defaults, client-hint brands, Widevine registration, ...). The parity harness
> (`parity/`) measures that list against Google Chrome.


The build plan for `libhand` (working name; see `docs/hand.md` for the
product around it: Hand Server, Tewaza Desktop, CLI).

## North star

**Anything a person can do in Chrome on a Mac, an agent can do: the same
way, with the same result for the page, without a person watching.**

Headless here means *no window on screen*, not Chromium's `--headless`.
Tabs are real Chrome tabs with real views and real input paths, rendering
with no window.

### Principles

1. **Real, not faked.** Real hardware, real Chrome code paths, real
   values. Don't spoof what the Mac really is. Remove only the tells our
   build introduces (Chromium brand, missing Widevine, …).
2. **Inside the engine.** No CDP, no DevTools session, no extension, nothing
   in the page's JS world. Reading happens in isolated worlds. Observing
   (network, console, downloads) happens browser-side.
3. **Nothing goes to the screen.** Every native surface a person would see
   (menus, pickers, dialogs, prompts, panels) is held and handed to the agent
   to read and answer, the way `<select>` menus are today.
4. **Every input is human.** Timing and motion come from the simulated
   person, always. No instant mode on the agent path.
5. **Every action reports what happened**: navigation, new tab, dialog,
   download, focus change, what changed on the page. Then the agent never
   reasons from a stale page and doesn't need a babysitter.
6. **Declare once.** Each tool is declared once in a registry, which drives
   the C API, the socket RPC, the CLI and its help.

Boundary: the lib ships no captcha-solving module (no image solvers, no
solving services). A human check raises a `human_check` event the host
can route to the user, e.g. as a notification. That's the only place a
person is in the loop.

## Decisions

### D1. The lib is Chrome's own framework

Mac Chrome is a thin executable that `dlopen`s
`<Name> Framework.framework` and calls `ChromeMain`
(`chrome/app/chrome_exe_main_mac.cc`). The helper apps load the same
framework. So:

* `Hand.framework` = the Chrome framework renamed, with `//hand` linked in
  and an exported C API (`hand_main`, `hand_*`).
* A host is a tiny executable that calls `hand_main(argc, argv, &config)`
  instead of `ChromeMain`, plus the helper apps in its bundle (built by the
  same GN targets that build Chrome's).
* No reimplementation of Chrome's layer. `ChromeBrowserMainParts`,
  `ChromeContentBrowserClient` and `ChromeContentRendererClient` run as in
  Chrome, so the page-visible surface is Chrome's.

### D2. Windowless, not `--headless`

`BrowserCompositorMac::UpdateState()` gives a render widget that is shown
but has no parent `ui::Layer` its **own compositor** (state
`HasOwnCompositor`, "used by content shell, popup windows (time/date picker),
and when tab capturing a backgrounded tab"). So a `WebContents` marked
shown, with no window, renders for real. Add Helium's existing
`PlaceDetachedView` (virtual window geometry), and pages see a normal
window. Chromium's headless mode is a separate stack with its own history
of tells. Don't use it.

### D3. Tabs without browser windows

* Boot with `--no-startup-window`. No first run, no session restore, no
  `Browser`.
* `ProfileManager` loads profiles as usual.
* A tab is `content::WebContents::Create(profile)` +
  `TabHelpers::AttachTabHelpers()` (PDF, autofill, passwords, permissions,
  extension content scripts, uBlock) + a lib `HandWebContentsDelegate`.
* Fallback if too much breaks (mainly extension `chrome.tabs`): a hidden
  `Browser` per session with a stub `BrowserWindow`. Decide in Phase 0/2.

### D4. Base: start on the Helium tree, target Chromium stable

* **Start** on the existing checkout (Chromium 158.0.8127.88, built in
  `upstream/build/src/out/Default`). There's no new 100 GB checkout and
  no first 4-hour build before the spike.
* **Target** Chromium stable plus a small patch set. Helium is a daily
  browser with ~430 patches (UI, sync, search, and **noise**:
  `noise/canvas`, `noise/audio`, `noise/hardware-concurrency`). Noise is
  what fingerprint "lie detectors" look for, and on a real Mac the real
  values are the best camouflage. Fewer patches also means cheaper rebases.
* Keep from Helium/ungoogled: `spoof-chrome-ua-brand.patch` (report as
  Google Chrome), `enable_widevine=true`, proprietary codecs, and the
  no-phone-home subset. Switch the base in Phase 6, once the parity gate
  exists to prove it.
* The Helium fork stays your daily browser and consumes `hand_core` /
  `hand_engine` through its patch.

### D5. Repo: an overlay, not one big patch

New repo `~/projects/hand/`, laid out like chromeaf:

```text
core/            hand_core: plain C++20, CMake, unit tests, replay tests
src/hand/        Chromium-side sources, copied into <chromium>/hand
  engine/        HandApp, sessions, tabs, delegate, TabHost, TabDriver
  surfaces/      menus, pickers, dialogs, prompts, panels (held, not shown)
  observe/       network, console, downloads, settle, action outcomes
  api/           registry, C ABI, socket server
  public/        hand.h (the C API), exported from the framework
patches/         only hook lines into upstream files, quilt series
hosts/server/    the minimal host executable (Hand Server's engine)
gym/             local test site: every widget and trap, for e2e tests
scripts/         overlay, build, package, parity, mem-bench
```

Today's `helium-agent.patch` (320 KB) splits into the overlay plus a few
small hook patches. Rebases then only touch the hooks.

### D6. One registry, JSON at the boundary

```cpp
HAND_TOOL("tab.click")
  .Doc("Move the hand to the target and click it.")
  .Arg("target", Target).Arg("button", Enum{"left","right","middle"}, "left")
  .Arg("count", Int, 1).Arg("hold_ms", Int, std::nullopt)
  .Result(Outcome)
  .Handler(&TabDriver::Click);
```

* The C API is `hand_call(app, "tab.click", json_args, callback)`, plus
  typed helpers for the hot paths (tab views, frames) later. JSON keeps the
  ABI stable while tools churn.
* The socket serves `/rpc` from the same registry. `server.methods` is the
  registry dumped, so the CLI and `hand api describe` never lag.
* Threads: everything runs on the browser UI thread. `hand_main` owns the
  main thread. C calls from any thread are posted there, and callbacks
  come back on the UI thread or a host-given queue.

## Capability map

"Have" means it already works in the Helium fork and moves into the lib.

### Seeing

| Capability | How | Status |
|---|---|---|
| Accessibility snapshot with refs, all frames, shadow DOM | isolated-world page script | have |
| Visible text, form values, field length | isolated world | have |
| Viewport screenshot | compositor copy | have |
| Full-page and element screenshots | compositor copy with scroll/clip | new |
| Snapshot **diff** since last look | keep previous outline per agent, return changes | new |
| PDFs (viewer tab or downloaded file) | PDFium text and page render in the browser process | new |
| Console messages, JS errors | `WebContentsObserver::OnDidAddMessageToConsole`, browser-side | new |
| Page settled? | network idle + no layout shift + fonts ready + no pending navigation | new |

### Pointer and trackpad

| Capability | How | Status |
|---|---|---|
| Move, click, double/right click, press-and-hold, hover | native input + person model | have |
| HTML and pointer drags, sliders, canvas | captured drags | have |
| Trackpad scroll with phases and momentum, inside elements | native wheel path | have |
| Pinch zoom | magnify gesture through `RenderWidgetHostViewMac` | new |
| **Drag files from "Finder" onto a drop zone** | captured drag carrying file data | new |
| Device persona: trackpad vs mouse wheel (notched deltas) | person traits | new |

### Keyboard

| Capability | How | Status |
|---|---|---|
| Typing in bursts, rollover, typos, chords, repeats | person model | have |
| Emoji / text no key can type | `CommitText` | have |
| Hold a key (games, range select) | key-down … key-up on schedule | new |
| IME composition (Chinese, Japanese, Korean) | `SetComposition` / commit path | new |
| Keyboard layout per persona, dead keys | layout tables in `hand_core` | new |
| Browser shortcuts (⌘L, ⌘T, ⌘W, ⌘F, ⌘±, ⌘[ ⌘]) | mapped to lib actions (no `Browser` to catch them) | new |

### Clipboard

| Capability | How | Status |
|---|---|---|
| Copy (⌘C, context menu "Copy") and read what was copied | **private clipboard** per session: a lib `ui::Clipboard`, so the user's pasteboard is never touched | new |
| Paste (set, then ⌘V) | same | new |

### Surfaces: things drawn outside the page

One concept: a **surface** is anything a person would see outside the page
and answer. It has a kind, text and choices. `hand ui` lists open surfaces;
`hand choose <surface> <choice> [text]` answers. Every action's outcome
includes the surfaces it opened.

| Surface | Hook | Status |
|---|---|---|
| `<select>` menu | held popup menu | have |
| Context menu (right click) | hold `RenderViewContextMenu`, expose items | new |
| Date/time/month/week pickers | popup widget (own compositor) or typing into the field | new |
| Color picker | intercept the `NSColorPanel` request | new |
| Autofill, saved-password and `<datalist>` dropdowns | intercept the autofill popup controller | new |
| JS `alert` / `confirm` / `prompt` / `beforeunload` | lib `JavaScriptDialogManager` | new |
| Permission prompts (location, notifications, camera, mic, clipboard, …) | lib `PermissionPrompt` factory | new |
| HTTP auth | `LoginHandler` delegate | new |
| File chooser | `WebContentsDelegate::RunFileChooser` → agent supplies paths | new |
| Downloads (ask where, progress, done, open) | `DownloadManagerDelegate` + observer | new |
| Print / Save as PDF | print to PDF file, no dialog | new |
| External protocol ("Open Zoom?") | external protocol handler delegate | new |
| Notifications shown by sites | capture, report as events, allow "click" | new |
| Payment request | surface with dismiss | new |
| WebAuthn / passkeys | per-profile authenticator owned by the lib | later (hard) |
| Extension popups (1Password, …) | extension action surfaces | later |
| Certificate and Safe Browsing interstitials | they're pages: the agent clicks through like a person | have |

### Media and sensors

| Capability | How | Status |
|---|---|---|
| Camera / microphone | virtual capture devices with plausible names, fed from a file or stream (not Chrome's "fake device" flags, which leak names) | new |
| Hear the tab (audio out) | tab audio capture → event/stream for transcription | later |
| Location | real by default; per-session override through the geolocation provider | new |

### Navigation, tabs, sessions

| Capability | How | Status |
|---|---|---|
| Typed-URL navigation, back/forward/reload | `NavigationController`, typed transition | have |
| Multiple tabs, popups, ⌘-click new tabs, OAuth popups | delegate `AddNewContents` → tab in the same session | partial |
| Find in page | `FindTabHelper` | new |
| Zoom | `HostZoomMap` | partial |
| Sessions survive a server restart | session/tab restore owned by the lib | new |
| Profiles | `ProfileManager` | have |

### DevTools powers without DevTools

A person can open DevTools, so an agent can see the same things, gathered
browser-side where pages can't detect it:

| Capability | How | Status |
|---|---|---|
| Network log per tab (URL, status, timing, headers, bodies on request) | URL loader / network service observers | new |
| Cookies and storage, read and write | profile `CookieManager`, `StoragePartition` | new |
| Evaluate JS (isolated world) | have | have |
| Evaluate in the page's world (explicitly, when the agent needs it) | flagged tool, off by default because it's detectable | new |

### Waiting and outcomes

| Capability | How | Status |
|---|---|---|
| Actionability (visible, enabled, stable, not covered: hit test at the click point) | page script + `elementFromPoint` in the isolated world | partial |
| `wait` for text / gone / enabled | have | have |
| **Action outcome**: URL change, new tabs, surfaces, downloads, focus, DOM diff summary | per-action observer window, returned with every action | new |
| Event stream (`/events`, C callback) | registry events | new |

## The person

`person.cc` already models traits, reaches, corrections, fingers, swipes
and state. Add:

* **Attention.** Real dwell between a page settling and the first input,
  scaled to what's on screen. When the agent reads a long text in 50 ms,
  the page must not see a click 50 ms later.
* **Idle life.** Small cursor drift, an occasional scroll while "reading"
  during long agent thinking pauses. Configurable; off when the persona says
  so.
* **Device persona.** Trackpad or mouse wheel, keyboard layout, typing
  speed. Stable per agent name.
* **Focus.** On a real Mac only one window is key. Within a session, only one
  tab has focus at a time. Across parallel sessions this is a known
  trade-off (one site seeing two "focused" tabs from one machine); documented,
  not hidden.
* **Validation.** `prototype/detect` already records real sessions. CI
  replays the model through `hand_core` and compares distributions
  (`analyze.py`) with those recordings. A model change that drifts fails
  the build.

## Identity parity

The reference is **Google Chrome stable, same major version, on the same
Mac**, not Helium. A parity run loads the same fingerprint pages in both and
diffs the results. Items to close (Chromaphore's BSD-licensed patch list is a
good checklist):

* brand / UA / client hints say Google Chrome (Helium patch);
* version freshness: track stable within days (the `Track upstream` CI);
* Widevine: `requestMediaKeySystemAccess('com.widevine.alpha')` resolves
  (CDM via component updater; verify licensing for distribution);
* proprietary codecs (`canPlayType` avc1/aac);
* speech voices: branded Chrome also lists "Google …" network voices.
  Decide per item: add, or accept the difference;
* built-in AI APIs (Prompt/Summarizer/Translator availability states);
* payment / translate / other Google-service surfaces;
* window and screen geometry for detached tabs (virtual window);
* input traits (pressure, wheel phases, coalescing, key locations),
  already covered by `prototype/detect`.

Nothing on this list spoofs hardware. GPU, fonts, screen, CPU and timezone
stay real.

## Phases

Each phase ends with a check that must pass before the next one starts.

**Phase 0: spike: windowless tabs (on the existing Helium build).**
Add a hidden agent command to the current fork that creates a tab with
`WebContents::Create` + `TabHelpers` in the default profile, attached to no
window, marks it shown and places it detached. Then drive it with the existing
`TabDriver`. Also try a run with `--no-startup-window`, with no windows at all.
*Done when:* with zero windows open, the CLI navigates, snapshots,
screenshots, clicks, types, drags and selects in that tab. Inside the
page, `visibilityState` is `visible`, `document.hasFocus()` is true and the
outer/screen geometry is plausible. `prototype/detect` sees no difference
from a windowed tab. This is the biggest risk, so it goes first.

**Phase 1: `hand_core` + registry (no Chromium build).**
New repo. Move `person`, the page scripts, the command grammar and the tool
registry into `core/`, with their own geometry/time/RNG types. Add unit tests
and the replay check against `prototype/detect/sessions`.
*Done when:* `ctest` passes, replay distributions match the recordings, and
the Helium fork builds against `core/` through an adapter.

**Phase 2: `hand_engine`.**
`HandApp` (boot, profiles, sessions, tab registry), `HandWebContentsDelegate`,
the `TabHost` implementation (virtual windows, focus), and `TabDriver` moved
with its two `chrome/` touch points replaced. Socket server on the registry.
*Done when:* a `hand` CLI drives several sessions in parallel with zero
windows, across profiles, and the Phase 0 checks still pass.

**Phase 3: surfaces.**
JS dialogs, permissions, file chooser, downloads, context menu, HTTP auth,
pickers, autofill dropdowns, print to PDF, external protocol, notifications.
The `gym/` site gets a page for each.
*Done when:* every gym surface page passes an e2e test with nothing ever
drawn on screen.

**Phase 4: C ABI + framework packaging.**
`hand.h`, `hand_main`, the export list, `Hand.framework`, helper apps, and
`hosts/server` (a tiny ObjC `main` + config) packaged as an app, ad-hoc
signed.
*Done when:* a host built outside the Chromium tree links the framework,
runs, and passes the e2e suite.

**Phase 5: the full toolset.**
Private clipboard, IME, pinch, key hold, file drags, full-page screenshots,
snapshot diff, action outcomes, settle detection, network/cookies/console,
find, zoom, camera/mic, location, session restore.
*Done when:* every "new" row in the capability map has a gym test, or is
explicitly marked "later".

**Phase 6: identity parity + base switch.**
Build the parity runner against Google Chrome. Move the base from the Helium
tree to Chromium stable plus the D4 patches. Close the parity list.
*Done when:* the parity diff is empty or every difference is written down
and accepted.

**Phase 7: RAM, the person v2, CI.**
The mem-bench harness and LEAN mode (see `docs/hand.md`); attention, idle
life and device personas; CI that tracks upstream, builds the framework,
and runs unit, replay, e2e (gym), detector and parity checks on every bump.

## Testing

| Layer | Tests |
|---|---|
| `hand_core` | unit tests; replay vs recorded human sessions |
| `hand_engine` | Chromium `browser_tests`-style `hand_browsertests` |
| End to end | CLI against `gym/`: every widget, surface, frame type (cross-origin iframes, shadow DOM, canvas), trap (overlays, moving targets, disabled-until-valid forms) |
| Detection | `prototype/detect` + public fingerprint suites; must look like a person at Chrome |
| Parity | diff vs Google Chrome stable on the same Mac |
| RAM | mem-bench footprint per process type, DEFAULT vs LEAN |

## Prior art

A survey of 23 products, each claim backed by a verbatim quote from the
product's own page, is in the Obsidian vault at
`Research/Startups/Agent Browsers.md` (pipeline in
`Research/Startups/.auto/landscape/`). What it changes here:

* **Nobody ships this combination.** Closest: chromeaf (in-engine control and
  human motion, Linux browser), Zebkit (Chromium as a library, content layer
  only, Playwright-style input), Chromaphore (in-browser human actions over CDP,
  no macOS).
* **Measure the person.** Every competitor's "human-like" claim is unmeasured.
  An independent review of ghost-cursor shows human paths over CDP still have
  machine timing and zero pressure. The replay check in Phase 1 and the detector
  runs should be published as numbers.
* **RAM: keep Chrome, stop paying for idle.** Non-Chrome engines (Lightpanda,
  Obscura, korvus) save 6 to 16x but are visible and break layout-heavy pages.
  Cloud services (Kernel, Browser Use) snapshot idle browsers to zero cost. For
  this lib: freeze/discard idle tabs, one shared process tree and **one shared
  GPU process** (31 to 63% of headless Chrome's memory in an independent test),
  and careful per-context V8 heap caps.
* **Hand Server + Tewaza Desktop matches OpenAI's OWL** (Chromium as a background host
  process, native SwiftUI client, input and layers over IPC).

## Open questions

* Approach A (tabs without `Browser`) vs B (hidden `Browser` + stub window):
  answered by Phase 0/2.
* Widevine CDM distribution and licensing for a redistributed framework.
* Which Google-only surfaces (voices, AI APIs) to add vs accept.
* Final name, before Phase 1 creates the repo and symbols.
