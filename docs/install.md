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

## On Linux (x64)

The same line installs the server only, for the person running it, without
sudo:

1. Checks glibc against the release's `minimum_glibc`, and that `xz` is there.
2. Downloads and checks the tarball as on a Mac, and unpacks it into
   `~/.local/share/airside/Versions/<version>-<build>/airside/`, through a
   hidden `.partial` folder; then `Versions/Current` moves to it.
3. The first time, `airside server install`: a systemd user unit
   (`~/.config/systemd/user/airside.service`) that runs
   `Versions/Current/airside/airside server run`, started now. Without a
   systemd user session it says to run `airside server start`. If a server
   already runs for this user, it's left alone.
4. Links `~/.local/bin/airside` to `Versions/Current/airside/airside`, and
   adds `~/.local/bin` to the PATH as on a Mac.
5. Keeps `Current`, the running server's version and one more.

The data is in `~/.config/airside`. `--system` installs into `/opt/airside`
and links `/usr/local/bin/airside` with sudo, and sets up no unit.

## Updating: `airside update`

Each release carries this script: in `Airside Server.app/Contents/Resources/`
on a Mac, beside `airside` on Linux. `airside update` and `airside uninstall`
run it (`cli/main.cc`), so an update is the same code as an install.

```sh
airside update                    # the channel it was installed from (install.conf)
airside update --check [--json]   # only say whether there's a newer one
airside update --beta             # switch to the beta channel (and stay there)
airside update --version=0.1.2    # that version
airside uninstall [--keep-data]
```

`--check --json` prints one line, which Airside reads:

```json
{"installed": "0.1.1", "installed_build": 2, "available": "0.1.2", "build": 3,
 "channel": "beta", "update": true, "notes": "- …"}
```

**Tabs are never closed without asking.** The new version is installed
beside the running server's, which keeps running it with its tabs:

- On a Mac, Airside installs the new server and restarts it onto it once it
  has no tabs (`ServerInstall.swift`); until then the menu and Settings >
  Server offer Restart Server to Update. The script waits up to 30 s for
  that when there are no tabs.
- On Linux, the script restarts the server itself (`airside server stop`,
  then `start`, through the unit if there is one) when it has no tabs.
- With tabs open, it asks on the terminal whether to restart now. Without a
  terminal (Airside's Install, an agent) it doesn't, and says how.

**Airside** checks once a day (`airside update --check --json`, a minute
after launch if the last check is a day old) and on Check for Updates… (the
menu bar menu and Settings > General). A newer release shows as "Update
available (x.y.z)" with Install; it never installs by itself. Install runs
`airside update --version=<it>` on its own, with its output in
`<home>/update.log`: the script quits Airside, puts the new app in its place
and opens it again (`Updates.swift`).

## Test switches

For testing on a clean home, without touching the person's own Airside. With
`AIRSIDE_HOME` set, the script only updates the app its `install.conf`
names, and a first install needs `--app-dir`, so it never finds
`/Applications/Airside.app`:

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
