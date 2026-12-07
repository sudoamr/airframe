# Updates

Short notes on the lib / server / Desktop split (plan: `docs/architecture.md`).
**Assumed** lines are decisions made without asking you; say if one is wrong.

## Now

- Agents work one task at a time, each in its own **agent …** tab of the
  Tewaza session. Reports: `~/projects/tewaza/.agent/reports/`.
- Working: **03** implement the app lifecycle part of `tewaza.h`
  (`tewaza_main` replaces the old entry point) + a tiny C test host.

## Done

- Plan written: `docs/architecture.md`.
- **01** The app is **Tewaza Desktop**: `build/Tewaza Desktop.app`, Swift
  target `TewazaDesktop`; docs updated. Running now, connected.
- **02** C API designed: `public/tewaza.h` (handles for app / profile / tab,
  one `tewaza_call` for agent tools, prompts as events + one answer call,
  person input, frame capture, parity queries). `docs/lib-api.md` maps every
  API method to lib or server.

## Assumed

- Found uncommitted terminal-view work (`tewaza view`: server.cc, tab_stream,
  view_main, cli) from another agent, idle for an hour. Committed it unchanged
  as a labelled WIP snapshot (2796ae9) so the split starts from a clean tree.
- Desktop keeps bundle id `dev.tewaza.app` so your settings carried over.
- Old macOS background-item records still point at `build/Tewaza.app`; left
  alone (they go stale; `sfltool resetbtm` would wipe all apps' records).
- Temporary profiles stay **on disk** (erased on close), not in-memory:
  incognito-style profiles are detectable.
- The lib still saves a profile's install in its folder; the server keeps
  proxies (the lib only applies them).
- Blocked pop-ups and permission bubbles count as prompts, so agents answer
  everything through one call.
- The person's first click/key in a viewer pauses the agent (as today).
