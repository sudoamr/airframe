# Chrome parity

Airside is Chromium's content layer with our own embedder. Google Chrome is the
same content layer plus `//chrome`, which plugs in through `ContentBrowserClient`
(347 hooks in Chrome, a dozen here) and `ContentRendererClient`. Everything a
page or a server can tell apart between Airside and Chrome comes from that gap.

## The rule

Close the gap with Chrome's own code and data, in this order:

1. **Link the shared code** Chrome uses (`//components`, `//ui`, `//net`,
   `//services`, `//content`), wired the way `//chrome` wires it.
2. **Generate from Chrome's data** at build time when the behaviour is data in
   `//chrome` (resources, manifests, lists) — `airside/build/gen_*.py`. A
   Chromium bump brings Chrome's new values with it.
3. **Port** only small `//chrome` policy that has no shared home, citing the
   file it comes from.

And: claim exactly what we are. The full version pages see is the engine's
(`version_info`); tracking Chrome means bumping the engine
(`script/bump-chromium`), not reporting another build.

## Measuring

`parity/detect/detect.py` opens each check in a fresh Google Chrome profile and
a fresh Airside session (new temporary profile, no cookies) side by side and
prints only what differs: our own probes (permissions, media queries, Bluetooth,
Web Share, devices, every global and prototype, WebGPU), fingerprint.com's
playground, CreepJS, BrowserScan, Pixelscan, deviceandbrowserinfo, client hints
(BrowserLeaks). `parity/run.py` + `diff.py` compare 445 page-visible values.
Run both after every change and every Chromium bump.

## Status

