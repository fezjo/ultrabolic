# Umbriel port

Status: **implemented for the full field, compile-tested, and exercised in
nested and headless sessions.** The patch is
`0001-ultrabolic-layout-mode.patch`; the development helpers live in `dev/`.

## What the port does

- Adds `ultrabolic` as a layout mode next to `scrolling`, `dwindle`, `master`
  and `stacking` (`[layout] mode = "ultrabolic"`, workspace-set-layout keybinds,
  the layout cycle, and the keybind parser).
- Reuses the scrolling layout; ultrabolic differs in where the tiled area ends
  and in the field drawn around it.
- Draws the field as one cached Cairo texture per output, above the wallpaper
  and below the windows:
  - verticals at multiples of `CELL` in `A(x) = ∫ dx / s(x)`,
  - rows at `y = H/2 + k·CELL·s(x)`,
  - 4 logical-pixel row sampling, device-resolution strokes,
  - rebuilt only when the output size/scale or the field parameters change.
- Draws the move-drag row highlight in a second cached texture. The signed row
  band is `kc − span … kc + span`; the texture is cleared on release, and the
  scene's own damage covers the full band, including rows above the centre.
- Scales floating windows **without reconfiguring the client**:
  - the surface tree carries the field scale, including subsurfaces and the xdg
    geometry offset,
  - borders, title bar, shadow, blur, corner radii and chrome follow the same
    scale and centre,
  - the real geometry is untouched; `s = 1` takes the normal path exactly.
- Remaps pointer enter/motion into surface-local coordinates for scaled
  windows (subsurfaces included; popups are not scaled). Hit tests outside the
  drawn box fall through to whatever is behind.
- Preserves the grab point during a drag. The exact scale equilibrium is solved
  by bracketing/bisection and animated through a per-window override; the
  override drives render, input, clamp and damage. Only the left/right edges
  with a non-zero stash band are clamped, only while scaled, and only while the
  cursor stays on the output horizontally.
- Anchors popups to the drawn parent: the popup is not scaled, but it opens at
  the drawn anchor. Nested popups scale their offset from the parent popup.
- Remaps touch down/motion the same way as pointer events, and detects resize
  edges on the drawn border. Resizing a scaled window divides pointer travel by
  the field scale so the drawn edge follows the cursor.
- Damages both the previous and the new transformed box, so a shrinking or
  moving window leaves no stale border/content ghost.
- Implements switch-to-widget: ordered, case-insensitive app-id/title/process
  regular-expression rules; launch of the standalone widget; hide/unhide of the
  original without unmapping it; exclusion of the hidden original from hit
  tests, focus and focus cycling; the widget's drawn box pinned to the stash
  outer edge; the replaced client's PID passed to the widget; widget
  supervision; and restore when the widget is dragged back into the focus band,
  exits, is killed, or its rule is removed or disabled.

## Apply and build

```bash
git clone https://github.com/noctalia-dev/umbriel.git
cd umbriel
git apply /path/to/0001-ultrabolic-layout-mode.patch
meson setup build --buildtype=release
ninja -C build
```

Compiled against Umbriel `0c1f125` with wlroots 0.20.2. `nlohmann_json` is a
build dependency. If it is not installed, point `PKG_CONFIG_PATH` at a local
`.pc` shim and headers.

From the ultrabolic repository:

```bash
mise run umbriel:setup     # meson setup + build
mise run umbriel:build     # plain ninja
mise run umbriel:test      # unit tests
```

Set `UMBRIEL_DIR` to use a checkout other than `../umbriel`.

## Configuration

Precedence, highest first:

1. native Umbriel values — **empty for this port** (no native keys are registered),
2. `$XDG_CONFIG_HOME/umbriel/ultrabolic.toml`,
3. `$XDG_CONFIG_HOME/ultrabolic/config.toml`,
4. built-in defaults.

The Umbriel-specific file replaces the shared file; it is not merged. **No file
is created automatically.** `../examples/ultrabolic.toml` (in the Umbriel tree)
is the commented example and key reference. The active path is logged at
startup as `[ultrabolic] config …`.

The file is re-read when its mtime changes and when the Umbriel config is
reloaded. A malformed file logs the parse error and keeps the last good values.

Minimal config:

```toml
[layout]
mode = "ultrabolic"
```

With none of the optional keys, the defaults are a 2/3 centre band, a 1/3 right
stash, `edge_scale = 1/9`, `grid.mode = "highlight"`, and
`tiled_scope = "full"`.

Switch-to-widget is opt-in:

```toml
[widgets]
enabled = true
edge_threshold = 24

[[widgets.rules]]
match_app_id  = "foot"
match_title   = ""
match_process = ""        # kernel comm name, pkill-style and 15 characters
widget        = "python3 /path/to/ultrabolic/widgets/terminal/terminal_widget.py"
width         = 320
height        = 200
```

Patterns are regular expressions matched case-insensitively. Rules are ordered;
the first match wins, and an empty pattern matches everything. The widget is an
ordinary client placed in the slot with its drawn outer edge pinned to the
monitor edge. The original stays mapped and is restored by dragging the widget
into the focus band, by the widget exiting, or by removing/disabling the rule.

