// libairframe: a real, windowless Chrome engine for agents.
//
// This header is the only way into the lib. It is plain C, so any language
// can host it; the Airside server (C++, same tree) uses nothing else.
// docs/architecture.md says what belongs here: what a page could tell apart
// from real Chrome, and what an agent needs to act like a person. Naming,
// grouping, saving, policy, outside services, and anything a person looks at
// live in the host.
//
// Status: everything declared here works: starting and quitting
// (airframe_main to airframe_app_memory), profiles (airframe_profile_open to
// airframe_profile_fetch), tabs (airframe_tab_new to airframe_tab_screenshot),
// frame capture (BGRA), the agent tools (airframe_tools, airframe_call),
// prompts (airframe_tab_answer), the person (airframe_tab_person_input,
// airframe_tab_set_paused) and the parity queries, and Skia capture
// (AIRFRAME_FRAME_SKIA).
//
// ---- Objects -------------------------------------------------------------
//
//   airframe_app_t      the engine, one per process (airframe_main makes it)
//   airframe_profile_t  a profile: a folder (cookies, logins, storage) that is
//                     one Chrome install (its Install, below)
//   airframe_tab_t      one page, in a profile
//   airframe_capture_t  a tab's frames, streamed to the host
//
// Handles are opaque. The lib has no ids or names: hosts keep their own and
// hang them on a handle with its userdata.
//
// ---- Threads -------------------------------------------------------------
//
// Call everything on the thread that runs the loop (the main thread, inside
// airframe_main), except airframe_app_post, which works from any thread and is
// how another thread gets there. Every callback comes back on that thread.
//
// Nothing calls you back from inside a call into the lib: events, replies
// and frames are queued and delivered from the loop, in order. So a handle
// you're using can't go away under you mid-call.
//
// ---- Memory --------------------------------------------------------------
//
// Strings in are UTF-8 and NUL-terminated; the lib copies what it keeps.
// Strings and bytes handed to a callback are valid only during it. A
// airframe_string_t or airframe_bytes_t returned by a function is yours: free it
// with airframe_string_free / airframe_bytes_free.
//
// ---- JSON ----------------------------------------------------------------
//
// Structured data crosses as JSON text (objects as in docs/api.md), so the
// ABI stays put while fields are added. Ignore fields you don't know.
//
// Errors are {"code": "...", "message": "..."}, with these codes:
//   bad_request  the arguments are wrong
//   not_found    no such prompt, tool...
//   unsupported  the lib can't do that (here, or yet)
//   dialog       the page is showing a dialog; answer it first
//   busy         the tab's driver is doing something else
//   failed       a person couldn't have done it (target not found...)
//   closed       the tab or profile closed before it was done
//   internal     a bug

#ifndef AIRSIDE_PUBLIC_AIRFRAME_H_
#define AIRSIDE_PUBLIC_AIRFRAME_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#if defined(AIRFRAME_IMPLEMENTATION)
#define AIRFRAME_API __attribute__((visibility("default")))
#else
#define AIRFRAME_API
#endif

// Bumped when a call or a JSON field changes meaning (not when one is added).
#define AIRFRAME_API_VERSION 0

// ---- Types ---------------------------------------------------------------

typedef struct airframe_app_s airframe_app_t;
typedef struct airframe_profile_s airframe_profile_t;
typedef struct airframe_tab_s airframe_tab_t;
typedef struct airframe_capture_s airframe_capture_t;

// Owned text (NUL-terminated as well). Free with airframe_string_free.
typedef struct {
  char* ptr;
  size_t len;
} airframe_string_t;

// Owned bytes. Free with airframe_bytes_free.
typedef struct {
  uint8_t* ptr;
  size_t len;
} airframe_bytes_t;

// In DIP (CSS px at zoom 1), screen coordinates with the origin at the top
// left of the main screen, as pages see them.
typedef struct {
  int32_t x;
  int32_t y;
  int32_t width;
  int32_t height;
} airframe_rect_t;

// A reply: `ok` with `json` the result, or not `ok` with `json` an error
// ({"code", "message"}). Comes once, from the loop.
typedef void (*airframe_reply_cb)(void* userdata, bool ok, const char* json);

// ---- Starting: the host gives config and callbacks -----------------------

typedef struct {
  // The lib's own folder: its log, temporary profiles (<home>/Temporary),
  // the Safe Storage password when the host gives none. NULL: AIRSIDE_HOME,
  // else ~/Library/Application Support/Airside (Mac) or ~/.config/airside
  // (Linux).
  const char* home;
  // Where every process logs. NULL: <home>/server.log.
  const char* log_file;
  // The password cookies and other secrets are encrypted with at rest, as
  // Chrome's "Chrome Safe Storage" (browser/safe_storage.h). Give it so the
  // host can keep it (the Keychain) and read profiles itself (import).
  // NULL: the lib keeps one in <home>/Safe Storage.
  const char* safe_storage_password;
} airframe_config_t;

// What the lib asks of the host. Any of them may be NULL.
typedef struct {
  void* userdata;
  // The loop is running: make profiles and tabs. `app` lives until
  // airframe_main returns.
  void (*ready)(void* userdata, airframe_app_t* app);
  // The lib is about to quit (airframe_app_quit, or a signal such as SIGTERM,
  // which the lib handles as Chrome does): save your state now. Profiles
  // are still open; their tabs close after this returns.
  void (*will_quit)(void* userdata, airframe_app_t* app);
  // One event (see "Events" at the end). `profile` and `tab` are what it is
  // about, or NULL.
  void (*event)(void* userdata,
                airframe_app_t* app,
                airframe_profile_t* profile,
                airframe_tab_t* tab,
                const char* json);
  // A page opens `url` in another app (a protocol prompt was accepted, or
  // mailto: which opens at once). Open it where the person is and return
  // true; false: nothing opens. NULL: the lib opens it on this machine.
  // `tab` is the tab it came from.
  bool (*open_external)(void* userdata, airframe_tab_t* tab, const char* url);
} airframe_runtime_t;

