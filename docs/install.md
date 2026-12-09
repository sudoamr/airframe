# Installing Airside

```sh
curl -fsSL https://airside.run/install | sh
```

`install/install.sh` is that script: POSIX sh, only what a fresh Mac has
(curl, LibreSSL's `openssl`, `security`, `codesign`). It's served as
`https://airside.run/install` (no-cache).

## What it does on a Mac

1. Refuses Intel Macs (it asks the hardware, so Rosetta doesn't fool it),
   and Linux other than x64.
2. Reads the channel file (`releases/latest.json`, or `beta.json` with
   `--beta`; `--version=X.Y.Z` names one), then that version's
   `release.json`, **checked against our key** (embedded; it's
   `release-key.pub`). Everything else comes from that signed file.
3. Refuses a Mac older than its `minimum_macos`.
4. Downloads the tarball with curl (so it isn't quarantined) and checks
   its size, SHA-256 and signature.
5. Signs the app with the Mac's own **"Airside Local Signing"** identity,
   inner code first. It makes the identity if it's missing, the same way
   `app/scripts/signing.sh` does: a keychain of its own, its password in the
   login keychain, no prompts. A Mac that already has one (from task
   47) keeps it, so macOS sees the same app.
6. Puts it in `/Applications` (or `~/Applications` without write access
   there; `--system` uses sudo instead; `--app-dir=DIR` elsewhere). A
   running Airside is quit first and opened again after; its tabs live in
   the server and stay.
7. Opens Airside, which installs the server (`Server/Versions/Current`),
   links `~/.local/bin/airside` and installs the agent skill. The script
   waits until `Current` is the new server.
8. Adds `~/.local/bin` to the PATH in the shell's rc file if it isn't
   there (one line, marked "added by Airside's installer").
9. Says what it did, the prompts macOS may show once, and how to undo it.

It remembers the channel, the app's place and the rc file in
`<server home>/install.conf`.

Running it again updates (or says it's up to date; `--force` reinstalls).
It never goes back to an older build unless forced.

`sh -s -- uninstall [--keep-data] [--yes]` removes the app, the server, its
login item, the link, the skill, the PATH line and (unless `--keep-data`)
the data. It asks before removing the signing identity, and keeps it with
`--yes`.

## Test switches

For testing on a clean home, without touching the person's own Airside:

```sh
HOME=/tmp/t/home \
AIRSIDE_HOME="/tmp/t/home/Library/Application Support/Airside" \
AIRSIDE_USER_HOME=/tmp/t/home \
AIRSIDE_LOGIN_KEYCHAIN=/tmp/t/home/Library/Keychains/login-test.keychain-db \
AIRSIDE_INSTALL_BUNDLE_ID=run.airside.app.test \
sh install/install.sh --app-dir=/tmp/t/Applications
```

- `AIRSIDE_LOGIN_KEYCHAIN`: where the signing keychain's password goes
  (make it first: `HOME=… security create-keychain -p x <path>`). Without
  it a clean `HOME` has no login keychain, and the real one already holds
  "Airside Local Signing".
- `AIRSIDE_INSTALL_BUNDLE_ID`: another bundle id, so the test app's
  settings don't land in `run.airside.app`. Delete its defaults after.
- `AIRSIDE_HOME`, `AIRSIDE_USER_HOME`: passed to Airside (`open --env`).
- `AIRSIDE_RELEASES`: another releases URL (`file://` works).

## Publish it

```sh
rsync -rlt install/install.sh airside-release@release.example.invalid:
```

(`release.example.invalid` is a VPS alias in `~/.ssh/config`; the key may only rsync into
`/srv/airside.run`.) Check it with `curl -fsSL https://airside.run/install |
head`.

If the release key ever changes, the key in the script changes with it.

## Not yet

`airside update` / `airside uninstall` (the CLI running this script from
inside the release), Airside's "Check for Updates…", and the Linux install
(the script has a first version of it, untested) are task 54's next steps.
