# Releases

Airside ships without an Apple Developer account: no Developer ID, no
notarization. People install it from the command line (`curl -fsSL
https://airside.run/install | sh`), which signs the app on their Mac with a
local identity. Releases are built on a release laptop and uploaded by hand to
airside.run (the VPS behind Cloudflare; the site repo's `server/README.md`).

One release is one version for everything: Airside.app, the server inside
it, the `airside` command and the Linux server.

## The version

`AIRSIDE_VERSION` holds it, `0.1.0` and a build number:

```sh
version="0.1.0"
build=1
```

`BUILD.gn` reads it into `airside version` ("airside 0.1.0 (build 1)"),
`server.version` and `server.json` (`{"version", "build", "api"}`), and the
bundles' Info.plists (`CFBundleShortVersionString` 0.1.0, `CFBundleVersion`
1). The app's `scripts/build-app.sh` reads it for Airside.app, which shows it
in Settings > General ("Version 0.1.0 (1)"). Airside still installs the server
as `Versions/<version>-<hash of the build>`, so two builds of one version
never share a folder; Settings > Server shows the human version.

```sh
script/bump-version           # 0.1.0 (1) -> 0.1.1 (2)
script/bump-version minor     # -> 0.2.0; also major, build (same version), or X.Y.Z
```