// Runs the engine and owns the main loop until it quits; returns the exit
// code. Every process of the engine starts here: the host's executable, and
// the helpers (renderer, GPU...) the engine starts from it. In those,
// `config` and `runtime` are ignored (pass NULL) and it returns when the
// process ends. `argv` goes to Chromium (switches such as --enable-logging).
//
// Later, other run modes for hosts that own their loop (only this one
// exists now):
//   attach: Mac apps with their own NSApplication run the engine on it.
//   tick:   libghostty-style; the lib calls a runtime `wakeup` from any
//           thread, and the host calls airframe_app_tick on its loop.
AIRFRAME_API int airframe_main(int argc,
                           const char** argv,
                           const airframe_config_t* config,
                           const airframe_runtime_t* runtime);

// Writes pending data to disk (every profile's cookies, which are
// otherwise committed every 30 s), calls runtime.will_quit, closes the
// tabs and profiles, then ends the loop; airframe_main returns 0.
AIRFRAME_API void airframe_app_quit(airframe_app_t* app);

// Runs `fn(userdata)` on the loop's thread after `delay_ms` (0: soon).
// Callable from any thread: the host's other threads (its sockets) come in
// this way. Dropped once the lib is quitting.
AIRFRAME_API void airframe_app_post(airframe_app_t* app,
                                uint32_t delay_ms,
                                void (*fn)(void* userdata),
                                void* userdata);

// {"version": "0.1.0", "build": 1, "api": 0, "chromium": "159.0.8154.58"}
AIRFRAME_API airframe_string_t airframe_version(void);

// Physical footprint by process type, in bytes (what Activity Monitor
// shows): {"browser", "renderer", "gpu", "other", "total"}.
AIRFRAME_API airframe_string_t airframe_app_memory(airframe_app_t* app);

AIRFRAME_API void airframe_string_free(airframe_string_t string);
AIRFRAME_API void airframe_bytes_free(airframe_bytes_t bytes);

// ---- Profiles ------------------------------------------------------------
//
// A profile is a folder, as one of Chrome's user data dir ("Default",
// "Profile 1"...), and is one Chrome install: an Install, as JSON (all
// optional; empty / 0 = this machine's own value):
//
//   {"timezone": "Asia/Tokyo",   Intl, Date
//    "locale": "ja",             Chrome's UI language (Intl's default locale,
//                                form controls, voices' names)
//    "languages": "ja,en-US",    navigator.languages, Accept-Language
//                                ("": Chrome's default for the locale)
//    "cores": 10,                navigator.hardwareConcurrency
//    "memory_gb": 16,            navigator.deviceMemory, V8's heap limit
//    "region": "ja_JP",          the OS region format (date/time controls)
//    "window": {"x", "y", "width", "height"}}
//                                new tabs' window (screenX/screenY,
//                                outerWidth/outerHeight); none: Chrome's
//                                default (airframe_chrome_default_window)
//
// The lib checks an Install's types and ranges, not whether this machine
// could be that install: making installs is the host's job, with the parity
// queries below. Pages see a stock machine's fonts and voices whatever the
// install.
//
// Profiles are always on disk (never off-the-record: incognito is
// detectable, a fresh normal profile isn't). A profile in a folder of the
// host's keeps its session cookies and its tabs' sessionStorage across
// restarts, as Chrome set to "Continue where you left off" (the host
// restores its tabs: airframe_tab_history). A temporary profile is a
// normal one in a folder the lib makes under <home>/Temporary and erases
// when it closes (and at the next start, after a crash).

typedef struct {
  // The profile's folder; made if missing. NULL: a temporary profile.
  const char* path;
  // The Install (JSON), saved in the profile (as Chrome keeps its settings
  // in it) with regional preferences updatable while open. NULL:
  // the one saved in the folder, else this machine's own values.
  const char* install;
  // The upstream proxy, as airframe_profile_set_proxy takes it. NULL: direct.
  // Not saved: the host keeps proxies (and their passwords).
  const char* proxy;
  void* userdata;
} airframe_profile_config_t;

// Opens a profile. NULL if it can't (bad install or proxy, folder already
// open, not writable, the lib's own); then `error`, if given, is the error
// JSON (free it).
AIRFRAME_API airframe_profile_t* airframe_profile_open(
    airframe_app_t* app,
    const airframe_profile_config_t* config,
    airframe_string_t* error);

// Closes the profile's tabs, writes what's pending to disk and closes it (a
// temporary one is erased). The `profile.closed` event ends it; the handle
// stays valid until that event returns, but takes no new tabs, and its
// fetches end with "closed". Profiles still open when the app quits close
// with it, without the event.
AIRFRAME_API void airframe_profile_close(airframe_profile_t* profile);

// As airframe_profile_close, then erases its folder and its cache.
AIRFRAME_API void airframe_profile_delete(airframe_profile_t* profile);

AIRFRAME_API void* airframe_profile_userdata(airframe_profile_t* profile);
AIRFRAME_API void airframe_profile_set_userdata(airframe_profile_t* profile,
                                            void* userdata);

// The Install it runs as (JSON, every field filled in: what pages see).
AIRFRAME_API airframe_string_t airframe_profile_install(airframe_profile_t* profile);

// Sets or clears (NULL) the upstream proxy all of the profile's traffic
// goes through, names resolved by the proxy. A change never mixes routes:
// everything that used the old one (its connections, socket pools, HTTP/2
// and QUIC sessions, requests and WebSockets still out, the host cache)
// closes before anything goes over the new one; requests still out fail
// with ERR_NETWORK_CHANGED. If the proxy can't be reached, requests fail;
// they never go direct. `socks5://user:pass@host:port` (also socks5h://, socks://) or
// `http://user:pass@host:port`. The lib runs a local SOCKS5 relay in front
// of it (Chromium can't log in to a SOCKS5 proxy), and WebRTC follows it:
// over SOCKS5 its UDP goes through the proxy (UDP ASSOCIATE); over HTTP the
// profile gets Chrome's disable_non_proxied_udp policy. False for a URL it
// can't use.
AIRFRAME_API bool airframe_profile_set_proxy(airframe_profile_t* profile,
                                         const char* proxy);

// Regional preferences for new renderers, plus live clock and language updates.
AIRFRAME_API bool airframe_profile_set_region(airframe_profile_t* profile,
                                               const char* install_json);