| What pages/servers see | Chrome's source | Airside | How |
|---|---|---|---|
| TLS ClientHello (trust anchor IDs 0xca34, ECH) | `chrome/browser/ssl/ssl_config_service_manager.cc` | ✓ same JA4/JA3n | `//net` compiled-in Chrome Root Store IDs |
| HTTP/2 settings, header order | `//net` | ✓ same | (content) |
| DNS: built-in client, secure DNS automatic, HTTPS records | `chrome/browser/net/stub_resolver_config_reader.cc` | ✓ | `ConfigureStubHostResolver` with Chrome's defaults |
| User agent, client hints (brands, all high-entropy hints) | `//components/embedder_support` + Chrome brand | ✓ (version = engine's) | embedder_support |
| `window.chrome` (loadTimes, csi, app; key order) | `chrome/renderer` | ✓ | native functions, Chrome's order |
| Permissions (states of all ~35 permission names) | `//components/permissions` + `chrome/browser/permissions` | ✓ identical | PermissionManager, Chrome's contexts; background fetch, periodic sync, storage access, display capture policies ported |
| Content settings defaults | `//components/content_settings` | ✓ | HostContentSettingsMap on profile prefs |
| Default fonts per script | `chrome/app/resources/locale_settings_mac.grd` | ✓ identical metrics | generated (`gen_font_defaults.py`) |
| Color scheme (dark mode), on navigation and theme change | `chrome/browser/chrome_content_browser_client.cc` | ✓ | `ui::NativeTheme`, Chrome's rule |
| Web Bluetooth (availability, choosers) | `//components/permissions` BluetoothDelegateImpl + `chrome/browser/bluetooth` | ✓ | linked + ChromeBluetoothDelegate's checks |
| Speech voices ("Google …", 19, order) | Google Network Speech component extension manifest | ✓ identical list | generated (`gen_voices.py`), spoken by macOS |
| Web Share (`share`, `canShare`, picker) | `chrome/renderer`, `chrome/browser/webshare` | ✓ | runtime feature; ShareServiceImpl's checks (lists generated, `gen_share_types.py`); content's macOS picker |
| Widevine, codecs | `//components/cdm` | ✓ | (earlier) |
| Widevine host verification (Mac): privacy mode, i.e. the license request's client ID encrypted to `license.widevine.com` (or a service-certificate request first) | `chrome/common/media/cdm_host_file_path.cc` | ✓ same structure; no VMP signature (needs Widevine 3PL certification), so the encrypted ID is ~224 bytes shorter and license servers see an unverified host, as before | `enable_cdm_host_verification` + `ContentClient::AddContentDecryptionModules`. Without it the CDM sent the client ID (device certificate, "Google / ChromeCDM / MacOSX") in the clear, which no Google Chrome on Mac does. Linux Chrome has no host verification. |
| Plugins list, `pdfViewerEnabled` | `chrome/common` | ✓ list | |
| **PDF viewer** (an `<embed>` of a PDF gets a viewer frame) | `chrome/browser/pdf` + `//extensions` (MimeHandlerView, `chrome-extension://mhjf…`) | ✗ PDFs download | needs the extensions system — the biggest open item |
| JS dialogs (alert/confirm/prompt block, "Leave site?", background-tab rules) | `//components/javascript_dialogs` | ✓ | TabModalDialogManager + app-modal factory; a person answers (tab.dialog) |
| File chooser, folder upload confirmation | `chrome/browser/file_select_helper.cc`, `ui::SelectFileDialog` | ✓ | ported; Chrome's panel in the tab window |
| HTTP auth (blank page + prompt, 401 page on cancel) | `chrome/browser/ui/login/` | ✓ | ported (LoginHandler, LoginTabHelper, LoginNavigationThrottle) |
| External protocols ("Open <app>?", one launch per gesture) | `chrome/browser/external_protocol/` | ✓ | ported; strings generated (`gen_chrome_strings.py`) |
| Popup blocker (`window.open` without a gesture → null) | `//components/blocked_content` | ✓ | linked; TabModel implements `tabs::TabInterface` |
| Badging (`setAppBadge`) | `chrome/browser/badging` | ✓ (used to kill the renderer) | ported; no installed apps |
| Permission prompts (answerable; Chrome's text and buttons) | `chrome/browser/ui/views/permissions` | ✓ | PermissionPrompt answered via tab.permission |
| Geolocation on macOS (Location Services; asks macOS after the site is allowed, waits for it; denied → error 1) | `chrome_content_browser_client.cc`, `content_setting_image_model.cc` | ✓ (used to crash the server) | linked device service + system permission manager; the macOS request ported |
| Geolocation while macOS hasn't decided for the app: the site's "Allow" (or "Allow this time") brings up macOS's "would like to use your current location", and the page's callback waits for it (no callback at all without a `timeout`; error 3 with one). macOS denied: error 1 "User denied Geolocation" at once and `permissions.query` "denied" | `//services/device/geolocation/geolocation_provider_impl.cc` (`kNotDetermined`: wait) | ✓ same (2026‑12‑08: ours waited, then error 3 at 30 s, with macOS's prompt up for "Airside Server"; Google Chrome 158, which macOS denies here: error 1 in 3 ms, query "denied") | Chromium's own; nothing to port |
| Notifications on a `file://` page: the prompt shows and `requestPermission()` resolves with the answer, but the answer isn't kept, so `Notification.permission` and `permissions.query` stay "default"/"prompt" and the next request asks again (a content-settings pattern for `file:///` is invalid, so the grant is dropped) | `//components/content_settings` (`ContentSettingsPattern::Builder::Validate`) | ✓ same (2026‑12‑08, Block via `--deny-permission-prompts` in Google Chrome 158 and `permission block` here: `denied` / `default` / `prompt` in both; http://localhost: `denied` throughout in both). Allow goes through the same code | Chromium's own; nothing to port |
| `getUserMedia` camera/mic (waits on the prompt, then macOS) | `//components/webrtc` + PermissionBubbleMediaAccessHandler | ✓ (used to fail at once) | linked + ported |
| `enumerateDevices()` labels: "Default - <device>" for the default microphone and speakers | `chrome/common/media/media_resource_provider.cc` (IDS_DEFAULT_AUDIO_DEVICE_NAME) | ✓ en-US (was " - <device>"); other languages in the next row | media's string provider in the browser, as Chrome sets it; string generated (`gen_chrome_strings.py`) |
| The "Default" in those labels, and in `getUserMedia()` track labels, in the install's language ("Standard - …" in German, "Par défaut - …" in French) | Chrome localizes it in its UI language (`l10n_util`, `generated_resources_*.xtb`) | ✓ enumerateDevices identical to a reference Chrome run in de, fr and ja, and en-US (2026‑12‑08). Not yet seen end to end: getUserMedia track labels (macOS mic prompt pending), devicechange (same code as enumerateDevices). `selectAudioOutput()` is off in Chrome 158, so left alone | the browser's labels are en-US for every profile; patch 0011 lets `BrowserClient` relabel them per BrowserContext in `RankDevices` (enumerateDevices, devicechange), and `MediaAccess` relabels the devices it grants; translations generated from Chrome's xtbs (`gen_chrome_strings.py --translated`, `media_device_labels.cc`) |
| `enumerateDevices()` cameras: an iPhone's Continuity Camera only while wired or ready as a webcam | macOS: AVFoundation's WombatDeviceFilter has com.google.Chrome on a built-in list; Chrome's helper `Info.plist` (`NSCameraUseContinuityCameraDeviceType`, `NSCameraReactionEffectGesturesEnabledDefault`) | ✓ same devices, kinds, count and groupId pattern (2026‑12‑08, lid closed, iPhone nearby: no camera; we used to list "This Camera"); other states not measured | our app on that list (`continuityCapture.filteredApps`, `stock_mac.mm`) in the browser and the video capture service; Chrome's plist keys |
| macOS camera/mic/location/clipboard state for the app, as `<usermedia>` and `<geolocation>` statuses see it (site allowed + macOS not decided → "prompt", macOS denied → "denied"). `permissions.query()` ignores it in Chrome too; `getUserMedia` reads macOS itself (row above) | `chrome/browser/permissions/system/system_permission_settings_mac.cc` via ChromePermissionsClient | ✓ not determined, same as Chrome; denied untested (needs a click on macOS's prompt) | ported (`system_permissions_mac.mm`); camera/mic cached, read at startup, on each request and after macOS asks (Chrome: when its window becomes active); Linux: Chrome's defaults |
| Fullscreen (`requestFullscreen` with a gesture) | FullscreenController | ✓ (used to fail "not granted") | tab window is key in the background; whole-screen geometry (notch: to measure) |
| Keyboard shortcuts (⌘R repost dialog, ⌘[ ⌘], zoom, reserved ⌘W) | `chrome/browser/ui/cocoa` accelerators | ✓ | ported; zoom via `//components/zoom` |
| WebAuthn platform authenticator (Touch ID) | ChromeWebAuthenticationDelegate | ✓ (mock unless signed) | signed build: Chrome's Touch ID; otherwise `browser/mocks/platform_authenticator` |
| Built-in AI APIs (LanguageModel, Summarizer, Translator, LanguageDetector, on-device speech) | `chrome/browser/ai`, on-device translation, SODA | ✓ mock: no model downloaded yet | `browser/mocks/ai_models` (Chrome's checks and language lists) |
| Presentation API (Cast) | Media Router | ✓ mock: no Cast devices | Chrome's delegate (`components/media_router`) over `browser/mocks/media_router` |
| **Engine version** | — | 159.0.8154.58 (Chrome for Mac is 159.0.8154.59; .58 is the newest source layer on tarballs.imput.net) | pages see 159.0.8154.58 in the full version list and `uaFullVersion`, 159 everywhere else; move to .59 or later when its layers appear |
| Certificate Transparency enforcement | `chrome/browser/net` + CT log list component | ✗ not enforced | rarely visible (only on non-CT certificates) |
| `X-Client-Data` to Google sites | variations | ✗ | only with a variations seed; a fresh Chrome has none |

## Network debugging (task 37)

Agents see and steer a tab's network from the browser process only, as
Chrome's webRequest does for extensions: a URLLoaderFactory proxy from
`WillCreateURLLoaderFactory` with its header client, and WebSockets through
`CreateWebSocket`. No DevTools protocol, no `Runtime.enable`, nothing in the
renderer. A request no rule or breakpoint touches goes to the network
service as it came: CORS, preflights, the HTTP cache, service workers,
cookies, TLS and HTTP/2 or 3 are the network service's own, unchanged. The
WebSocket handshake gets the same `User-Agent` header content adds when no
one intercepts. Checked with fingerprint.com's playground: the same verdicts
and visitor id with logging alone and with every fingerprint.com response
held and continued (2026‑12‑08).

What can't be identical:

| What | Here | Chrome (DevTools' interception) |
|---|---|---|
| Time | every request takes one more hop through the browser process (a fraction of a ms), and its body is copied on the way (kept for `network.body`) | the same for an extension's webRequest |
| A body edit (`--set`, `--replace`, `--body`) or a response breakpoint | the whole body is read first, then the page gets it at once (no streaming, no partial render) | the same in DevTools' `Fetch` domain |
| A response breakpoint's status and header edits | reach the page after CORS (an added `Access-Control-Allow-Origin` doesn't make a blocked response readable); a rule's go in below CORS | – |
| A mock (`--status` + `--body`) | made in the browser: no cookies are set from its `Set-Cookie`, no redirect is followed from a 3xx; CORS response type from the request's mode | DevTools sets cookies from a mock |
| `--throttle offline` | requests fail with `ERR_INTERNET_DISCONNECTED` as DevTools' offline does, but `navigator.onLine` stays true (changing it needs the renderer's inspector); CORS preflights and WebSockets aren't slowed (offline fails WebSockets) | DevTools also flips `navigator.onLine` |
| Redirects | rules and request breakpoints match the URL a request starts with | DevTools pauses each hop |
| Workers' console output | not shown (Chrome sends it only to DevTools) | shown |

## Agent-set page sizes (task 62)

`tab.set_viewport` resizes the tab's window the way AppleScript's `set
bounds` resizes Chrome 159's (`.agent/t62/refgeom.sh` against
`ourgeom.sh`, same page logging every geometry value and event, on a
1728×1117 MacBook screen, work area 1728×1084 at 0,33). Identical, at
1440×900, 1024×768, 768×1024, 600×800, 500×288 (Chrome's smallest for a
person), 499×287, 390×844 and 1900×1100: `innerWidth`/`innerHeight`,
`outerWidth`/`outerHeight` (inner + 0 × 87), `screenX`/`screenY` and
`screenLeft`/`screenTop`, `screen.*` (the display, unchanged),
`screen.orientation` (stays `landscape-primary`), `devicePixelRatio`,
`visualViewport`, `clientWidth`/`clientHeight`, the media queries and the
events (`resize`, `visualViewport` `resize`, `matchMedia` `change`).
Chrome's own limits, as a script meets them: any width (100 is the page's
floor), wider than the screen too; the outer height capped at the work
area's (768×1024 gives 768×997 in both, moved up to y 33).

What differs: in Chrome 159 the page's `resize` handler reads the old
`outerWidth`/`outerHeight` (the window's frame reaches the renderer after
its new size), every time (12 of 12). Here it reads the new ones, whether
an agent or a person's viewer resized the window (patch 0008 sends the
frame first). Sending it after the size, as Chrome does, gave old values
only some of the time (3 of 8, then 4 of 10, deferred to the next run loop
turn); left as it was, to look at again (it predates task 62: a person's
resize has it too).

## Chromium 159 (2026‑12‑10)

`parity/run.py` + `diff.py` against Google Chrome 159.0.8154.59 (fresh
profiles): 15 of 445 keys differ, none from the bump:

- the patch version (.58 against .59) in `Sec-CH-UA-Full-Version-List`,
  `fullVersionList` and `uaFullVersion`; the brands, their order and the
  GREASE brand (`"Not/A)Brand";v="8"`) match;
- what the temporary profile's generated install says (`deviceMemory`,
  window size and position);
