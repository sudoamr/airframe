# Share links: a tab on the person's phone, through their own relay

An agent gives the person a link that just works, on their phone or any
computer, to see and use one tab (to sign in, enter a code, pass a
challenge). It goes through the person's own relay and hostname, and,
for the project's relay (`https://live.airside.run/s/…`), through Cloudflare, so the
relay's machine stays hidden.

```text
phone ──HTTPS──▶ Cloudflare ──HTTPS──▶ relay (the VPS) ══ tunnel ══▶ Mac (Airside Server)
     Cloudflare's     its edge:     TLS to the Mac's   routes by SNI,    TLS ends here, with
     certificate      decrypts      certificate        never decrypts    the hostname's key
                                                       ▲
     Mac ──wss://live.airside.run/.tunnel──▶ Cloudflare ──WebSocket, port 80──┘
```

A relay can also be used directly (no Cloudflare): the phone's TLS then
goes to the Mac itself, end to end. Both are below.

## Setting it up

(For people: https://airside.run/docs/sharing, from the site repo's
`docs/sharing/index.html`. Keep the two in step.)

1. **The relay**, on a public Linux machine (as root):

   ```sh
   airside relay install                 # a system service on 443 and 80
   airside relay token                   # prints ar1.<id>.<secret>
   ```

   `install` makes the user `airside-relay`, the unit
   `/etc/systemd/system/airside-relay.service` (only `CAP_NET_BIND_SERVICE`,
   `ProtectSystem=strict`, `MemoryMax=128M`) and its home
   `/var/lib/airside-relay` (0700: `relay.json` with the tokens, 0600, and
   `status.json`). `--https`/`--http` choose addresses (`443`,
   `1.2.3.4:443`, `[2001:db8::1]:443`): on a machine whose IPv4 ports are
   taken by a web server, the relay can have its IPv6 address alone.
   `relay token --host <name>` limits a token to names; `relay token ls`,
   `relay token rm <id>`, `relay status`, `relay uninstall`.
2. **Behind Cloudflare** (as in the project setup): a **proxied** DNS record for the
   links' name pointing at the relay (`live.airside.run` AAAA, so Cloudflare
   reaches it over IPv6 while phones use either), SSL **Full (strict)**,
   and a Configuration Rule sending `/.tunnel` on that name to the origin's
   port 80 (SSL: Flexible), where the relay takes the Mac's tunnel as a
   WebSocket. The relay's ports take only Cloudflare's addresses (the
   VPS's `cloudflare-origin-update`, in the site repo's `server/`). Below,
   "Behind Cloudflare".
3. **The Mac:** paste the address and the token in Airside > Settings >
   Sharing, or `airside server relay --url <relay> --token <token>`.
   `<relay>` is `wss://<name>` for a relay behind Cloudflare (the tunnel
   goes to `wss://<name>/.tunnel`; another path can follow the name), or
   the relay's `host[:port]` to reach it directly (443). The hostname is the
   relay's name; `--hostname <name>` sets another (point its DNS at the
   relay); a relay given as an address needs one. The server connects,
   asks Let's Encrypt for the hostname's certificate, and links are ready
   (`airside server relay` says so).

## Using it

- `airside show "Sign in, then press Done" -t <id> --link [--ttl 15m]`: a show and a
  link to its tab; prints the URL (the agent sends it to the user in the
  chat) and waits for Done, as `show`. The show's card in Airside has the
  link too, as a QR code.
- `airside share -t <id> [--ttl 15m] [--uses 1]`, `share ls`, `share revoke
  <id>`.
- API: `share.create {tab, ttl?, uses?}`, `share.list`, `share.revoke`,
  `tab.show {…, link}`, `sharing.status`, `sharing.configure` (api.md,
  "Share links").

A link (`https://<hostname>/s/<token>`, 256 random bits) opens one tab,
live, with the page drawn by the tab viewer (docs/streaming.md) in a page
made for phones (`viewer/share.html`, `share.js`): fitted to the screen,
taps as clicks, drags as scrolls (with a fling), the phone's keyboard
(below), the page's dialogs, permission prompts and `<select>` menus as
sheets, back and reload, and Done. Opening it takes the
tab as Airside does (docs/api.md, "Who owns the tab"): the page follows the
phone's screen (at least Chrome's smallest window, scaled to fit), and the
agent waits.

It ends on Done (the show's Done too, and the agent gets the page back), on
the show's dismissal, on `share.revoke`, at its expiry (15 minutes by
default), when the tab closes, or when the server stops. The browser that
was showing it says which.

