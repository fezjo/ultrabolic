# Hyprland live tests

The suite starts a **private nested Hyprland** and keeps it on a private
headless output of the host compositor. It never touches the user's monitors,
windows or plugin state. The nested compositor has a solid magenta background,
a 1280×720 output, no animations, no shadows and no startup notifications.

```bash
mise run test:live:hyprland
mise run test:live:monitor         # transform 1/2/3 + fractional scale subset
mise run test                      # unit + live
python3 ports/hyprland/tests/run.py --filter scale --keep
```

The nested window is moved to a private headless host output and focused back on
the user's window immediately. Tests do not take keyboard/pointer focus from
the master session.

`--keep` leaves the nested compositor running and prints its runtime,
`HYPRLAND_INSTANCE_SIGNATURE` and Wayland socket for debugging.

## What is covered

- config defaults and the `hyprctl ultrabolic config` output
- field scale at several x positions, exact drawn box from pixels
- no client reflow or real-geometry change while scaling
- grid present in full-screen and region captures; full/region agree exactly
- pointer coordinates inside the drawn box match the client's local pixels
- dead-area clicks fall through to the window behind
- top-level and nested popups open at the drawn anchor and do not resize the
  window; CSD geometry inset is covered
- Super+click with no movement changes nothing
- fast drag is the right size while held, not only after release
- the drawn content keeps a uniform scale at every band position: a 40 px grid
  across the monitor with exact brackets around both stash/focus horizons, so
  the middle, deep stash, horizons and side edges are all covered; windows
  parked 33-121 px past each side edge; and windows dragged 40-75% past the
  top/bottom edge at every position
- drawing the corner/edge of a scaled window resizes it, with the drawn edge
  tracking the pointer
- window capture (`ext-image-copy-capture`) returns the pristine 400×300
  client buffer, not the scaled on-screen box
- config file watch applies a new `ultrabolic.toml` without `hyprctl reload`
- `off` removes the grid and retiles; `on` restores both
- unload leaves the compositor alive and the window full-size with no grid

Artifacts and the nested log are written to `/tmp/ubt/` (`artifacts/`,
`hyprland.lua`, `hyprland.log`, client event logs).

## Host requirements

- a Wayland session with a `wl_compositor` v6 socket (nested Hyprland aborts on
  v5, e.g. Umbriel currently); the harness probes every `wayland-*` socket and
  picks a compatible one
- `Hyprland` matching the plugin headers, `grim`, `wayland-info`, `python3`
  with Pillow, and the host Hyprland `hyprctl` for headless-output and
  window-float control
- set `ULTRABOLIC_HOST_WAYLAND=/run/user/1000/wayland-1` to force the host socket

## Performance

```bash
mise run hypr:bench
python3 ports/hyprland/tests/bench.py --duration 8
```

The benchmark drives a continuously damaged test window and reports the nested
compositor CPU time and commit rate. The first scenario is the plugin
**unloaded**; the summary shows each loaded scenario's delta from it. A 15 s run
put the baseline at ~32% (the nested compositor + client), the grid at +0.4pp,
and scaled windows at -4pp (fewer pixels). Do not read the total as plugin cost.
Results are recorded in `ports/hyprland/TODO.md`.
