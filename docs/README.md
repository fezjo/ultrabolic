# Documentation

The repository has four kinds of documents. Keep each kind in its place; do not
mix a status report into a specification.

## Design (what must be true)

- [requirements.md](design/requirements.md) — implementation-neutral behaviour
  spec and acceptance checklist. **Source of truth.**
- [interaction-edge-cases.md](design/interaction-edge-cases.md) — the common
  failure modes for every port: press/threshold/release, tiled drags, focus
  damage, popup anchors, turning the field off.
- [hyprland-input-spike.md](design/hyprland-input-spike.md) — why a plugin can
  drive input at all in Hyprland.
- [porting-architecture.md](design/porting-architecture.md) — the architecture
  every port should share, capability matrix, scenarios, gotchas and a
  step-by-step checklist for a new compositor.

## Development (how to work)

- [debugging-interaction-bugs.md](development/debugging-interaction-bugs.md) —
  reproduce first; coordinate invariants; the first-pixel drag case study.
- [testing.md](development/testing.md) — test layers, the shared harness and the
  per-port suites.

## Status (what is happening now)

Status lives with each port:

- Hyprland: [`ports/hyprland/PLAN.md`](../ports/hyprland/PLAN.md) and
  [`ports/hyprland/TODO.md`](../ports/hyprland/TODO.md)
- KDE/KWin: [`ports/kde/TODO.md`](../ports/kde/TODO.md)
- Umbriel: [`ports/umbriel/TODO.md`](../ports/umbriel/TODO.md)

[`status/README.md`](status/README.md) is the index; it intentionally does not
duplicate the per-port lists.

## Reference and prototype

- [reference/README.md](reference/README.md) — what the talk demo does and the
  KDE-thread objections.
- [prototype/scale-field.html](prototype/scale-field.html) — interactive browser
  reference for the field, grid and drag highlighting.

## Port documentation

Each implementation owns its build/run notes next to its code:

- `ports/hyprland/README.md`
- `ports/kde/README.md`
- `ports/umbriel/README.md`

## Rules

- Requirements and edge cases are shared; do not fork them per port.
- A port README describes that port only (build, commands, known limits).
- Status files are allowed to be messy and current; move settled decisions into
  design docs.
- Every interaction bug that needs a live repro must add its trace/lesson to
  `development/debugging-interaction-bugs.md`.
