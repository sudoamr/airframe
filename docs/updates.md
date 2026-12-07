# Updates

Short notes on the lib / server / Desktop split (plan: `docs/architecture.md`).
**Assumed** lines are decisions made without asking you; say if one is wrong.

## Now

- Agents work one task at a time, each in its own **agent …** tab of the
  Tewaza session. Reports: `~/projects/tewaza/.agent/reports/`.
- Working: **02** design the C API, `public/tewaza.h`, plus a table mapping
  every API method to lib or server (`docs/lib-api.md`).

## Done

- Plan written: `docs/architecture.md`.
- **01** The app is **Tewaza Desktop**: `build/Tewaza Desktop.app`, Swift
  target `TewazaDesktop`; docs updated. Running now, connected.

## Assumed

- Found uncommitted terminal-view work (`tewaza view`: server.cc, tab_stream,
  view_main, cli) from another agent, idle for an hour. Committed it unchanged
  as a labelled WIP snapshot (2796ae9) so the split starts from a clean tree.
- Desktop keeps bundle id `dev.tewaza.app` so your settings carried over.
- Old macOS background-item records still point at `build/Tewaza.app`; left
  alone (they go stale; `sfltool resetbtm` would wipe all apps' records).