It also starts the version's section in `RELEASE_NOTES.md`. Write a few short
lines there (they become latest.json's `notes`), then commit both files.

## Once: the release key

Every file is signed with our own key, so the installer and the updater can
check what they download. It's ECDSA P-256, because the `openssl` every Mac
has (LibreSSL) verifies it and has no Ed25519; Linux's OpenSSL does too.

```sh
script/release key     # makes it, or prints where it is and its public key
```

- `~/.airside-release/release-key.pem`: the private key (0600, in a 0700
  folder), encrypted. **Never in a repo.**
- Its passphrase: in the login keychain, item "Airside Release Key", account
  `release`. `/usr/bin/security` reads it without asking.
- `release-key.pub` (this repo): the public key. The installer and the
  updater embed it.

**Back it up** (both halves), somewhere that isn't this laptop, e.g. 1Password:

```sh
cat ~/.airside-release/release-key.pem
security find-generic-password -s "Airside Release Key" -a release -w
```

To restore: put the file back (0600) and the passphrase back with
`security add-generic-password -s "Airside Release Key" -a release -w <passphrase>`.

If the key is ever lost or leaked, installed copies can't trust a new one by
themselves: make a new key (move `~/.airside-release` away and run
`script/release key`), commit the new `release-key.pub`, ship a release
signed with the new key, and tell people to install again with the
`curl | sh` line.

## Cut a release

```sh
script/bump-version            # then write the notes, commit
script/release --dry-run       # everything but the upload; shows what it would do
script/release upload          # uploads what --dry-run cut
```

(`script/release --upload` does both in one go; `script/release` alone cuts
without showing the upload.)

The cut stops at the first problem:

1. **The key** opens with the keychain's passphrase and matches
   `release-key.pub`.
2. **Clean repos:** `src/airside`, `src` (on branch `airside`) and `app` have
   nothing uncommitted. A release is built from commits only.
3. **A new version:** no tag `v<version>` yet, newer than what
   `latest.json` and `beta.json` name, and with notes in `RELEASE_NOTES.md`.
4. **Builds:** `autoninja -C out/Release airside:airside` and
   `autoninja -C out/Linux airside:airside` (out/Release must be the
   `release.gn` profile, out/Linux `linux.gn`).
5. **Tests:** `out/Release/airside-cli-tests` and the app's `swift test`.
6. **macOS:** `AIRSIDE_SIGN=adhoc scripts/build-app.sh --out …`, then
   `Airside-<v>-macos-arm64.tar.xz`. The app is signed ad-hoc, not with this
   Mac's "Airside Local Signing" identity: the installer signs it again with
   each Mac's own one. `.tar.xz` because macOS's own `tar` unpacks it (it
   has no zstd). No AppleDouble files or extended attributes.
7. **Linux:** `airside-<v>-linux-x64.tar.xz`, a folder `airside/` with what
   `.agent/linux-deploy.sh` ships (`airside`, `airside-engine`,
   `airside-view`, the paks, ICU, the V8 snapshot, SwiftShader, the locales,
   the viewer, `install.sh`, `credits.html`), stripped.
8. **Audit** of both trees (below).
9. **Signing:** a `.sig` for each tarball, `SHA256SUMS` and `release.json`.
10. **Verify** the result with stock tools, as a user's machine would.

Out comes `src/out/Dist/<version>/`:

| File | What |
|---|---|
| `Airside-0.1.0-macos-arm64.tar.xz` | `Airside.app` (74 MB; 349 MB unpacked) |
| `airside-0.1.0-linux-x64.tar.xz` | `airside/` (80 MB; 295 MB unpacked) |
| `SHA256SUMS` | both tarballs (`shasum -a 256` / `sha256sum` format) |
| `release.json` | the release (below) |
| `*.sig` | DER ECDSA signatures over SHA-256, one per file |

and `src/out/Dist/<version>.commits` (not uploaded): the three repos'
commits, for the tag.

A cut takes about 5 minutes when the builds are up to date, mostly `xz -9`.

## Check it

```sh
script/release verify [src/out/Dist/0.1.0]
```

or by hand, with only what a fresh Mac has (on Linux, `sha256sum -c`):

```sh
openssl dgst -sha256 -verify release-key.pub -signature SHA256SUMS.sig SHA256SUMS
shasum -a 256 -c SHA256SUMS
openssl dgst -sha256 -verify release-key.pub \
  -signature Airside-0.1.0-macos-arm64.tar.xz.sig Airside-0.1.0-macos-arm64.tar.xz
```

And try it:

```sh
mkdir /tmp/try && tar -xJf Airside-0.1.0-macos-arm64.tar.xz -C /tmp/try
"/tmp/try/Airside.app/Contents/Helpers/Airside Server.airside/Contents/MacOS/airside" version
```

## Upload

`script/release upload [--beta]` (or `--dry-run` to only show it):

1. Checks the cut again (signatures, sums).
2. Copies `<version>/` to the server's `releases/<version>/`. Nothing names
   it yet, so nobody sees a half-uploaded release. Then it compares the files
   there with the cut, by content.
3. **The switch, last:** writes `releases/latest.json` (and `beta.json`; with
   `--beta`, only `beta.json`). rsync writes each to a temporary name and
   renames it, so a client reads the old file or the new one.
4. Tags `v<version>` in `src/airside`, with the three repos' commits in its
   message. Push it with the branch.

The upload goes over SSH as `airside-release`, whose key may only rsync into
`/srv/airside.run` (rrsync: no shell). It's `airside-release@release.example.invalid`, an example
using a VPS alias in `~/.ssh/config`. To use something else, set
`AIRSIDE_RELEASE_SSH`, `AIRSIDE_RELEASE_DIR` and `AIRSIDE_RELEASE_URL`, or
put them in `~/.airside-release/config`.

**Two versions stay on the server.** Whenever `latest.json` changes, the
server's `airside-releases-prune` keeps the version it names and the newest
other one, and deletes the rest.

A version is **never re-uploaded with other files**: Cloudflare and browsers
cache `releases/<version>/*` as immutable for a year. `upload` refuses if the
server has different files under that version. Bump the version instead.
Uploading the same cut again (after a broken connection) is fine.

## latest.json

`https://airside.run/releases/latest.json` (the `stable` channel) and
`beta.json` (`beta`) say what to install. They're served `no-cache`, so
Cloudflare checks the origin every time.

```json
{
  "channel": "stable",
  "version": "0.1.0",
  "build": 1,
  "date": "2026-12-09T09:35:05Z",
  "notes": "- First release: …",
  "minimum_macos": "26.0",
  "platforms": {
    "macos-arm64": {
      "file": "Airside-0.1.0-macos-arm64.tar.xz",
      "url": "https://airside.run/releases/0.1.0/Airside-0.1.0-macos-arm64.tar.xz",
      "size": 74113560,
      "sha256": "…",
      "signature": "MEQCI…"
    },
    "linux-x64": {
      "file": "airside-0.1.0-linux-x64.tar.xz",
      "url": "…",
      "size": 79797020,
      "sha256": "…",
      "signature": "MEYCI…",
      "minimum_glibc": "2.25"
    }
  }
}
```

- It's `releases/<version>/release.json` with the channel added.
  `release.json.sig` signs that file, for anyone who wants the notes signed.
- `signature` is the base64 of the tarball's `.sig`.
- A stable release also writes `beta.json`, unless beta is already on a
  newer version, so beta never lags stable.
- `minimum_macos` is Airside.app's `LSMinimumSystemVersion`. `minimum_glibc`
  is the newest glibc symbol version the Linux binaries use.

What the installer and the updater do with it (task 54):

1. Read the channel file. Pick the platform, and refuse if the Mac is older
   than `minimum_macos`.
2. Download `url`, check `size` and `sha256`.
3. **Verify `signature` with the embedded `release-key.pub`**:
   `printf %s "$sig" | openssl base64 -d -A > f.sig` and
   `openssl dgst -sha256 -verify key.pub -signature f.sig file`.
   Don't install anything that fails this.
4. The updater only moves forward: it refuses a `version`/`build` older
   than what's installed. `latest.json` itself isn't signed, and this keeps
   someone who controls it from serving an old, validly signed release.

## Beta, promoting, rolling back

```sh
script/release --dry-run && script/release upload --beta   # beta.json only
script/release publish 0.1.1           # promote: latest.json -> 0.1.1
script/release publish 0.1.0           # roll back stable to 0.1.0 (still on the server)
script/release publish 0.1.1 --beta    # point beta.json somewhere
```

`publish` checks the version's `release.json` signature on the server
before writing the channel file.

## Yank a bad release

```sh
script/release yank 0.1.1
```

It points every channel that names 0.1.1 at the newest other version on the
server, then deletes `releases/0.1.1/`. Installed copies keep running 0.1.1
until the next update. Then:

1. Purge the edge, so nobody downloads it from a stale link:
   `cf cache purge --force -z airside.run --body '{"files":["https://airside.run/releases/0.1.1/Airside-0.1.1-macos-arm64.tar.xz", "…linux-x64.tar.xz"]}'`.
2. Fix it and release a **new** version (0.1.2). The `v0.1.1` tag stays: it
   marks the version as used.

## What a release must contain

- `install.sh` (for `airside update` and `airside uninstall`).
- `credits.html`, the licences: Chromium's about:credits made by its own
  `tools/licenses/licenses.py` (BUILD.gn `:airside_credits`, in our page,
  `app/credits.tmpl`), with `third_party/` here (Emscripten's runtime and
  musl, compiled into the viewer's WebAssembly). Chromium's licences ask for
  these notices to go with the binaries. Airside shows it in Settings >
  About > Acknowledgements; on Linux it's beside `airside`. When something
  new is bundled (a font, an image, a library outside Chromium), add its
  notice under `third_party/<name>/` (a `README.chromium` and its licence)
  and it's in the next build.

The cut fails if the Mac app lacks either, and the Linux tree copies both.

## What a release must not contain

The cut checks both trees and stops if it finds:

- dSYMs, the dev tools (Airframe Smoke, Airframe Stream Record, GlowTuner,
  `airside-skp-replay`, `airside-cli-tests`), `.DS_Store`, leftovers named
  `tewaza*`;
- a Widevine CDM. Airside never ships one. Like Chrome's component updater,
  the engine looks for the CDM the user's own browsers downloaded, in their
  standard places (`common/widevine_cdm.cc`): first `<home>/WidevineCdm`,
  then Google Chrome's, Chromium's, Dia's, Arc's, Brave's, Edge's and
  Helium's under `~/Library/Application Support` (on Linux,
  `~/.config/google-chrome` and `~/.config/chromium`). With none, there's no
  Widevine, and pages see that;
- this Mac's paths: any file naming `$HOME`, the workspace's parent directory or `.agent/`.
  SwiftPM's release binary used to keep its debug map (this Mac's source and
  object paths); `build-app.sh` strips it now.

What else was checked for 0.1.0, and is fine:

- No relay token, proxy password or profile: those live in the user's server
  home (`sharing/settings.json`, `secrets.json`, the keychain), never in the
  build. There's no default relay either: sharing is off until the user sets
  one up.
- Dev and test switches are opt-in and do nothing unless set:
  `--test-hooks` (Airside), `AIRSIDE_SERVER_APP`, `AIRSIDE_OLD_SERVER_APP`,
  `AIRSIDE_USER_HOME`, `AIRSIDE_TEST_BROWSER`, `AIRSIDE_SKP_CAPTURE`.
- The skill (`skill/airside`) names no machine.