The launch passes `ULTRABOLIC_WIDGET_PID` in the environment. The terminal
widget uses it to show the foreground process from `/proc`; add
`--state /run/user/1000/ultrabolic/jobs/<id>.json` to a rule to use a
`job-wrapper.sh` state file instead.

## Testing

The development helper starts a nested session and never touches the daily
compositor: it records one pid under `/tmp/opencode/umbriel-nested` and `stop`
kills only that pid. The nested session also gets a private
`XDG_RUNTIME_DIR` (`$UMBRIEL_STATE_DIR/runtime`), so its `wayland-0` and IPC
socket do not appear next to the daily compositor. The nested session uses
`$UMBRIEL_STATE_DIR/xdg` as `XDG_CONFIG_HOME`; create
`.../xdg/umbriel/ultrabolic.toml` there to test a field config. The outer display
defaults to `$WAYLAND_DISPLAY`; override it with `UMBRIEL_HOST_DISPLAY` (a
socket name or an absolute path).

```bash
mise run umbriel:session            # full DRM/VT session; start it from a text VT
mise run umbriel:run                # nested session inside the current Wayland session
mise run umbriel:live               # headless live test suite (scale, grid, input, popup, drag, widgets)
mise run umbriel:displays           # fractional scale, rotation, and two-output matrix
mise run umbriel:bench              # CPU cost of off/grid/1:1/scaled scenarios
mise run umbriel:smoke              # open a terminal, contract it into the stash, screenshot
mise run umbriel:shot /tmp/out.png  # screenshot the nested output
mise run umbriel:windows            # window list (JSON with --json)
mise run umbriel:msg window-toggle-floating
mise run umbriel:spawn foot --config /dev/null
mise run umbriel:status
mise run umbriel:log                # follow the session log
mise run umbriel:stop
```

`UMBRIEL_BACKEND=headless` runs without an outer window, which is useful for
scripted input and screenshots:

```bash
UMBRIEL_BACKEND=headless UMBRIEL_STATE_DIR=/tmp/opencode/umbriel-hl mise run umbriel:run
```

`umbriel:session` runs the same binary on the normal DRM/libinput backend, using
the user's regular Umbriel config unless `-c` is passed. It runs in its own
runtime directory and private D-Bus bus (`scripts/run-session`), so it can
coexist with Hyprland or Plasma sessions. It refuses to start while
`WAYLAND_DISPLAY` is set, because starting a second DRM session from inside a
compositor would fail or disrupt it; run it from a text VT instead
(`UMBRIEL_ALLOW_NESTED_SESSION=1` starts a nested Wayland session instead).
Pass `--isolate-config` to `scripts/run-session umbriel` for a private config
home.

Manual checks that were run:

- grid renders with straight verticals and bowed rows; aligned at the stash;
- a floating terminal contracts smoothly while dragged and stays live;
- during a drag the **whole surface scales**, text included (no client
  reconfigure, no reflow);
- amber highlighted rows cover the whole band during the drag and disappear on
  release;
- clicking near the drawn window edge reports a correspondingly small
  surface-local coordinate to the client (pointer remap);
- a right-click menu opens at the drawn anchor rather than the real parent
  origin;
- dragging preserves the grabbed point, clamps the drawn box at the right
  edge, draws the highlight and clears it on release;
- clicking the dead area around a scaled window reaches the window behind;
- dragging to the outer edge replaces a matching terminal with the job widget;
  the widget's drawn box is pinned to the monitor edge, the terminal stays
  running, and it is restored when the widget exits or is dragged back;
- the terminal widget shows the real foreground process (for example `fish`,
  or the command running in it), not a canned demo card;
- the widget takes focus, receives pointer input, and the hidden terminal
  receives none; `window-focus-next` does not select the hidden window;
- a widget moved from the edge to the middle of the stash stays a widget and
  grows with the field, while dragging it into the focus band restores the
  terminal;
- killing the widget process or removing the rule restores the original;
- a non-matching window is never replaced, and a rule can match the client's
  kernel process name instead of its app_id;
- the real `widgets/terminal/terminal_widget.py` program runs as the
  replacement, not just the test-pattern client;
- a window returned to the focus band renders at 1:1 on the normal path.

The live suite is in `ports/umbriel/tests/run.py`; it runs a private headless Umbriel
on a magenta background with the shared `common/test-client` test-pattern client and
virtual pointer. Artifacts go to `/tmp/ubt/umbriel`, and `--keep` leaves the
session running for inspection:

```bash
mise run umbriel:live
python3 ports/umbriel/tests/run.py --filter popup --keep
```

It covers: the scale curve and no-reflow, grid + config-file hot reload, pointer
surface-local mapping, popup anchoring, drag scaling/clamping/highlight, dead
area fallthrough, and the widget switch/restore. The widget cases check the
hidden-but-alive original, widget focus and placement, pointer isolation,
process-name rules, rejection of non-matches, restore on widget exit and
drag-back, rule removal, and the real terminal widget program.