// One HTTP request through the profile's network, as its sites see it
// (through its proxy), over fresh connections and without its cookies (a
// transient partition), so no pooled connection from an earlier exit is
// reused. For the host's exit lookups. `request` (JSON):
//
//   {"url": "https://ipinfo.io/json", "method": "GET", "headers": {...},
//    "body": "...", "timeout_ms": 10000,
//    "proxy": "socks5://..."}   this request only, through its own relay:
//                               to try exits before choosing one
//
// Reply: {"status": 200, "headers": {...}, "body": "<text>"} (bodies up to
// 1 MB, as UTF-8 text). Network failures are errors ("failed").
AIRFRAME_API void airframe_profile_fetch(airframe_profile_t* profile,
                                     const char* request,
                                     airframe_reply_cb reply,
                                     void* userdata);

// ---- Tabs ----------------------------------------------------------------
//
// A tab is a real Chrome tab rendering with no window: pages see a visible
// tab in a normal window (the window frame below). Nothing goes on screen.
// Tabs the page opens (pop-ups, target=_blank, ⌘-click) come as
// `tab.opened` events.
//
// A tab handle is valid until its `tab.closed` event returns. Every tab
// gets one, however it closed.

typedef struct {
  // What to load. NULL: about:blank.
  const char* url;
  // Its window (screenX/screenY, outerWidth/outerHeight). NULL: the
  // install's window, else Chrome's default.
  const airframe_rect_t* window;
  void* userdata;
  // A tab to restore instead of `url`: what airframe_tab_history gave
  // (`history_len` bytes), as Chrome's session restore brings a tab back.
  // Its back/forward entries come back with their page state, and its
  // sessionStorage (a saved profile's). It isn't loaded (TabState.loaded
  // false; no renderer) until something needs its page: airframe_tab_load,
  // a capture, a screenshot, navigation, the person's input or a tool,
  // which load it first. It then loads as Chrome loads a restored tab (the
  // page sees a restore: its navigation type, its form fields and scroll
  // position back). A history with no entries (a tab that never left its
  // first blank page) opens about:blank.
  const uint8_t* history;
  size_t history_len;
  // Nonzero: the window sized so the page is this big (DIP) from the start,
  // as airframe_tab_set_page_size sizes it, from `window` (else the
  // install's window, else Chrome's default).
  int32_t page_width;
  int32_t page_height;
} airframe_tab_config_t;

// NULL if the profile is closing, the URL is invalid, the history isn't
// airframe_tab_history's or `window` has no size. "example.com" loads
// https://example.com/.
AIRFRAME_API airframe_tab_t* airframe_tab_new(airframe_profile_t* profile,
                                        const airframe_tab_config_t* config);

// The tab's history, for airframe_tab_config_t.history after a restart:
// what Chrome's session restore keeps of a tab (//components/sessions):
// its current entry and up to 6 on each side, each with its page state
// (scroll position, form fields; a POST's password fields left out), and
// its sessionStorage's id. Opaque bytes; empty once the tab closed.
// `tab.history` says when it changed.
AIRFRAME_API airframe_bytes_t airframe_tab_history(airframe_tab_t* tab);

// Loads a restored tab's page now, as Chrome loads a restored tab once
// it's selected. Nothing if it's loaded. TabState.navigations counts the
// load, so a host can wait for its page (dom_ready).
AIRFRAME_API void airframe_tab_load(airframe_tab_t* tab);

// Skip speculative offscreen tiles on an unwatched page. Unlike background
// mode the page stays visible at full resolution and keeps producing frames.
AIRFRAME_API void airframe_tab_set_viewport_only_raster(airframe_tab_t* tab,
                                                       bool viewport_only);

// Stop painting an idle page without unloading its document. Returns false
// if the page needs to stay visible or is not loaded. Pass false before
// showing it or interacting with it again.
AIRFRAME_API bool airframe_tab_set_background(airframe_tab_t* tab,
                                              bool background);

// Memory Saver: discards the tab's page as Chrome's Memory Saver discards a
// tab nobody uses (its renderer ends; its history, each entry's form
// fields and scroll position, and its sessionStorage stay; script
// connections to other tabs end). TabState says
// "loaded": false, "discarded": true, and it loads again, as Chrome loads
// a discarded tab when it's selected, when anything needs its page (as a
// restored tab does, above); the page then sees document.wasDiscarded.
// NULL if it was discarded; else why Chrome's Memory Saver would keep it
// (a static string: "audible", "recently audible", "picture-in-picture",
// "pdf", "invalid url", "not a web page", "notifications enabled",
// "capturing media", "connected to Bluetooth", "connected to USB",
// "network rules", "user edits", "download", "beforeunload", "post",
// "not loaded", "already discarded", "no page").
// When a tab counts as unused (shown nowhere, untouched for how long) is
// the host's to decide.
AIRFRAME_API const char* airframe_tab_discard(airframe_tab_t* tab);

// Closes the tab. With `as_person`, as ⌘W does: the page's beforeunload
// may ask "Leave site?" first (a prompt), and the tab stays if that is
// cancelled. Otherwise at once. `tab.closed` follows.
AIRFRAME_API void airframe_tab_close(airframe_tab_t* tab, bool as_person);

AIRFRAME_API void* airframe_tab_userdata(airframe_tab_t* tab);
AIRFRAME_API void airframe_tab_set_userdata(airframe_tab_t* tab, void* userdata);
AIRFRAME_API airframe_profile_t* airframe_tab_profile(airframe_tab_t* tab);
// The tab that opened it (a pop-up's opener), or NULL.
AIRFRAME_API airframe_tab_t* airframe_tab_opener(airframe_tab_t* tab);

// Loads `url` as typed in the address bar. False if it isn't a URL.
AIRFRAME_API bool airframe_tab_navigate(airframe_tab_t* tab, const char* url);

