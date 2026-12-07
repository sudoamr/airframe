# tewaza on Linux

The Linux build of the tewaza server: the same library and API
(`docs/api.md`) on a machine with no display, for servers. Two executables
side by side: `tewaza` (the server and the CLI, as on a Mac) and
`tewaza-engine` (the lib and the server). `tewaza server run` execs
`tewaza-engine`: Chromium's allocator shim has to be in the executable, and
child processes start again from it. The server listens on
`$TEWAZA_HOME/server.sock` (default `~/.config/tewaza/server.sock`); `tewaza`
finds it there. `tewaza server install` makes a systemd user unit
(`~/.config/systemd/user/tewaza.service`); for a start at boot rather than at
login, `loginctl enable-linger <user>`.

## Build (on the Mac)

The Linux build is cross-compiled on the Mac with the Mac's own toolchain
(clang targets x86-64 Linux; lld links it), into `out/Linux`:

```sh
.agent/build.sh Linux        # autoninja -C out/Linux tewaza, in the build tab
```

`out/Linux/args.gn` imports `//tewaza/build/args/linux.gn`. What the Mac
toolchain lacks, fetched once at the versions the tree pins:

* the Debian bullseye amd64 sysroot (`build/linux/sysroot_scripts/
  sysroots.json`) in `build/linux/debian_bullseye_amd64-sysroot`;
* clang's Linux runtime libraries (`lib/clang/<v>/lib/x86_64-unknown-linux-gnu`
  from the Linux_x64 package of the same `CLANG_REVISION`) in
  `third_party/llvm-build/Release+Asserts`.

A first build takes about 2½ hours on an M1 Pro; then only what changed.
ANGLE is linked into the binary (`use_static_angle`).

## Deploy

`.agent/linux-deploy.sh [user@host]` strips the binaries, copies them with
what they load beside them (`tewaza.pak`, `tewaza_locales/`, `icudtl.dat`,
`snapshot_blob.bin`, SwiftShader's Vulkan ICD) to `/opt/tewaza`, and runs
`tewaza server run` as user `tewaza` under a system unit (`tewaza.service`, `KillMode=mixed` so
SIGTERM reaches the browser alone and it quits its children itself). The
socket only takes connections from that user.

The machine needs Google Chrome's runtime libraries (the `Depends:` of
`google-chrome-stable`'s .deb) and fonts. Widevine is Chrome's CDM: copy
`WidevineCdm/<version>/` from the .deb into `~/.config/tewaza/WidevineCdm/`.
It is registered by the content client, so the zygote loads it before its
sandbox, as Chrome does on Linux.

## What a page sees

The server has no display, GPU or person in front of it. What pages see is a
Linux desktop as Chrome shows it there, measured against Google Chrome on the
same machine where it can be:

* **Session:** a Wayland session (GNOME's and KDE's default; Chrome runs on
  Wayland natively since 140). Wayland gives clients no global coordinates,
  so the window is at 0,0 (`screenX`/`screenY` 0), and the whole screen is
  available (`availWidth/Height` = `width/height`).
* **Screen:** 1920×1080 at 1×, 24-bit (`screen_linux.h`; `TEWAZA_SCREEN`).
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

## Measured

fingerprint.com through a screened residential exit (Linux TCP/IP, so
`os_mismatch` false), on a 4-vCPU KVM server: suspect score 0, tampering
false, ML score 0, anomaly 0, VPN/proxy/virtual machine false, bot not
detected. Sessions on one machine share its hardware, so they share a
visitor ID.
