# Airside Server on Linux

The Linux build of Airside Server: the same library and API
(`docs/api.md`) on a machine with no display, for servers. Two executables
side by side: `airside` (the server and the CLI, as on a Mac) and
`airside-engine` (the lib and the server). `airside server run` execs
`airside-engine`: Chromium's allocator shim has to be in the executable, and
child processes start again from it. The server listens on
`$AIRSIDE_HOME/server.sock` (default `~/.config/airside/server.sock`); `airside`
finds it there. `airside server install` makes a systemd user unit
(`~/.config/systemd/user/airside.service`); for a start at boot rather than at
login, `loginctl enable-linger <user>`.

## Build (on the Mac)

The Linux build is cross-compiled on the Mac with the Mac's own toolchain
(clang targets x86-64 Linux; lld links it), into `out/Linux`:

```sh
.agent/build.sh Linux        # autoninja -C out/Linux airside, in the build tab
```

`out/Linux/args.gn` imports `//airside/build/args/linux.gn`. What the Mac
toolchain lacks, fetched once at the versions the tree pins:

* the Debian bullseye amd64 sysroot (`build/linux/sysroot_scripts/
  sysroots.json`) in `build/linux/debian_bullseye_amd64-sysroot`;
* clang's Linux runtime libraries (`lib/clang/<v>/lib/x86_64-unknown-linux-gnu`
  from the Linux_x64 package of the same `CLANG_REVISION`) in
  `third_party/llvm-build/Release+Asserts`.

`script/bump-chromium` keeps the sysroot and fetches the runtime again for
the new clang. The source layers are the Mac's, so OpenXR is off here
(`checkout_openxr = false`; patch 0017), as in every Linux build so far.
`.agent/build.sh Linux` builds the `airside` file (the CLI, and the engine
with it); `autoninja -C out/Linux airside:airside` also builds
`airside-view`, which the release ships.

A first build takes about 2½ hours on an M1 Pro; then only what changed.
ANGLE is linked into the binary (`use_static_angle`).

## Deploy

`.agent/linux-deploy.sh [user@host]` strips the binaries, copies them with
what they load beside them (`airframe.pak`, `airframe_locales/`, `icudtl.dat`,
`snapshot_blob.bin`, SwiftShader's Vulkan ICD, the tab viewer's `viewer/`)
to `/opt/airside`, and runs
`airside server run` as user `airside` under a system unit (`airside.service`, `KillMode=mixed` so
SIGTERM reaches the browser alone and it quits its children itself). The
socket only takes connections from that user.

The machine needs Google Chrome's runtime libraries (the `Depends:` of
`google-chrome-stable`'s .deb) and fonts. Widevine is Chrome's CDM: copy
`WidevineCdm/<version>/` from the .deb into `~/.config/airside/WidevineCdm/`.
It is registered by the content client, so the zygote loads it before its
sandbox, as Chrome does on Linux.

Drive it on the machine as that user (`runuser -u airside -- /opt/airside/
airside ls`). To watch and use a tab from a Mac, forward the socket to a
local port and open its viewer in a browser:

```sh
ssh -N -L 127.0.0.1:8729:/home/airside/.config/airside/server.sock root@host
open http://127.0.0.1:8729/viewer/<tab>
```

Without the system unit, `airside server start|stop|install` work as on a
Mac: `install` writes the user unit, enables it and links
`~/.local/bin/airside`; `systemctl --user` needs the user's manager (a login
session, or lingering).

## The relay for share links

The same `airside` binary is the relay for share links (docs/sharing.md):
`airside relay install` (as root) runs it as the system unit
`airside-relay.service` on ports 443 and 80, and `airside relay token` makes
a token for a Mac. It needs no engine, nothing beside it, and about 3 MB of
memory. On the test server the relay has the IPv6 address's 443 and 80
(`--https '[2a01:…::1]:443' --http '[2a01:…::1]:80'`), as Caddy has the
IPv4 address's; only Cloudflare reaches either (`live.airside.run`,
docs/sharing.md).

## What a page sees

The server has no display, GPU or person in front of it. What pages see is a
Linux desktop as Chrome shows it there, measured against Google Chrome on the
same machine where it can be:

* **Session:** a Wayland session (GNOME's and KDE's default; Chrome runs on
  Wayland natively since 140). Wayland gives clients no global coordinates,
  so the window is at 0,0 (`screenX`/`screenY` 0), and the whole screen is
  available (`availWidth/Height` = `width/height`).
* **Screen:** 1920×1080 at 1×, 24-bit (`screen_linux.h`; `AIRSIDE_SCREEN`).
* **Window:** Chrome's default size (`WindowSizer`), its frame 87 px tall
  (measured: Google Chrome 158's views UI).
* **Fonts:** fontconfig's, i.e. what is installed on the machine.
* **Voices:** Chrome's Google voices (no speech-dispatcher).
* **Web Share:** none (Blink has it off on Linux, as Chrome).
* **Hardware:** the machine's cores and memory (`navigator.hardware-
  Concurrency`, `deviceMemory`).
* **GPU:** none, so ANGLE on SwiftShader, as Google Chrome on the same
  machine (`ANGLE (Google, Vulkan 1.3.0 (SwiftShader Device (Subzero) …))`).
* **Bluetooth:** BlueZ over the system bus, as Chrome; no bus, no adapter.
* **Keyboard:** a US layout with AltGr (US International's third level).
  What the person types with Option on a Mac (é through a dead key, ç, —,
  €) comes with the right Alt held, as `AltGraph`.

## Measured

On a 4-vCPU, 8 GB KVM server (Debian 13), `airside server` as built since
the split (`.agent/fp-run-linux.sh`, three runs):

* fingerprint.com through a screened residential exit (Linux TCP/IP, so
  `os_mismatch` false): tampering false, ML score 0, anomaly 0, VPN and
  virtual machine false, bot not detected; suspect score 0, or 2 when the
  exit's IP is known as a proxy (`proxy` true: the exit, not the browser).
  Profiles on one machine share its hardware, so they share a visitor ID.
* The viewer from a Mac over ssh (320 ms round trip): the first message
  4.4 s after opening the page (wasm included), a key drawn 364 ms after
  it's pressed (the round trip plus about 40 ms). Stream test page, Skia
  against JPEG: scroll 34 KB/s against 990 KB/s, typing 3.7 against
  22 KB/s, animation 11 against 200 KB/s. Fonts (Noto, Liberation, CJK,
  color emoji) draw as on the server.
* Memory (the unit's cgroup): 130 MB with no tabs; 620 MB at most with a
  few (Wikipedia, the stream test page, fingerprint.com).