// The toolbar's buttons, as a person presses them. Reload asks "Confirm
// Form Resubmission" after a POST, as in Chrome.
typedef enum {
  AIRFRAME_NAV_BACK,
  AIRFRAME_NAV_FORWARD,
  AIRFRAME_NAV_RELOAD,
  AIRFRAME_NAV_STOP,
} airframe_nav_e;
AIRFRAME_API void airframe_tab_go(airframe_tab_t* tab, airframe_nav_e nav);
// Goes to the history entry with this id (TabState.entry.id), as picking
// it from Chrome's Back or Forward menu does. False if the tab has no such
// entry (any more).
AIRFRAME_API bool airframe_tab_go_to_entry(airframe_tab_t* tab, int entry_id);

// The tab's state (JSON, TabState under "Events"). `tab.updated` brings it
// whenever it changes.
AIRFRAME_API airframe_string_t airframe_tab_state(airframe_tab_t* tab);

// The page's favicon as PNG, fetched as Chrome fetches favicons (the
// page's own network); empty if it has none. TabState's favicon.version
// changes when it does.
AIRFRAME_API airframe_bytes_t airframe_tab_favicon(airframe_tab_t* tab);

// ---- The window frame pages are told ------------------------------------
//
// Data, not a window (browser/tab_window_state.h). Pages see the window as
// Chrome's: the page's rect with Chrome's tab strip and toolbar above it
// (87 DIP on a Mac), or nothing above it while the page is fullscreen.
// Whatever a person's viewer really draws around the page, pages see this.

typedef struct {
  // screenX, screenY, outerWidth, outerHeight.
  airframe_rect_t bounds;
  // outerHeight - innerHeight: Chrome's (87), 0 while fullscreen.
  int32_t top_inset;
} airframe_window_t;

AIRFRAME_API airframe_window_t airframe_tab_window(airframe_tab_t* tab);

// Chrome's top_inset for a windowed tab (87 on a Mac), fullscreen or not.
AIRFRAME_API int32_t airframe_chrome_top_inset(void);

// Moves or resizes the window, as a person dragging Chrome's window does
// (the page gets resize events). For a viewer fitting its pane, make the
// page its size: height = page height + top_inset. Ignored while the page
// is fullscreen. On Linux only the size changes: Chrome's window there is
// at 0,0, as on Wayland.
AIRFRAME_API void airframe_tab_set_window_bounds(airframe_tab_t* tab,
                                             airframe_rect_t bounds);

// Resizes the window so the page is `width`×`height` DIP (innerWidth and
// innerHeight at 100% zoom), as a script resizing Chrome's window does on a
// Mac (AppleScript's `set bounds`, measured with Chrome 159): any width,
// even below the 500×375 a person can drag Chrome's window to; the outer
// height no more than the work area's (macOS keeps a window that tall).
// Its top-left stays, moved left or up only as far as it takes to keep the
// window on the work area. 0×0: back to the window a new tab gets (the
// install's, else Chrome's default). Ignored while the page is fullscreen.
AIRFRAME_API void airframe_tab_set_page_size(airframe_tab_t* tab,
                                         int32_t width,
                                         int32_t height);

// ---- Pictures of the tab -------------------------------------------------

typedef enum {
  AIRFRAME_IMAGE_PNG,
  AIRFRAME_IMAGE_JPEG,
  AIRFRAME_IMAGE_WEBP,
} airframe_image_format_e;

typedef struct {
  airframe_image_format_e format;
  // Scaled to this width in px, keeping the aspect. 0: the viewport at
  // device resolution.
  uint32_t width;
  // JPEG and WebP quality, 1-100. 0: 80.
  uint32_t quality;
  // The last frame the compositor made (cheap; thumbnails) rather than a
  // fresh copy of the viewport (screenshots). For now both copy the latest
  // frame (the lib keeps tabs rendering, so it is current); last_frame
  // waits less for it.
  bool last_frame;
} airframe_image_options_t;

// `data` is NULL (and `len` 0) when nothing has rendered yet.
typedef void (*airframe_image_cb)(void* userdata,
                                const uint8_t* data,
                                size_t len);

// The page can't tell (a compositor copy, as Chrome's tab capture).
AIRFRAME_API void airframe_tab_screenshot(airframe_tab_t* tab,
                                      const airframe_image_options_t* options,
                                      airframe_image_cb done,
                                      void* userdata);

// ---- Streaming frames ----------------------------------------------------
//
// Frames come from the compositor as Chrome's tab capture gets them
// (viz::FrameSinkVideoCapturer): only when something changed, with the
// changed rectangle. The page can't tell it is watched. Each frame waits
// for your ack of the ones before it (up to `in_flight` unacked); changes
// in the meantime merge, so a slow viewer gets fewer, larger updates, never
// a backlog. Frames come from the loop, never from inside a call (an ack
// included). While a capture runs, the tab also emits `tab.hand` and
// `tab.cursor`.

typedef enum {
  // The whole frame as BGRA pixels.
  AIRFRAME_FRAME_BGRA,
  // The page's layers and their Skia draw commands, as a stream of
  // messages (docs/streaming.md, "The stream format"): a snapshot first
  // (and again if the page moves to another renderer), then only what
  // changed, with fonts and images sent once. Areas Skia doesn't draw
  // (video, canvas, WebGL) are marked for a BGRA capture to fill.
  AIRFRAME_FRAME_SKIA,
  // macOS only, for a viewer on the same Mac: the tab's composited output
  // as the GPU process's Core Animation context, which a CALayerHost
  // (QuartzCore's, private) in any process of this user can host by its id
  // (`layer_context`), as Chrome's window hosts it: the window server
  // shows the page's own pixels, nothing is copied or encoded. A frame
  // comes first and whenever the id, the size (device px) or the scale
  // changes (a page in another renderer gets another context); no ack is
  // needed. `layer_context` 0: nothing drawn yet. NULL from
  // airframe_tab_capture_start elsewhere.
  AIRFRAME_FRAME_LAYER,
} airframe_frame_format_e;

// What a frame's pixels are in: the display's color space.
typedef enum {
  AIRFRAME_COLOR_SRGB,
  AIRFRAME_COLOR_DISPLAY_P3,  // recent Macs' displays
  AIRFRAME_COLOR_OTHER,       // another display's own
} airframe_color_space_e;