`ports/umbriel/tests/displays.py` runs three separate sessions and checks the drawn box,
no-reflow, grid and pointer mapping on:

- fractional scale `1.5`,
- a `90°`-rotated output (logical 720x1280),
- two outputs side by side, including moving a window between them and back.

All three pass on the headless backend. `field_scale` and `widget_hidden` are
reported by `umbriel windows` for debugging.

## Performance

`ports/umbriel/tests/bench.py` runs one static 400x240 test-pattern window at ~62
redraws/s. Each redraw is followed by a one-pixel screencopy, which is the
smallest request that makes the headless compositor build and present a full
scene frame. The compositor is pinned to one core; results are medians of
6–8-second runs at 1280x720 on this machine's integrated GPU.

After the optimization pass the field is below the benchmark's run-to-run noise:

| scenario | frame cost |
| --- | --- |
| idle, window mapped | 0.0–0.2% CPU |
| 1:1, no grid | 6.1–6.9 ms |
| scaled, no grid | 6.0–7.1 ms |
| grid, 1:1 | 6.2–6.9 ms |
| scaled + grid | 6.3–7.1 ms |

The dominant cost is the base scene render plus the forced screencopy (~6–7 ms
per full frame). Grid and field scaling add well under 0.5 ms/frame, usually
inside measurement noise. In normal use the compositor repaints only the damage
region, so the field cost is proportional to the moved area rather than the
whole output.

The frame path was tightened beyond the render itself:

- the field config is polled at most every 250 ms instead of stat-ing the file
  from every overlay frame;
- the grid layer is rebuilt only when the output, active workspace, layout mode,
  or field parameters change, not on every frame;
- moving a window inside the focus band no longer rebuilds borders, blur, or
  shadows; chrome follows only when the sampled scale actually changes;
- the drag highlight is now a band-sized texture (four-corner bounding box)
  rather than a full-monitor texture, so a drag uploads and blends only the
  rows it can touch;
- the grid pass is skipped while a fullscreen view covers the output.

## Parity with the Hyprland issue list

The issues found while implementing the Hyprland plugin were checked against this
port:

- **Popup coordinates** — fixed. Popups are translated to the drawn parent
  anchor (nested popups scale their offset); they are not scaled themselves.
- **Stashed window grows while a menu/dialog is open** — fixed. A popup no
  longer affects eligibility, and an attached dialog no longer makes its parent
  jump to 1:1. The dialog itself stays unscaled.
- **Touch remapping** — fixed for touch down and motion.
- **Drag-and-drop remapping** — still open.
- **Resize by drawn corner/edge** — fixed: edge detection maps the drawn point
  to the real box, and resize travel is divided by the field scale so the drawn
  edge follows the cursor.
- **Config watching** — already implemented: the TOML is stat-polled at most
  every 250 ms, and the live suite rewrites it to prove the grid updates.
- **Rotation / fractional scaling** — verified by the display matrix: fractional
  scale 1.5, a 90°-rotated output, and two outputs side by side all pass the
  scale-box, no-reflow, grid and pointer checks.
- **One-frame drag damage flash** — improved by damaging both the previous and
  new transformed boxes; not proven eliminated.
- **Captures** — window captures remain pristine (unscaled, no grid); output
  captures contain the field, which is the intended split.
- **Highlight texture size** — still full-monitor per row-set change. Correct,
  but not the band-sized optimization.
- **Per-monitor vline cache** — each output builds its own lines on rebuild; no
  global cache is needed yet.
- **Gated debug logging** — no per-frame logging; the port only logs the active
  config path and widget switches.
- **Runtime layout override across VT switches** — a layout selected with the
  keybind can revert when switching TTY and back. Diagnostics now log
  `workspace N: layout a -> b` and the config-reload override clear; the likely
  cause is a display/session reconcile re-asserting the configured layout.

## Known limits

- Popups are not scaled: they stay at the parent's real geometry. They are
  still hit-testable.
- Drag-and-drop coordinates are not remapped yet (touch down/motion is).
- Attached modal dialogs stay at 1:1 while their parent is scaled; the parent no
  longer jumps back to full size when a dialog attaches.
- Screenshots/captures see the unscaled window and no grid; capture policy is
  still an open design choice.
- Rotation and fractional scale are exercised on the headless backend; a real
  rotated panel and a fractional desktop have not been exercised.
- Xwayland scaling composes the field scale with the X11 output scale, but the
  combination has not been exercised on a real Xwayland client.
- A custom `grid_color` alpha digit is ignored; `grid_alpha` owns opacity.
- A one-frame flash can still occur at the top/bottom edge in rare drag cases.
- Widget rules match `app_id`, title and process-name regular expressions
  (case-insensitive).

Umbriel's `SCOPE.md` excludes new layout paradigms, so this is a local
fork/patch, not an upstream contribution.

## Shared edge cases

See `docs/design/interaction-edge-cases.md` for the press/threshold/release, tiled-drag, focus-damage and popup-anchor cases that every port must test.

When a live interaction bug survives a fix, read `docs/development/debugging-interaction-bugs.md` before adding another patch.
