# Updates

Short notes on the lib / server / Desktop split (plan: `docs/architecture.md`).
**Assumed** lines are decisions made without asking you; say if one is wrong.

## Now

- Agents work one task at a time, each in its own **agent …** tab of the
  Tewaza session. Reports: `~/projects/tewaza/.agent/reports/`.
- Working: **01** rename Tewaza.app → Tewaza Desktop.

## Done

- Plan written: `docs/architecture.md`.

## Assumed

- Found uncommitted terminal-view work (`tewaza view`: server.cc, tab_stream,
  view_main, cli) from another agent, idle for an hour. Committed it unchanged
  as a labelled WIP snapshot (2796ae9) so the split starts from a clean tree.
