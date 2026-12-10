# Airside release notes

Newest first, one section per version (`## X.Y.Z`), a few short lines each
(one line per item, unwrapped: Airside shows them as they are):
script/release puts the section into `latest.json` as the release's notes,
for the installer and the updater to show.

## 0.1.3

- Chrome 159: the engine is Chromium 159.0.8154.58, and pages see Chrome 159 as they saw 158.

## 0.1.2

- `airside update` and `airside uninstall`. Airside checks for updates once a day (menu bar, Settings > General) and installs only when you say so.
- An update keeps your tabs: the server moves to the new version once they're closed.
- Linux: the installer sets up the server too, with a systemd user unit.
- Switching tabs is instant, Pause hands the page to you until you let the agent continue, and links open where they should.

## 0.1.1

- Runs on macOS 15 (Sequoia) and later, not only macOS 26.
- The installer: `curl -fsSL https://airside.run/install | sh`.

## 0.1.0

- First release: Airside, the Mac app, with Airside Server inside it, and the
  `airside` command for you and your agents.
- A Linux server (x64) for running tabs on a machine of your own.