typedef struct {
  uint64_t number;  // counts up from 1 (SKIA: in each renderer's stream)
  uint32_t width;   // device px
  uint32_t height;
  float scale;          // device px per CSS px
  airframe_rect_t dirty;  // BGRA, device px: what changed since the last frame
  uint32_t stride;      // BGRA: bytes per row of `pixels`
  const uint8_t* pixels;  // BGRA
  // SKIA: one message of the stream (`pixels` is NULL).
  const uint8_t* data;
  size_t size;
  // BGRA: the pixels' color space (the stream's pictures draw in sRGB).
  airframe_color_space_e color_space;
  // LAYER: the CAContext id to host.
  uint32_t layer_context;
} airframe_frame_t;

// `frame` and its pixels are valid during the call only. Stopping the
// capture (or closing its tab) from inside it is fine. `frame` is NULL
// once, when the capture ends with its tab (before tab.closed); the handle
// is then gone (don't stop it).
typedef void (*airframe_frame_cb)(void* userdata, const airframe_frame_t* frame);

typedef struct {
  airframe_frame_format_e format;
  // Frames sent before an ack is needed, 1-8 (0: 1). Over a slow, distant
  // link a few in flight hide the round trip.
  uint32_t in_flight;
  airframe_frame_cb frame;
  void* userdata;
} airframe_capture_config_t;

// The first frame is the whole page (SKIA: a snapshot). Several captures
// of a tab may run.
// NULL if the tab closed, `config.frame` is NULL, the format is unknown or
// `in_flight` is over 8.
AIRFRAME_API airframe_capture_t* airframe_tab_capture_start(
    airframe_tab_t* tab,
    const airframe_capture_config_t* config);
// A frame arrived; the next may come.
AIRFRAME_API void airframe_capture_ack(airframe_capture_t* capture);
// No more frames, at once (not even a NULL one); the handle goes.
AIRFRAME_API void airframe_capture_stop(airframe_capture_t* capture);

// ---- Agent tools ---------------------------------------------------------
//
// What an agent does on a tab, as a person would, through one JSON entry
// point. Each tool is declared once in the lib's registry
// (browser/tools.cc), which this call and the list below come from.
// Today's tools (docs/api.md, "Input"):
//
//   input.click   target, count?, hold_ms?, button?, when?, person?
//   input.hover   target, person?
//   input.type    text, paste?, person?
//   input.press   keys, person?
//   input.scroll  dy, dx?, at?, person?
//   input.pinch   scale, at?, person?
//   input.drag    from, to, hold_ms?, person?
//   input.drop    target, files (absolute file paths), person?
//   input.draw    points, person?
//   tab.eval      js, timeout_ms?, person?
//   tab.read      limit?
//   tab.screenshot
//   clipboard.read
//   clipboard.write  text
//   network.*     the tab's network debugging ("Network", below)
//
// A target is "x,y" (CSS px in the viewport), "css=<selector>" (open
// shadow roots too) or "@<n>", an element tab.read numbered (while its page
// lives). `person` names the simulated person whose hands do it
// (same name, same person; default "default"); one person does one thing
// at a time ("busy"), tab.eval included. Actions take as long as the
// person needs; the reply comes when they're done: {} for input, or
// {"tab_closed": true} if the tab closed meanwhile (⌘W). tab.eval replies
// with its script's last value (a promise's, once it settles; error
// timeout after timeout_ms, 30 s; failed with the exception if it threw),
// tab.read with the page's text and numbered elements, tab.screenshot with
// {"png": base64}. input.type pastes text over 100 characters (paste:
// false types it), through the profile's own clipboard.
//
// While the page shows a dialog, input fails with "dialog" (tab.eval only
// when the dialog stops the page's script); the message names the prompt
// to answer with airframe_tab_answer. While a menu is open (a <select>'s,
// the context menu), input fails with "menu" the same way: a person picks
// from it or closes it first, as with Chrome's native menus. While the person
// has the page (paused), input waits until they give it back; reading doesn't.
// Errors: not_found (no such tool), bad_request (an arg missing or of the wrong
// type), dialog, menu, busy, failed (the person couldn't: no such element...),
// closed (the tab closed first).

// The registry: [{"name": "input.click", "doc": "...",
//   "params": "target, count?, ...",
//   "args": [{"name": "target", "type": "target", "required": true,
//             "doc": "...", "values": ["left", "right"] (some strings)}],
//   "result": "..."}]
// Types: string, target, integer, number, points ([[x, y], ...]).
AIRFRAME_API airframe_string_t airframe_tools(airframe_app_t* app);

// Runs `tool` with `args` (a JSON object, NULL for {}) on the tab. `reply`
// comes once, from the loop, whatever happens (closed if the tab goes).
AIRFRAME_API void airframe_call(airframe_tab_t* tab,
                            const char* tool,
                            const char* args,
                            airframe_reply_cb reply,
                            void* userdata);

// ---- Network ---------------------------------------------------------------
//
// Each tab's requests pass through the browser process on their way to the
// network service, as Chrome's webRequest proxies them for extensions (a
// URLLoaderFactory proxy and its header client; WebSockets through
// ContentBrowserClient::CreateWebSocket). Nothing touches the renderer (no
// DevTools protocol): a page sees only the outcome, and a held request
// only as time. Requests no rule or breakpoint touches go on unchanged,
// through the HTTP cache, CORS and Chrome's TLS as before.
//
// Every request of the tab's frames, their dedicated workers, and the
// shared and service workers serving the tab comes as events (below), with
// an id ("r_12") unique in the app. Bodies are kept for network.body (10 MB
// each, 64 MB per tab, oldest dropped first). A worker serving several
// tabs: its requests come to each of them, and none of their rules or
// breakpoints apply (no one can tell whose they are).
//
// The tools (airframe_call), all of them the tab's own: an id from another
// tab is not_found.
//
//   network.rule  url, method?, type?, EDITS   -> {"id": "n_1", ...}
//                 until removed: edits, mocks (status + body), blocks,
//                 fails or throttles matching requests
//   network.rules / network.unrule  id? | all?
//   network.break url, method?, type?, stage? (request | response),
//                 timeout_ms? (60000)       -> {"id": "b_1", ...}
//                 holds matching requests (network.paused); they go on by
//                 themselves after timeout_ms
//   network.breakpoints (and the held ones) / network.unbreak  id? | all?
//   network.wait  timeout_ms?               the oldest held request, now or
//                                           when one is
//   network.continue  id, EDITS, new_url?, method_to?
//   network.fulfill   id, status?, headers?, body?
//   network.fail      id, reason?  (ERR_CONNECTION_REFUSED...)
//   network.body      id, request?          {"body" | "body_base64", ...}
//   network.fetch     url, method?, request_headers?, request_body?,
//                     like?, EDITS          through the profile's own
//                     network, from the browser; logged in the tab
//
// EDITS (network/edits.h): set (JSON paths), replace (text), headers
// ({name: value | null}), status, body (or body_base64), block, fail (a
// net error), throttle (offline, slow-3g, fast-3g, slow-4g, fast-4g:
// DevTools' presets, through the network service's own conditions), and
// request: set, replace, headers and body edit the request rather than the
// response. Rules' and continue's status and headers go in below CORS and
// the cache (the header client), as if the server had sent them; body edits
// and a response breakpoint's edits need the whole body, which the page
// then gets at once.
//
// The console comes the same way: what the renderer tells the browser
// anyway (WebContentsObserver::OnDidAddMessageToConsole), as text.

