# Airside release notes

Newest first, one section per version (`## X.Y.Z`), a few short lines each:
script/release puts the section into `latest.json` as the release's notes,
for the installer and the updater to show.

## 0.1.1

- Runs on macOS 15 (Sequoia) and later, not only macOS 26.
- The installer: `curl -fsSL https://airside.run/install | sh`.

## 0.1.0

- First release: Airside, the Mac app, with Airside Server inside it, and the
  `airside` command for you and your agents.
- A Linux server (x64) for running tabs on a machine of your own.
