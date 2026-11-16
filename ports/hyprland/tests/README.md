# Hyprland live tests

The suite starts a **private nested Hyprland** and keeps it on a private
headless output of the host compositor. It does not touch the user's windows or
plugin state, but when the host is Hyprland it does add one headless output (and
therefore one workspace) to the host layout. The nested compositor has a solid
magenta background, a 1280×720 output, no animations, no shadows and no startup
notifications.

The private output is placed **below** the host layout, not to the right of it.
Hyprland auto-places new outputs in the horizontal row, where the field's side
stash ends at a real monitor edge: a stash drag could then continue onto the
test output's workspace, render at 1:1 there (no facing stash band) and never
reach the widget trigger. Moving the output out of the row keeps the user's
stash behaviour intact while the tests run.

```bash
mise run test:live:hyprland
mise run test:live:monitor         # transform 1/2/3 + fractional scale subset
mise run test                      # unit + live
python3 ports/hyprland/tests/run.py --filter scale --keep
```

The nested window is moved to the private headless host output and focus is
returned to the user's window immediately. Tests do not take keyboard/pointer
focus from the master session.

`--keep` leaves the nested compositor running and prints its runtime,
`HYPRLAND_INSTANCE_SIGNATURE` and Wayland socket for debugging.

A run that is killed without unwinding (`SIGKILL`, a hard `timeout`, a crashed
shell) cannot remove its output. The next `start()` removes every `UBT-<pid>`
host output whose process is gone, and `SIGTERM`/`SIGHUP` now unwind through the
normal cleanup path. If a phantom `UBT-*` monitor is visible on the host, it can
also be removed by hand:

```bash
hyprctl monitors | grep UBT          # find the output name
hyprctl output remove UBT-<pid>
```

## What is covered

- config defaults, file precedence (`config-precedence`), band ratios, and the
  `hyprctl ultrabolic config` output
- non-finite TOML floats and a malformed file keep the last good/default config
- field scale at several x positions, exact drawn box from pixels
- no client reflow or real-geometry change while scaling
- a drag grabbed off the drawn centre keeps that point under the pointer while
  the window scales
- grid present in full-screen and region captures; full/region agree exactly
- pointer coordinates inside the drawn box match the client's local pixels
- dead-area clicks fall through to the window behind
- top-level and nested popups open at the drawn anchor and do not resize the
  window; CSD geometry inset is covered; a menu opened from a right-stash
  window under `tiled_scope = focus` may cross the plugin's reserved band
  (the test popup requests the same constraint adjustments as real toolkits)
- a menu from a tiled window is drawn above a floating window; a right click in
  the floating window's real box but outside its drawn box opens the menu, and
  a click where the menu overlaps the floating window stays with the menu and
  keeps focus on the tiled owner
- Super+click with no movement changes nothing
- fast drag is the right size while held, not only after release
- a tiled window dragged with Super floats and follows the pointer by the same
  delta with the field off, on with `tiled_scope = full`, and on with
  `tiled_scope = focus`; Hyprland re-tiles it to the same slot on release in
  every configuration
- the drawn content keeps a uniform scale at every band position: a 40 px grid
  across the monitor with exact brackets around both stash/focus horizons, so
  the middle, deep stash, horizons and side edges are all covered; a real drag
  to each side edge pins the drawn box to the usable edge; direct placements
  ~180 px past each side edge keep the visible slice unstretched; and windows
  are dragged 40-75% past the top/bottom edge at every position
- drawing the corner/edge of a scaled window resizes it, with the drawn edge
  tracking the pointer; a single fast motion is checked as well as stepped
  drags
- window capture (`ext-image-copy-capture`) returns the pristine 400×300
  client buffer, not the scaled on-screen box
- config file watch applies a new `ultrabolic.toml` without `hyprctl reload`
- widget rules replace a stashed window with a card, keep it pinned and 1:1,
  grow it on hover, resize it from the config, snap an in-stash nudge back, swap
  it back under the pointer, and keep focus on rule removal
- `off` removes the grid, the reservation and retiles; `on` restores both
- a layer-shell bar stays at the monitor edge under `tiled_scope = focus`
- unload leaves the compositor alive, removes the plugin from `hyprctl plugin
  list`, and leaves the window full-size with no grid

Artifacts and the nested log are written under the session runtime's parent
(default `/tmp/ubt/`: `artifacts/`, `hyprland.lua`, `hyprland.log`, client event
logs). Set `ULTRABOLIC_TEST_RUNTIME` to use a different runtime directory; the
suites still serialize on one global host lock.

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

The benchmark drives a continuously animating client (`es2gears_wayland`, or
`foot` when that is unavailable) and reports the nested compositor's CPU time.
The first scenario is the plugin **unloaded**; the summary shows each loaded
scenario's delta from it. Rows cover the grid with and without scaling and
looping `borderangle` animations. Set `ULTRABOLIC_TEST_RUNTIME` to choose the
private runtime. Results are recorded in `ports/hyprland/TODO.md`.