- the reference Chrome ran behind a locked screen: hidden, unfocused, and its
  built-in AI checks timed out (as in 158's reference run).

What 159 changed that pages can see, and is the same here: the
`top-level-storage-access` permission is gone (`permissions.query` throws a
TypeError in both); the semantic embedder API takes an embedding space
(still off without an origin trial; the mock says so). Widevine loads and
asks for a service certificate first, as before. fingerprint.com (through a
proxy): tampering false, anti-detect false, bot not detected, ML 0.08–0.13,
suspect 0 on a clean exit.

## Results (2026‑12‑06, fresh sessions)

Identical to Google Chrome 158: our probes, all globals/prototypes, WebGPU,
CreepJS (0% stealth, same "like headless"), Pixelscan ("consistent, no
masking"), deviceandbrowserinfo ("human"), BrowserScan (90%, same as Chrome),
client hints, TLS/HTTP2, fonts, voices, permissions.

fingerprint.com: browser identified as Chrome, tampering ML score 0.14 (Chrome
0.09; was 0.91), but bot "chromium_automation" (medium) and, on some runs, the
anti-detect flag remain. Every raw signal its playground shows matches Chrome;
the verdict comes from signals it doesn't show.

## To measure

- Speech voices right after the server starts: the first page that asks
  gets only the 19 Google voices, because content returns the engine's
  voices while macOS's list is still loading (`TtsControllerImpl::GetVoices`).
  Chrome's first page got all 199. Not from 159 (that code didn't change);
  later pages get all 199.

- Tab fullscreen on a notched MacBook: airside fills the whole screen frame
  (innerHeight = screen.height = 1117 here). Chrome enters a macOS fullscreen
  Space, which may keep content below the notch. Compare innerHeight/outerHeight
  with real Chrome (needs a real click: CDP Input in a throwaway profile).
- `enumerateDevices()` with the lid open (FaceTime camera not suspended) and
  with the iPhone wired or mounted as a webcam: AVFoundation should then show
  the same cameras to both, but only lid closed + iPhone nearby was measured.