// ---- Prompts -------------------------------------------------------------
//
// What the page waits on a person for, held by the lib instead of shown:
// dialogs (alert, confirm, prompt, "Leave site?", file choosers, HTTP
// auth, other apps' links, form resubmission, passkeys, cast), permission
// requests, blocked pop-ups, and menus (a <select>'s list, on a Mac, where
// Chrome shows a native menu; the context menu of a right click). They behave as in Chrome (queued, waiting
// until answered, Chrome's background-tab rules). Each comes as a
// `prompt.opened` event, is listed in TabState.prompts, and ends with
// `prompt.closed`. Prompt JSON is under "Events". The lib draws none of
// them: the host shows them, or answers them itself.
//
// A tab shows one dialog at a time; the ones queued behind it open (and
// are announced) when it closes. A permission prompt and blocked pop-ups
// can be open beside it. A tab has one menu at most; a new one closes the
// one before. Ids are unique in the app and never reused, so an
// answer can only reach the prompt it names.
//
// Answers, by kind (`accept` defaults to true):
//   alert, confirm, beforeunload, repost, upload, cast  {"accept"}
//   prompt      {"accept", "text"}
//   file        {"accept", "files": ["/absolute/path", ...]}
//   auth        {"accept", "username", "password"}
//   protocol    {"accept", "remember"}   remember: "Always allow"
//   passkey     {"accept", "text"}       text: one of its accounts
//   permission  {"decision": "allow" | "allow_once" | "block" | "dismiss"}
//   popup       {"accept"}               accept opens it, as from Chrome's
//                                        "Pop-ups blocked" bubble; false
//                                        does nothing (it stays listed)
//   select, context_menu  {"index"} or {"label"}   picks that item (an
//                                        enabled option or command; a label
//                                        matches exactly, else ignoring
//                                        case); {"accept": false} closes the
//                                        menu (Esc)
// A prompt accepted without "text" gives what its field holds (its
// default). Keys the kind doesn't take are ignored. `answer` NULL is {}.
// Errors: not_found (no such prompt open on this tab: answered, gone, or
// another tab's), bad_request (an answer it doesn't take, or files a
// person couldn't pick), closed (the tab closed). The reply comes once,
// from the loop; prompt.closed ("answered") comes with it.
AIRFRAME_API void airframe_tab_answer(airframe_tab_t* tab,
                                  uint64_t prompt_id,
                                  const char* answer,
                                  airframe_reply_cb reply,
                                  void* userdata);

// ---- Downloads -----------------------------------------------------------
//
// What pages download: a link with `download` (same origin: its name), a
// response with Content-Disposition: attachment or that no page shows,
// "Save Link As…" from the context menu. Content decides what downloads,
// as in Chrome, and pages see what they would there. Chrome's rules name
// the file (Download.filename); the host says where it goes. Each comes as
// `download.started` (state "waiting": its response waits, as while
// Chrome's Save panel is up) until the host saves it to a path or cancels
// it; then `download.updated` as it goes (progress at most twice a
// second) until it is complete, cancelled or interrupted. A download id is
// unique in the app; Download JSON is under "Events".

// Saves waiting download `download_id` to `path` (absolute; its folder
// must exist; a file there is replaced). It is written to
// path + ".crdownload" until complete. Errors: not_found (no such waiting
// download in this profile), bad_request (the path).
AIRFRAME_API void airframe_download_save(airframe_profile_t* profile,
                                     uint64_t download_id,
                                     const char* path,
                                     airframe_reply_cb reply,
                                     void* userdata);
// Cancels it, waiting or in progress (its partial file goes). Errors:
// not_found (no such download, or it ended).
AIRFRAME_API void airframe_download_cancel(airframe_profile_t* profile,
                                       uint64_t download_id,
                                       airframe_reply_cb reply,
                                       void* userdata);

// ---- Clipboard -----------------------------------------------------------
//
// Pages copy to and paste from the lib's own clipboard, never the person's
// (on a Mac a private pasteboard with Chrome's own clipboard code on it, so
// pages see Chrome's formats). Each profile has its own: a page pastes only
// what its profile copied. Every copy a page makes comes as `tab.copied`,
// saying who had the page (the person, if they had paused the agent): the
// host gives the person's copies to their own clipboard, where they are.
// The person's paste ({"type": "paste"} below) puts their text on the
// profile's clipboard first. Agents read and write it with the tools
// clipboard.read and clipboard.write.

// ---- The person ----------------------------------------------------------
//
// A real person at the tab, through a viewer (a streamed tab). Who has the
// page: the agent, unless the person paused it. While the agent has it, the
// person's input is held back, except that their first click, key (not a
// modifier key alone), wheel or paste pauses the agent and goes no
// further, nor does its release (as a viewer's Pause does); moves alone
// change nothing. The page
// gets the person's input from then on, as native events (trusted, as from
// this machine's own mouse and keyboard), until the host resumes the agent.

