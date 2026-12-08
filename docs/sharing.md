# Share links: a tab on the person's phone, through their own relay

An agent gives the person a link that just works, on their phone or any
computer, to see and use one tab (to sign in, enter a code, pass a
challenge). It goes through the person's own server and hostname: no
Tailscale, no Cloudflare, no one else's service.

```text
phone ──HTTPS──▶ relay (a public machine)  ══ tunnel ══▶  Mac (Airside Server)
       TLS to the Mac's        routes by SNI,              TLS ends here, with
       own certificate         never decrypts              the hostname's key
```

## Setting it up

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
2. **The Mac:** paste the address and the token in Airside > Settings >
   Sharing, or `airside server relay --url <relay> --token <token>`. The
   hostname is the relay's name, or for an address its sslip.io name
   (`65-109-137-43.sslip.io`); `--hostname <name>` sets your own (point its
   DNS at the relay). The server connects, asks Let's Encrypt for the
   hostname's certificate, and links are ready (`airside server relay`
   says so).

## Using it

- `airside show "Sign in, then press Done" --link [--ttl 15m]`: a show and a
  link to its tab; prints the URL (the agent sends it to the user in the
  chat) and waits for Done, as `show`. The show's card in Airside has the
  link too, as a QR code.
- `airside share [<tab>] [--ttl 15m] [--uses 1]`, `share ls`, `share revoke
  <id>`.
- API: `share.create {tab, ttl?, uses?}`, `share.list`, `share.revoke`,
  `tab.show {…, link}`, `sharing.status`, `sharing.configure` (api.md,
  "Share links").

A link (`https://<hostname>/s/<token>`, 256 random bits) opens one tab,
live, with the page drawn by the tab viewer (docs/streaming.md) in a page
made for phones (`viewer/share.html`, `share.js`): fitted to the screen,
taps as clicks, drags as scrolls (with a fling), a keyboard button that
brings up the phone's keyboard, the page's dialogs, permission prompts and
`<select>` menus as sheets, back and reload, and Done. Opening it takes the
tab as Airside does (docs/api.md, "Who owns the tab"): the page follows the
phone's screen (at least Chrome's smallest window, scaled to fit), and the
agent waits.

It ends on Done (the show's Done too, and the agent gets the page back), on
the show's dismissal, on `share.revoke`, at its expiry (15 minutes by
default), when the tab closes, or when the server stops. The browser that
was showing it says which.

**One browser.** The first browser to open a link gets a cookie for it
(`Secure; HttpOnly; SameSite=Strict`, its path only) and is the only one
that can open it, its files or its stream after that; another gets "This
link was opened in another browser already". `uses: 2` lets a second
browser take it over (the first one's view ends).

## What the relay and the internet can see

- The relay holds no keys or certificates for the Mac's names. It reads the
  name in each TLS ClientHello (SNI) or HTTP Host header to choose the
  tunnel, then copies the bytes. HTTPS stays encrypted end to end, browser
  to Mac. Port 80 only carries ACME's http-01 challenges and redirects to
  HTTPS.
- **Only the share pages are reachable.** The Mac's share listener is a
  second HTTP server fed by the tunnel alone (it listens on nothing). It
  serves `/s/<token>`, `/s/<token>/<one of the page's files>` and the
  WebSocket `/s/<token>/stream` (with the page's own Origin), and 404 for
  every other path: the API, `/events`, `/viewer`, `/stream/<tab>`, other
  tabs, downloads, thumbnails. The link's stream is the tab's `/stream`
  with less: its `rpc` reaches only the tab's prompts (`tab.dialog`,
  `tab.permission`, `tab.menu`, on that tab; anything else is `forbidden`),
  the toolbar can't go to an address, and it is a client of its own
  ("Shared link on <address>").
- Pages are `no-store`, `no-referrer`, framed by no one, with a strict
  Content-Security-Policy.

## The tunnel

`relay/protocol.h` has the details. The Mac's server opens one TCP
connection to the relay's HTTPS port; instead of a ClientHello it sends a
line, so one port serves both:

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
the plain C++ `relay::TunnelClient`). Each stream becomes one end of a
socket pair; the other end goes to the share listener (`server.cc`,
`share_socket.cc`), where TLS is done with the hostname's certificate (or
not, for port 80) before `net::HttpServer` sees it.

The relay (`cli/relay_server.cc`) is a mode of the small `airside` binary:
plain C++ and POSIX, one thread, one `poll()` loop, no engine, no //base, no
BoringSSL (`relay/` is shared with the server).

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
  frame). Killing the relay (systemd restarts it) or the Mac's connection:
  the Mac is back in 2–3 s.
- The certificate (Let's Encrypt, staging, then production for the final
  check) came in under half a minute each, through the relay.

## Limits

- No HTTP/2 on the share listener (`net::HttpServer`), and one stream per
  view, as `/stream`.
- The phone's keyboard comes from the keyboard button, not from tapping a
  field (the stream doesn't say what has focus). Mobile keyboards' text
  arrives through `beforeinput` and composition; checked with desktop
  Chrome's touch emulation, not on a real phone.
- A file chooser can't be answered from a link (the files would be the
  phone's).
- Links live in the server's memory: a restart ends them.
