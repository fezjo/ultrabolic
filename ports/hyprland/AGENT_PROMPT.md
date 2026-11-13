# Hyprland port — agent orientation

Read these first, in order:

1. `docs/design/requirements.md` — behaviour spec and acceptance criteria.
2. `docs/design/interaction-edge-cases.md` — the press/threshold/release,
   tiled-drag, focus-damage and popup-anchor rules every port must handle.
3. `ports/hyprland/PLAN.md` — architecture, verified behaviour, dead ends.
4. `ports/hyprland/TODO.md` — current open bugs and tasks.
5. `ports/hyprland/README.md` — build/load/commands.
6. `ports/hyprland/tests/README.md` — unit and live test harness.

Before changing interaction code, read
`docs/development/debugging-interaction-bugs.md`. Reproduce the bug with a
minimal gesture and log the full state first; do not add another speculative
hotfix.

## Build and test

```bash
mise run hypr:build
mise run hypr:unit
mise run test:live:hyprland
mise run hypr:dev              # build + load a fresh plugin into the live session
```

Never load `ports/hyprland/build/ultrabolic.so` directly. `ports/hyprland/dev-run.sh`
copies each build to a fresh `/tmp` path because `dlclose` leaves a C++ plugin
with static TLS mapped. After every load, `hyprctl version` and
`hyprctl ultrabolic config` must answer.

## Where things live

- `ports/hyprland/src/` — plugin implementation.
- `ports/hyprland/tests/` — CTest math test, live harness, benchmark.
- `common/test-client/` — shared test-pattern client, virtual pointer and window
  capture.
- `common/config/config.toml` — shared config template.

The KWin and Umbriel ports are separate; do not modify them from this port.