// One input event of the person's, reaching the page as a real person's
// (JSON; x, y in CSS px in the viewport):
//   {"type": "mouse", "e": "move" | "down" | "up", "x", "y",
//    "button": 0 (left) | 2 (right), "count": 1, "buttons": 0}
//   {"type": "wheel", "x", "y", "dx", "dy"}      page px
//   {"type": "key", "e": "down" | "up", "key": "a" | "Enter" | ...,
//    "text": "a"}       key or text (text no US key types goes as typed)
//   {"type": "paste", "text": "..."}   Edit > Paste, with it on the
//                                      clipboard
// Mouse, wheel and key events may carry "modifiers": ["Shift", "Control",
// "Alt", "Meta"], the modifier keys down at the time (as each Mac event
// does): the page's modifier state follows them first (⌘-click opens a
// new tab; a ⌘ whose release the viewer never saw doesn't stay down).
// False if it isn't one of these, or the tab closed.
AIRFRAME_API bool airframe_tab_person_input(airframe_tab_t* tab, const char* event);

// Pauses the agent's driver (the person has the page; agent input waits)
// or resumes it. TabState.paused shows it.
AIRFRAME_API void airframe_tab_set_paused(airframe_tab_t* tab, bool paused);

// ---- Parity data ---------------------------------------------------------
//
// What the host needs to make installs that look like real ones on this
// machine.

// The CPU core / memory configurations this machine's model and chip were
// sold in: [{"cores": 10, "memory_gb": 16}, {"cores": 10, "memory_gb": 32}].
// Empty if the model isn't known (then keep this machine's own).
AIRFRAME_API airframe_string_t airframe_machine_configurations(airframe_app_t* app);

// The main screen's work area (menu bar and Dock excluded).
AIRFRAME_API airframe_rect_t airframe_work_area(airframe_app_t* app);

// Where and how big Chrome opens a new window on this screen (Chrome's
// WindowSizer).
AIRFRAME_API airframe_rect_t airframe_chrome_default_window(airframe_app_t* app);

// The languages pages see for Chrome in `locale` with no languages set
// (Chrome's IDS_ACCEPT_LANGUAGES): "ja,en-US;q=0.9,en;q=0.8" for "ja".
// Empty if Chrome has no such locale.
AIRFRAME_API airframe_string_t airframe_accept_languages(airframe_app_t* app,
                                                   const char* locale);

// The Chrome UI locale people in `country` (ISO 3166 alpha-2) most likely
// use, with the country's variant where Chrome has one (pt-BR, en-GB,
// es-419, zh-TW).
AIRFRAME_API airframe_string_t airframe_chrome_locale_for_country(
    airframe_app_t* app,
    const char* country);

// The OS region format a person in `country` with Chrome in `locale` has:
// "ja" + "JP" -> "ja_JP", "en-US" + "JP" -> "en_JP".
AIRFRAME_API airframe_string_t airframe_region_for(airframe_app_t* app,
                                             const char* locale,
                                             const char* country);