**The keyboard** comes up by itself when a tap focuses a field in the
page, with the keys that field wants (a password keyboard with no
suggestions for a password; email, number, tel and URL keyboards; the
page's `inputmode`, `enterkeyhint`, `autocapitalize`, `autocorrect` and
`spellcheck`), and goes when focus leaves it. The stream says which field
has focus and where (TabState's `focus`: what Chrome tells the OS's input
method, from patch 0016, never the field's value; the page can't tell).
Two hidden inputs on the phone take the keyboard in turn: a tap focuses
one at once with no keyboard (`inputmode=none`), in the tap's gesture;
when the stream says a field got focus, the other one, set up for that
field, takes focus, which brings the keyboard up with its keys. What the
keyboard does to the input goes to the page as the difference: Backspaces
for what went, then what came, a US key as a real key press and the rest
as typed by an input method. So autocorrect and swipe typing replacing
words, predictions, emoji (one Backspace each) and input methods
(Japanese: the kana show as they're typed, the conversion replaces them)
all work; Enter, arrows and a hardware keyboard's shortcuts go as keys.
With the keyboard up, the bar sits above it and the page moves up, on the
phone only, to keep the field in sight: the window the page sees doesn't
change. A field an agent or the page focuses doesn't bring the keyboard
up by itself; the ⌨︎ button does, for any field.

**One browser.** The first browser to open a link gets a cookie for it
(`Secure; HttpOnly; SameSite=Strict`, its path only) and is the only one
that can open it, its files or its stream after that; another gets "This
link was opened in another browser already". `uses: 2` lets a second
browser take it over (the first one's view ends).

## What the relay, Cloudflare and the internet can see

- **Cloudflare can see share-link traffic** (behind Cloudflare). It ends
  the phone's HTTPS at its edge, with its own certificate, and opens a
  second HTTPS connection to the Mac: the link, the page, the stream (the
  tab's drawing and what the person types into it) are plain at
  Cloudflare. That's the price of hiding the relay's address. A relay used
  directly has no such party: the phone's TLS ends at the Mac.
- **The relay holds no keys or certificates** for the Mac's names. It
  reads the name in each TLS ClientHello (SNI) or HTTP Host header to
  choose the tunnel, then copies the bytes: Cloudflare's connection to the
  origin is TLS to the Mac (SNI `live.airside.run`), so the relay sees only
  ciphertext, as before. Port 80 only carries ACME's http-01 challenges,
  redirects to HTTPS and the Macs' tunnels.
- **The relay's machine stays hidden** behind Cloudflare: its names are
  proxied (DNS answers Cloudflare's addresses), the Mac's tunnel goes to
  Cloudflare too, responses carry no address, and the machine's 80 and 443
  drop anything not from Cloudflare. (Names used before, in certificate
  logs, stay where they are.)
- **Everyone can reach it:** Cloudflare answers on IPv4 and IPv6 and
  reaches an IPv6-only relay itself. A link's client in Airside is labelled
  with the browser's address Cloudflare passes on (`CF-Connecting-IP`).
- **Only the share pages are reachable.** The Mac's share listener is a
  second HTTP server fed by the tunnel alone (it listens on nothing). It
  serves `/s/<token>` and the WebSocket `/s/<token>/stream` (with the
  page's own Origin), the page's code at `/s/static/<hash>/<file>` (the
  viewer's scripts and Skia's wasm: the same for every link and every
  server, public, so they need no link), and 404 for every other path: the API, `/events`, `/viewer`, `/stream/<tab>`, other
  tabs, downloads, thumbnails. The link's stream is the tab's `/stream`
  with less: its `rpc` reaches only the tab's prompts (`tab.dialog`,
  `tab.permission`, `tab.menu`, on that tab; anything else is `forbidden`),
  the toolbar can't go to an address, and it is a client of its own
  ("Shared link on <address>").
- Pages are `no-store, no-transform` (so Cloudflare adds nothing: it
  otherwise puts its analytics beacon in, with the page's nonce),
  `no-referrer`, framed by no one, with a strict Content-Security-Policy
  (one inline script, with a nonce). The code under
  `/s/static/` has its content's hash in its URL and is cached for good
  (`immutable`); a hash that isn't the server's current one is 404.

## The tunnel

`relay/protocol.h` has the details. The Mac's server opens one connection
to the relay: directly, one TCP connection to the relay's HTTPS port that
starts with a line instead of a ClientHello, so one port serves both;
behind Cloudflare, a WebSocket to `wss://<name>/.tunnel` (`relay/websocket.h`)
that Cloudflare hands to the relay's port 80, where the same bytes go in
binary messages. Then:

```text
mac   → relay   AIRSIDE-RELAY 1 <token id> <mac nonce>
relay → mac     OK <relay nonce> <relay proof>
mac   → relay   <mac proof> <hostnames>
relay → mac     OK
```

The proofs are HMAC-SHA256 of both nonces (and the hostnames) with the
token's secret: the secret never crosses the wire, and each side knows the
other has it. A token may serve only its hostnames, if it has a list; the
newest tunnel for a name wins (a Mac reconnecting replaces its old one).

Then frames: type, stream, length, payload, and a 16-byte HMAC with a key
per direction and a counter, so no one on the path can forge, change,
replay or drop a frame (and so take over a hostname, or answer ACME for
it). The relay opens a stream for each browser connection (with its
address); data, window updates (256 KB of credit per stream, so a slow
phone never stalls the others or fills the relay), FIN, reset, and pings
(every 20 s; a tunnel quiet for 50 s on the Mac, 70 s on the relay, is
dropped). The Mac reconnects by itself, waiting 1, 2, 4… s, at most a
minute (with some jitter), or a minute after the relay refused it.

On the Mac, the tunnel runs on a thread of its own (`server/relay_link.cc`,
the plain C++ `relay::TunnelClient`); for `wss://` its TLS comes from
Chromium's net on another (`server/tls_dialer.cc`: the browser's
certificate checks, no proxy), as a socket pair. Each stream becomes one end of a
socket pair; the other end goes to the share listener (`server.cc`,
`share_socket.cc`), where TLS is done with the hostname's certificate (or
not, for port 80) before `net::HttpServer` sees it.

The relay (`cli/relay_server.cc`) is a mode of the small `airside` binary:
plain C++ and POSIX, one thread, one `poll()` loop, no engine, no //base, no
BoringSSL (`relay/` is shared with the server).

## Behind Cloudflare

The project zone `airside.run` (task 52):

- `live.airside.run` AAAA → the VPS's IPv6 address, **proxied**; so is
  `*.live.airside.run` (other Macs, each `<name>.live.airside.run`, with
  its own token and certificate; Cloudflare's free certificate covers
  `*.airside.run` only, so those names need Advanced Certificate Manager
  before browsers can open them). No record names the VPS unproxied.
- SSL Full (strict): Cloudflare checks the Mac's Let's Encrypt certificate.
- Configuration Rules (`http_config_settings`): `/.tunnel` on the live
  names goes to the origin over HTTP (SSL Flexible: the tunnel is
  authenticated frame by frame, and what it carries is TLS already); the
  live names get no Email Obfuscation, Rocket Loader or HTTPS rewrites.
- A Cache Rule caches `/s/static/` on the live names at the edge
  (Cloudflare doesn't cache `.wasm` by itself): the page's code, the same
  for everyone, comes from the nearest Cloudflare city. Links' pages and
  streams aren't cached (`no-store`).
- Let's Encrypt's http-01 goes through Cloudflare (it doesn't redirect
  `/.well-known/acme-challenge/` to HTTPS) to the relay's port 80.
- WebSockets: Cloudflare closes one that's quiet for about 100 s, and
  restarts its servers now and then. The tunnel pings every 20 s and
  reconnects; the link's page sends `{t: "ping"}` every 30 s (the server
  ignores it). The 100 MB limit is on request bodies, not WebSocket
  messages (the tunnel's are at most 16 KB, the stream's first frame about
  1 MB).

## The certificate

The server gets it itself (`server/acme.cc`): an ACME account (an ECDSA
key, `<home>/sharing/account-<ca>.pem`), an order for the hostname, the
http-01 challenge answered on the tunnel's port-80 streams, a new ECDSA key
and CSR, and the chain. Its own `URLRequestContext` (no profile's network,
cookies or proxy). `<home>/sharing` (0700) keeps `settings.json` (with the
relay token), `certificate.pem`, `certificate-key.pem` and
`certificate.json`, all 0600. It is renewed 30 days before it ends (checked
twice a day and when the relay connects); a failure is tried again after an
hour (Let's Encrypt allows five failed validations an hour), or at once with
Renew (`sharing.renew`). `--staging` (Settings: Test certificates) uses
Let's Encrypt's staging CA, which browsers don't trust, for trying a relay
out without its rate limits.

## Measured (task 45)

The relay on the 4-vCPU Debian server (`airside.service` beside it, Caddy on
its IPv4 80 and 443, so the relay has the IPv6 address); the Mac
about 250 ms away; the "phone" Chrome for Testing on the Mac, emulating a
390×844 touch screen at 3×.

- **Idle** (the Mac's tunnel connected): 2.9 MB resident, 0.8 MB in its
  cgroup, 7 ms of CPU a minute, the pings' 6 bytes a second.
- **A 2-minute share** (Wikipedia, opened, then scrolled 65 times and typed
  into): 1.2 s of CPU over the 2½ minutes (under 1% of one core), at most
  3.1 MB resident, 4.9 MB through the tunnel both ways, of it 3.4 MB the
  page's first load (its files, WebAssembly Skia and first frame) and
  11.6 KB/s the tab's stream while used.
- A link opens in about 2 s (the page, 1.1 MB of WebAssembly, the first
  frame; task 46 measured it to the first frame drawn: "The first load",
  below). Killing the relay (systemd restarts it) or the Mac's connection:
  the Mac is back in 2–3 s.
- The certificate (Let's Encrypt, staging, then production for the final
  check) came in under half a minute each, through the relay.

## The first load (task 46)

A link's first load had the page, its scripts (uncompressed), the
WebAssembly Skia (gzipped) and the tab's first frame, about 2.6 MB, each
file under the link's own path (never cached), and the stream opened only
once Skia had loaded. Over the remote relay (about 310 ms
there and back on each leg, so each new connection costs about 2 s of
handshakes before its first byte) the first frame took 11 to 16 s. Now:

- The scripts and the wasm come from `/s/static/<hash>/<file>`, brotli'd
  at build time (`build/viewer_files.py`, gzip for browsers without br):
  the wasm is 858 KB instead of 1.09 MB, the scripts 27 KB instead of
  101 KB. A browser keeps them: a second link loads none of them.
- The page (3 KB gzipped) preloads the wasm, and its inline script opens
  the stream at once; `viewer.js` takes it over and the first frame
  arrives while Skia downloads and compiles.
- The stream is gzipped (`hello` `compress: "gzip"`, 'Z' messages):
  Wikipedia's first frame (29 font subsets, 19 images, the draw commands)
  went from 1.40 MB to 0.75 MB. The images (0.55 MB of JPEG) are most of
  what's left.

| Kyoto on Wikipedia, phone emulated in Chrome | First frame | Bytes to it |
|---|---|---|
| Before, first visit | 11.5–16 s | 2.7 MB |
| Before, another link later | 10.6–11.6 s | 2.6 MB |
| Now, first visit | 6.5–6.6 s | 1.7 MB |
| Now, another link later | 6.0–7.0 s | 0.76 MB |

What's left is mostly distance: the page's 2 s (TCP, TLS, request, each a
round trip over both legs), the stream's own connection (another 2 s,
started at once), and the frame at what a fresh TCP connection grows to
over 0.6 s round trips. A relay nearer the person and the Mac, or a larger
tunnel window than 256 KB, are what would cut it further.

## Behind Cloudflare, measured (task 52)

The Mac was 40 ms from the local Cloudflare edges; the remote
relay was 1.6 ms from Cloudflare there. The "phone" is
Chrome for Testing as above (through a local proxy on this Mac, which
adds little).

- A link's page: 0.7 s to its first byte when Cloudflare has a connection
  to the Mac open, 2.1 s when it opens one (TCP to the relay, TLS through
  the tunnel back to the Mac, then the request: about 0.55 s a round trip).
- The page's code from Cloudflare's cache: the 860 KB wasm in 0.36 s
  instead of 3.7 s from the Mac.
- First frame drawn (Kyoto on Wikipedia): 5.0–5.5 s, first visit or not
  (task 46, direct: 6.5 s and 6.0–7.0 s); 1.68 MB to it the first time,
  0.76 MB later.
- The tunnel through Cloudflare: back 3 s after its connection to the
  relay was killed, 6 s after the relay was (systemd restarts it in 2 s).
- A link left open, untouched, for 5 minutes still drew the next swipe.
- Let's Encrypt's production certificate for `live.airside.run`, through
  Cloudflare: 8 s.

## Limits

- No HTTP/2 on the share listener (`net::HttpServer`), and one stream per
  view, as `/stream`.
- The keyboard was checked in Chrome's touch emulation (typing, a
  replaced word, a swiped word, emoji, a Japanese composition, Backspace,
  Enter, each kind of field, the page moving up over a stand-in keyboard),
  not on a real phone. That iOS brings the keyboard up when focus moves
  from the tap's input to the field's (WebKit allows it while an input
  has focus) and that Android Chrome does on focus after a tap are how
  those browsers behave, not tested here. The page's `autocomplete`
  hints (`one-time-code`, saved passwords) don't reach the phone: they
  would offer the phone's own entries for the relay's hostname.
- A file chooser can't be answered from a link (the files would be the
  phone's).
- Links live in the server's memory: a restart ends them.
- When Cloudflare restarts a server or the tunnel drops, an open link's
  page says "Disconnected" (with Try again); the link still works if
  opened again in the same browser while it lasts.