// ---- Events --------------------------------------------------------------
//
// runtime.event gets {"type": ..., ...}, plus the profile and tab it is
// about. Every event the lib emits:
//
//   tab.opened     tab: the new tab        {"url", "disposition":
//                  "new_foreground_tab" | "new_background_tab" |
//                  "new_popup" | "new_window", "user_gesture"}
//                  A tab the page opened. airframe_tab_opener says from where.
//                  Set its userdata here.
//   tab.updated    {"tab": TabState}
//                  Anything in TabState changed.
//   tab.history    {}
//                  What airframe_tab_history gives changed: a navigation,
//                  a title, a page's state (its renderer sends scroll and
//                  form changes about once a second).
//   tab.closed     {"reason": "host" | "page" | "keyboard" | "profile"}
//                  host: airframe_tab_close; page: window.close(); keyboard:
//                  ⌘W (input.press), after beforeunload; profile: its
//                  profile closed. Its captures ended just before. The
//                  handle goes when this returns.
//   tab.close_suggested  {"reason": "opened_app"}
//                  Chrome closes a new tab whose only navigation opened
//                  another app, unless it is the window's last tab. Close
//                  it (airframe_tab_close) if the person has other tabs there.
//   tab.hand       {"x", "y", "pressed"}   while a capture runs
//                  The agent's hand moved (CSS px in the viewport).
//   tab.cursor     {"cursor": "pointer"}   while a capture runs
//                  The page's cursor (a CSS cursor name): when a
//                  capture starts, then when it changes.
//   prompt.opened  {"prompt": Prompt}
//   tab.copied     {"by": "person" | "agent", "text", "html", "png"}
//                  The page copied (⌘C, a context menu's Copy, the
//                  Clipboard API): what its profile's clipboard holds now
//                  (each format only if there; png in base64). by: who had
//                  the page.
//   download.started  {"download": Download}   profile: its profile; tab:
//                  the tab it came from, if still open
//                  A download waits: save it or cancel it (Downloads).
//   download.updated  {"download": Download}
//   prompt.closed  {"id", "kind", "reason": "answered" | "page"}
//                  page: the page went on without it (navigated, closed
//                  it, the request was withdrawn). A closing tab's open
//                  prompts close ("page") before its tab.closed.
//   network.request  {"request": {"id", "url", "method", "type",
//                  "initiator", "referrer", "frame": "main" | "sub",
//                  "worker": "dedicated" | "shared" | "service" |
//                  "worker" (a worker's script), "shared",
//                  "headers" (the page's), "body_size", "time", "rules"}}
//                  type: document, stylesheet, script, image, font, media,
//                  fetch, xhr, websocket, ping, preflight, manifest, other...
//   network.sent   {"id", "headers"}   as they left (cookies and all)
//   network.redirect {"id", "url" (the new one), "status", "headers"}
//   network.response {"id", "status", "status_text", "headers" (as
//                  received, Set-Cookie too), "mime_type", "protocol",
//                  "remote", "cached", "service_worker", "timing": {"dns",
//                  "connect", "ssl", "send", "wait", "headers"} (ms),
//                  "edited", "mocked"}
//   network.done   {"id", "size", "encoded_size", "ms"}
//   network.failed {"id", "error": "ERR_...", "blocked", "canceled", "ms"}
//   network.paused {"id", "stage", "request", "response"?, "timeout_ms"}
//   network.resumed {"id", "by": "continue" | "fulfill" | "fail" |
//                  "timeout" | "page" (it went first)}
//   network.ws     {"id", "dir": "sent" | "received", "opcode": "text" |
//                  "binary", "data" | "data_base64", "size", "truncated"}
//   console.message {"level": "debug" | "info" | "warning" | "error",
//                  "text", "source", "line", "frame", "time",
//                  "kind": "network" (a failed load) | "crash" (the
//                  renderer died)}
//   profile.closed {"erased": true}   profile: the profile
//                  After its tabs' tab.closed. The handle goes when this
//                  returns.
//
// TabState:
//   {"url": "https://example.com/", "title": "Example", "loading": false,
//    "loaded": true,         false: a restored tab whose page hasn't loaded
//                            (airframe_tab_load), or a discarded one; url
//                            and title are its current entry's
//    "discarded": true,      only while Memory Saver has discarded it
//                            (airframe_tab_discard)
//    "navigations": 3,       main-frame navigations to another document
//                            that started (a link, a form, a redirect by
//                            script, back/forward...)
//    "navigating": false,    one of them hasn't committed (or failed) yet
//    "commits": 2,          those that committed (error pages too)
//    "replaced": false,      the last of them only replaced the page before
//                            it (a script's redirect, location.replace)
//    "entry": {"id": 41, "url", "title"} or null: the current history
//                            entry, the committed page (url and title
//                            above are the address bar's, the next page's
//                            once a navigation starts); id: unique in the
//                            tab, the same when Back returns to it (a
//                            restored tab's entries get new ids when it
//                            loads)
//    "dom_ready": true,      the page's document fired DOMContentLoaded
//    "can_go_back": true, "can_go_forward": false,
//    "favicon": {"url": "https://example.com/favicon.ico", "version": 2}
//               or null,
//    "paused": false,        the person paused the agent
//    "fullscreen": false,    the page went fullscreen (Esc leaves)
//    "window": {"x", "y", "width", "height", "top_inset"},
//    "viewport": {"width", "height"},   CSS px
//    "scale": 2,             device px per CSS px
//    "background": "#ffffff", "theme_color": "#1a73e8" or null,
//    "prompts": [Prompt],
//    "focus": {...} or null}   the focused editable field, as the OS's
//                            input method is told (never its value): for a
//                            viewer's keyboard (a phone's). The page can't
//                            tell. {"type": "text" | "password" | "email" |
//                            "number" | "tel" | "url" | "search" | "textarea" |
//                            "contenteditable" | "date"..., "password": also
//                            a field that was one (show password),
//                            "multiline", "inputmode", "enterkeyhint",
//                            "autocorrect", "spellcheck", "autocapitalize"
//                            (each when the page set it), "bounds": {"x",
//                            "y", "width", "height"} CSS px in the viewport,
//                            where it was when it got focus}
//
// Prompt: {"id": 7, "kind": ..., then by kind}. Ids are unique in the app.
//   Dialogs, as Chrome shows them:
//     {"kind": "alert" | "confirm" | "prompt" | "beforeunload" | "file" |
//      "upload" | "auth" | "protocol" | "repost" | "passkey" | "cast",
//      "title": "example.com says", "message": "Are you sure?",
//      "accept": "OK", "cancel": "Cancel" (absent for alert),
//      "default_button": "cancel" (when Chrome makes Cancel the default),
//      "blocks_page": true (the page's script waits),
//      "default": "..."                     prompt
//      "mode": "open" | "open_multiple" | "folder" | "directory" | "save",
//      "types": ["image/*", ".pdf"]         file
//      "proxy": false                       auth (a proxy's sign-in)
//      "app": "zoom.us", "url": "zoommtg:...", "remember": "Always allow..."
//                                           protocol
//      "accounts": ["ana@example.com"]      passkey}
//   Permission requests, Chrome's bubble (not modal: the page goes on):
//     {"kind": "permission", "title": "example.com wants to",
//      "requests": ["Use your camera"], "types": ["VideoCapture"],
//      "allow": "Allow while visiting the site",
//      "allow_once": "Allow this time" (when offered), "block": "Never allow"}
//   Pop-ups Chrome's blocker held back:
//     {"kind": "popup", "url": "https://..."}
//   Menus (modal to the tab, as Chrome's native ones):
//     {"kind": "select" | "context_menu",
//      "x", "y": where it opens (DIP in the page's view: CSS px at 100%),
//      "items": [{"type": "option" | "checkable_option" | "group" |
//                 "separator" | "submenu" | "command",
//                 "label": "Banana", "enabled": true, "checked": true
//                 (only when), "command": "copy" (context_menu),
//                 "tool_tip"}],
//      select: "bounds": {"x", "y", "width", "height"} (the <select>'s),
//              "selected": the chosen item's index (-1: none),
//              "font_size", "right_aligned";
//      context_menu: "link_url", "link_text", "src_url",
//              "selection_text" (each when there), "editable"}
//     Context menu commands, Chrome's for what was clicked (those a tab
//     here can do): open_link_in_new_tab, open_link_in_new_window,
//     save_link_as, copy_link_address, open_image_in_new_tab,
//     save_image_as, copy_image, copy_image_address, undo, redo, cut,
//     copy, paste, paste_and_match_style, select_all, search_web, back,
//     forward, reload, view_page_source.
//
// Download:
//   {"id": 3, "url": "https://example.com/report.pdf",
//    "filename": "report.pdf",           Chrome's name for it
//    "mime_type": "application/pdf",
//    "state": "waiting" | "in_progress" | "complete" | "cancelled" |
//             "interrupted",
//    "total_bytes": 52114 (0: unknown), "received_bytes": 52114,
//    "save_as": false,     a person asked where to save it (Save Link As…)
//    "page_url": "https://example.com/" (the tab's page, when known),
//    "path": "/where/it/goes.pdf" (once saved),
//    "error": "NETWORK_FAILED" (interrupted: Chrome's reason)}
//
// Later (not emitted yet): notifications the page shows, human checks.

#ifdef __cplusplus
}  // extern "C"
#endif

#endif  // AIRSIDE_PUBLIC_AIRFRAME_H_
