# KDE / KWin port

Status: **implemented and exercised in a nested KWin 6.8.2 session**.
See [`REVIEW.md`](REVIEW.md) for the independent review and
[`TODO.md`](TODO.md) for the current, evidence-based list of what remains.
The field render, grid over a real Plasma desktop, config reload, Alt-drag,
titlebar drag, pointer mapping, dead-area rejection and the left/right clamps
work in the nest. Live-session performance and the remaining edges are listed
below.

## Architecture

The port is **one external C++ KWin effect**, not a QML `SceneEffect` plus a
separate input plugin. KWin's QML `QuickSceneEffect` draws on top of the normal
scene; it can show live thumbnails but cannot hide the real windows. kwin-canvas
gets away with it because its real windows are off-screen. Ultrabolic must scale
windows that are still on screen, so the render side uses KWin's public
KWin's offscreen-effect model, which redirects the whole window pass and
transforms its quads. The implementation replaces the private helper's texture
with a mipmapped one.

The same effect owns a `KWin::InputEventFilter` at `InputFilterOrder::Effects`
(the position kwin-canvas uses): after global shortcuts, before KWin's own
interaction filters. That is what lets it map pointer coordinates, reject dead
areas, and run field-aware window moves.

No KWin patch is required.

## Files

```
ports/kde/
  CMakeLists.txt
  metadata.json
  src/main.cpp             KWIN_EFFECT_FACTORY
  src/effect.h/.cpp        mipmapped offscreen effect + InputEventFilter + D-Bus
  src/field.h/.cpp         p(u), s(u), bands, drag equilibrium solver
  src/config.h/.cpp        ultrabolic.toml lookup and watcher
  src/overlay.h/.cpp       cached per-output grid/highlight texture
  dev/nest.sh              nested KWin harness
  dev/shot.py              ScreenShot2 → PNG for the headless nest
  tests/bench.py           headless render-path benchmark
  tests/test_field.cpp     standalone field-math unit tests
```

## Build

Dependencies on Arch:

```bash
sudo pacman -S --needed kwin qt6-base qt6-declarative extra-cmake-modules \
    kdecoration tomlplusplus
```

KWin's effect ABI is version-specific. Build against the running KWin and
rebuild after every KWin upgrade; a mismatched plugin must fail to load rather
than misbehave.

```bash
cmake -S ports/kde -B build-kde -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build-kde
sudo cmake --install build-kde
# installs build-kde/bin/ultrabolic.so into
# /usr/lib/qt6/plugins/kwin/effects/plugins/ on Arch
```

The effect is **disabled by default**. Enable it in *System Settings → Desktop
Effects* or with:

```ini
[Plugins]
ultrabolicEnabled=true
```

## mise tasks

The project has a `mise.toml` at the repository root. From the repository root:

```bash
mise tasks
mise run kde:build      # build build-kde/bin/ultrabolic.so
mise run kde:install    # build + copy into ~/.local/lib/qt6/plugins
mise run kde:enable     # enable in the current user's kwinrc
mise run kde:disable
mise run kde:tty        # set up and start Plasma on the current text VT
mise run kde:nest up    # nested KWin harness
mise run kde:smoke      # headless render test + screenshot
mise run kde:test       # field-math unit tests
mise run kde:state      # state of the nest or Plasma session
mise run kde:reload     # reload ultrabolic.toml
mise run kde:on|off     # runtime enable/disable
```

`kde:install` copies into the per-user Qt plugin path. A normal login session
does not search that path unless `QT_PLUGIN_PATH` contains it; `kde:tty` sets it
for the tested session. For a normal Plasma login, either run
`mise run kde:install-system` (needs sudo) or add
`export QT_PLUGIN_PATH="$HOME/.local/lib/qt6/plugins:$QT_PLUGIN_PATH"` to a
`plasma-workspace/env` script.

`kde:tty` must be run from a text virtual console (`Ctrl+Alt+F5`, log in,
then `mise run kde:tty`). Use `mise run kde:tty --isolated` for a throwaway
config under `/tmp/ultrabolic-tty`, or `--no-launch` to only prepare it.

The session is launched by `scripts/run-session`: it gets a private
`XDG_RUNTIME_DIR` (behind the `/tmp/ultrabolic-tty/runtime` symlink) and a
private D-Bus bus, so it does not share `wayland-*` sockets or D-Bus names with
Hyprland, Umbriel or another Plasma session. `kde:state`, `kde:reload`,
`kde:on` and `kde:off` follow that session's bus. Because `kde:tty` is an
interactive session, its launcher disables the fixture lifetime that
`run-session` applies to an explicit `--state`. Manage it with:

```bash
mise run session status --state /tmp/ultrabolic-tty kde
mise run session stop --state /tmp/ultrabolic-tty kde
```

The underlying scripts are in `ports/kde/dev/`:

- `build.sh`
- `install-user.sh`
- `plasma-tty.sh`
- `nest.sh`
- `smoke.sh`
- `shot.py`

## Configuration

Lookup order, first existing file wins:

1. `~/.config/ultrabolic.toml` (KDE-local override)
2. `$XDG_CONFIG_HOME/ultrabolic/config.toml` (shared file)

The local file replaces the shared file; it is not merged. No config file is
created automatically; copy `common/config/config.toml` if you want a documented
starting point. A malformed file logs an error and keeps the last good values.

The file is watched with `QFileSystemWatcher`. Both candidate directories are
watched as well as any existing file, so creating a local override while the
shared file (or no file) is active triggers a reload. Reload explicitly with:

```bash
qdbus6 org.kde.KWin /Ultrabolic org.kde.kwin.ultrabolic.reload
qdbus6 org.kde.KWin /Ultrabolic org.kde.kwin.ultrabolic.state
qdbus6 org.kde.KWin /Ultrabolic org.kde.kwin.ultrabolic.setEnabled false
qdbus6 org.kde.KWin /Ultrabolic org.kde.kwin.ultrabolic.setEnabled true
qdbus6 org.kde.KWin /Ultrabolic org.kde.kwin.ultrabolic.probe
```

Example:

```toml
[field]
band_left   = 0.0
band_center = 0.6666667
band_right  = 0.3333333
edge_scale  = 0.1111111

[grid]
mode                = "highlight" # none | grid | highlight
color               = "#ffffff"
alpha               = 0.105
thickness           = 2.25
highlight_color     = "#ffb454"
highlight_alpha     = 0.55
highlight_thickness = 2.6

[layout]
tiled_scope = "full" # full | focus

[quality]
mipmaps = true       # false = cheaper bilinear downscale
```

On a very light wallpaper the default white grid at `0.105` can be nearly
invisible; raise `alpha` or set a darker `color` if that happens. The grid is a
real background layer: it is painted before the first non-desktop window, so
windows, panels and popups cover it rather than the other way around.

## Nested testing

Never test by replacing a live daily session.

```bash
ports/kde/dev/nest.sh up        # headless kwin_wayland --virtual, own D-Bus
ports/kde/dev/nest.sh run foot -a ultrabolic-foot
ports/kde/dev/nest.sh shot /tmp/ultrabolic-nest.png
ports/kde/dev/nest.sh state
ports/kde/dev/nest.sh log
ports/kde/dev/nest.sh down
ports/kde/dev/nest.sh reap      # stop every nest on this machine
```

`dev/nest.sh` keeps the compositor, its bus, config, cache and plugin path under
`${XDG_RUNTIME_DIR:-/tmp}/ultrabolic-nest`. It builds into
`build-kde` unless `ULTRABOLIC_BUILD` is set.

A nest stops itself when no command and no client has used it for
`NEST_IDLE_TIMEOUT` seconds (default 1800) or when it is older than
`NEST_MAX_LIFETIME` seconds (default 7200); set either to 0 to disable that
limit. `up` reaps nests that are already past a limit, and `reap` stops all of
them, so a forgotten nest does not keep a compositor, a D-Bus bus and its
activated services running.

If `kwin_wayland` cannot start because the installed KWin was built against a
newer libcrypto than the system provides, unpack a matching openssl package into
a directory and set `ULTRABOLIC_OPENSSL4`:

```bash
ULTRABOLIC_OPENSSL4=/tmp/openssl4/usr/lib ports/kde/dev/nest.sh up
```

The script then runs KWin through `ld-linux`, because the installed binary
carries `cap_sys_nice` and ignores `LD_LIBRARY_PATH`.

Pointer injection is not bundled. Use kwin-canvas's `tools/fakeinput` (an
`org_kde_kwin_fake_input` client) and point `NEST_FAKEINPUT` at it:

```bash
NEST_FAKEINPUT=/path/to/fakeinput ports/kde/dev/nest.sh fakein <<'EOF'
move 1000 328
down left
move 800 250
up left
EOF
```

KWin only exposes fake input to allow-listed executables unless the nest is
started with `KWIN_WAYLAND_NO_PERMISSION_CHECKS=1`, which `dev/nest.sh` does.
`dev/shot.py` needs `dbus-python` and Pillow.

## Verified on KWin 6.8.2

Test environment: Plasma/KWin 6.8.2, Qt 6.12, headless `kwin_wayland --virtual`,
1280×720, default one-sided field (`band_center = 2/3`, `edge_scale = 1/9`).

- Effect builds and loads; appears in `loadedEffects`
- Floating windows render at the field scale, anchored at the full bounding-box
  centre, with decoration and shadow in one scaled pass
- Grid: straight verticals, bowed rows, square cells. The grid is drawn inside
  `paintWindow` immediately before the first window above the desktop layer,
  so the scene's own wallpaper/desktop has already been painted and every
  window, panel, bar, popup and shadow is subsequently drawn on top of it. No
  per-window hole clipping is needed.
- Transparency therefore behaves correctly: a translucent panel or shell bar
  shows the grid through it, while an opaque one covers it.
- Scissor rectangles used for damage are flipped to the bottom-left origin
  `GLVertexBuffer` expects.
- Layer-shell surfaces are not treated as field windows. Background layers are
  below the grid because they are painted before the first normal window.
- Grid and drag highlight use separate cached textures; an active drag only
  rebuilds the highlight layer, and a row-set change repaints the whole output
  so the highlighted band has no missing tails
- The drag highlight texture covers only the vertical band that can contain the
  moving window, so a row-set change uploads a band rather than the whole
  output
- Scale/position changes damage the old and new drawn boxes; a copy of the
  window is not repainted every frame
- Surface damage from a scaled window repaints its tight drawn frame box, so
  client content updates (Pinta's history panel, terminal output) are not lost
  when the damage lies near the real window edge
- An implicit grab is kept when the pointer leaves the drawn box: motion is
  mapped and delivered to the grabbed client until every button is released,
  so drawing continues when the cursor crosses out of a stash window
- A drag solves the exact field equilibrium on every motion; there is no rate
  limiter, so a fast drag that stops does not leave the drawn size behind
- The computed drag position is re-asserted every frame while the button is
  held, so KWin's native interactive-move machinery cannot visibly pull the
  window back to the real pointer position
- Release clears the override only after settling the scale and position, so
  holding still then releasing does not snap back
- Scaled windows use a custom offscreen texture with a full mip chain,
  generated after each offscreen render and sampled with
  `GL_LINEAR_MIPMAP_LINEAR`; `s = 1` still takes the normal scene path
- Scaled windows use the scene's partial-damage path (`setTranslucent`, not
  `setTransformed`) to avoid a full-screen repaint every frame
- `reload` via D-Bus re-reads the TOML
- Plain titlebar drag moves a scaled server-side-decorated window and keeps
  the grabbed point under the cursor while the scale changes
- A window that starts in the focus band (s = 1) and is dragged into the stash
  is taken over from KWin's native move at the press snapshot, so it scales
  under the cursor instead of using real geometry and stalling. Verified with
  `foot` (server-side titlebar). Pinta (GTK CSD) currently does not issue an
  `xdg_toplevel.move` after the forwarded press; see the TODO.
- A Quickshell background layer plus a separate top-layer bar is verified: the
  grid is visible over the background and behind the bar; a transparent bar
  shows it through and an opaque rectangle covers it.
- Alt+left-drag on a scaled client, including its shadow/dead area, also moves
  the window; vertical movement is not clamped
- Pointer mapping is 1:1 in a `wev` client: motion of one screen pixel maps to
  one client pixel through the inverse scale
- Clicking inside the real box but outside the drawn box does not reach the
  scaled client
- The left and right clamps stop the drawn box at the usable monitor edge in a
  non-zero stash; the bound is the placement area (panel/dock struts and gaps)
  and vertical movement remains free
- Decoration buttons on a scaled server-side-decorated window work: a click on
  the drawn close button closes the client rather than starting a move
- Titlebar presses on a scaled window run KWin's decoration policy: a
  double-click maximizes, and a press-and-drag still moves the window
- Esc during a native move restores the geometry captured at the press and
  leaves the window unscaled

Screenshots from the nest are not committed; reproduce them with `dev/shot.py`.

## Performance benchmark

```bash
mise run kde:bench
python3 ports/kde/tests/bench.py --duration 10 --repeat 3
```

The benchmark starts a private headless nest at 1920×1080, runs a continuously
damaging `es2gears_wayland` window at 60 fps (`mesa-utils`; it falls back to a
clock-updating `foot` if unavailable), and reports the KWin process CPU
time plus the compositor frame rate. `loaded-off` is the baseline with the
effect present but disabled.

Current result, KWin 6.8.2, 8 s × 2 runs, median:

| Scenario | KWin CPU | vs loaded-off | FPS |
|---|---:|---:|---:|
| loaded-off | 5.6% | — | 60.0 |
| grid-only | 5.6% | -0.1 pp | 60.1 |
| scaled | 6.4% | +0.8 pp | 60.1 |
| scaled + grid | 6.2% | +0.6 pp | 60.0 |
| scaled + grid, no mips | 6.4% | +0.7 pp | 60.1 |

The effect adds under one percentage point of one core at this workload and
does not drop frames; the mip chain is within noise of the bilinear path. The
benchmark now asserts `redirects > 0` before each scaled scenario, so it cannot
silently measure an unscaled window. This is a relative render-path benchmark in a headless nest, not a
full Plasma desktop or a power measurement.

## Known gaps / unverified

- **Dead-area clicks** are implemented (the topmost scaled window is ignored
  when the point is outside its drawn box and the scan continues behind it).
  If a panel, shell surface or other window is behind the dead area, the event
  is forwarded to it; only a point with no surface at all (bare wallpaper) is
  consumed.
- **Pointer remapping** is verified at the centre and under motion in `wev`,
  and uses the same anchor as the renderer. Subsurface and decoration-edge hit
  paths are implemented but not exercised against a real multi-subsurface app.
- **Clamp** is implemented for left/right only, skips a side whose band is zero,
  never clamps y, and lets the cursor leave the monitor horizontally. It uses
  the placement area (panel/dock struts) and the decorated frame box. The left
  and right cases are verified; a live panel strut, crossed bounds and a
  two-sided reservation change are not.
- **Extreme off-centre grabs** (near the right edge of a wide window) have no
  deep-stash equilibrium root: the grabbed edge stays under the pointer, so the
  window may only reach the horizon. Grabbing nearer the centre/left is the
  workaround. The side-change snap prevents it from traversing the focus band.
- **Show desktop**: windows hidden by show desktop are excluded from the
  redirect/field set and their old boxes are damaged, but the headless nest has
  no functional show-desktop toggle, so this needs a live-session check.
- **Client-side-decorated windows** are not taken over from a native move
  request yet: Pinta receives the forwarded press but does not issue
  `xdg_toplevel.move`. Alt+left-drag works. Investigating the CSD input
  transform is an open item.
- **Layer-shell layering** follows scene layer order because the grid is drawn
  before the first non-desktop window. Quickshell background + top bar is
  tested; a real `dux` configuration has not been exercised.
- **Tiled windows** are excluded from scaling. `tiled_scope = "focus"` is not
  implemented: KWin's tiling area is not pluggable, and there is no public API
  to add a reserved area per output without fighting the user's layout.
- **Widgets** (requirements §12) implement the drawn-edge trigger with
  `dwell_ms`, ordered app-id/title/process rules, `push_fraction`/`detach_fraction`,
  hide-without-unmap, 1:1 pinned placement, token/PID correlation,
  `ULTRABOLIC_WIDGET_PID`/width/height, supervision and restore on
  drag-back/exit/rule change/disable/unload. The trigger uses the drawn frame
  edge rather than a minimum field scale, so wide windows switch even when
  their centre stays above `edge_scale`, and there is no dependency on a
  panel/sidebar. A widget stays at 1:1 while it is dragged; when it leaves the
  stash (by `detach_fraction` of the band from the usable edge) the original is
  swapped in under the cursor. The source is hidden before the card is placed,
  so no stale body remains behind the card. The `terminal-card` card window is
  styled by the `ultrabolic-terminal` widget name with the `background`
  shorthand, so the desktop GTK theme cannot paint its window background
  through the rounded corners.
  Verified in the nest with `terminal-card` (old window hidden, 160×110 card at
  the usable edge, drag-back restored). `state` reports `widgets=true rules=N`;
  a running KWin keeps the old plugin library mapped after the file is
  replaced, so restart the compositor after installing a new build.
- **Mip filtering** is implemented by replacing KWin's private offscreen path
  with a mipmapped texture. The client still renders at 1x, so text cannot
  exceed its source resolution, but downscales use a box-filtered mip level.
- **Performance** was benchmarked in the headless nest (see above) but not on a
  real Plasma session. The grid is a cached full-output texture drawn once per output, immediately before the
  first non-desktop window in the scene's paint order. The highlight is a
  separate band-sized cache. Scaled windows are marked translucent rather than transformed
  so KWin keeps its partial-damage path instead of repainting the whole screen
  every frame; the drawn box is smaller than the real box, so the scene's
  real-geometry clip is still safe. Initial repaint is scheduled explicitly so
  the grid is not waiting for pointer input.
- **Direct scanout**: a fullscreen window may take direct scanout when no window
  is scaled, in which case the grid is not visible. That matches “fullscreen
  windows are unaffected”; it is not treated as a bug.
- **Window resize** from a scaled window's drawn decoration edge is handled by
  a custom resize gesture. It uses the drawn frame box, clamps to the usable
  area and the client minimum, and converts back through the shadow margins and
  field scale. Move remains custom for the same drawn-hotspot reason.
- **Multi-output**: geometry and caches are per output, but only a single
  headless output has been exercised.
- **Rotation**: the overlay damage and upper-window checks now use framebuffer
  coordinates and the output transform, but the path is unverified because the
  virtual nest has no rotated output.

## Why not QML

`AGENT_PROMPT.md` describes a QML `SceneEffect` for rendering. That would leave
the original windows visible underneath the scaled thumbnails, because a quick
scene effect is an overlay and the public QML API has no “stop painting this
window” hook. The C++ `OffscreenEffect` is the smallest public-API route that
scales the real pass and also gives access to `InputEventFilter`. The package
still installs as a normal KWin effect and is disabled by default.

## Reference

- `docs/design/requirements.md` §1–13
- `ports/hyprland/PLAN.md` and `ports/hyprland/src/` for the verified Hyprland behaviour and dead ends
- `github.com/aaronsb/kwin-canvas` for the input-filter weight and seat
  delivery pattern (GPL-2.0-or-later)

## Hyprland TODO parity

Checked against the current `ports/hyprland/TODO.md` items the Hyprland plugin has worked
through:

| Item | KDE status |
|---|---|
| Popup coordinates on scaled windows | **Not implemented.** KWin popups are separate windows; they keep their real parent anchor and can appear detached from the scaled parent. They are still hit-tested and usable at their real position. |
| Stashed window grows while a menu/dialog is open | **Not reproduced.** KDE derives the field box from the window's own frame/visible geometry; popups are separate windows and are not included. Needs a real menu/dialog test. |
| Touch remapping | **Implemented, not runtime-tested.** A touch sequence that starts on a scaled window is mapped through `toReal()` and delivered with `notifyTouchDown/Motion/Up`; it is cancelled on window deletion or disable. The nest has no touch injector. |
| Drag-and-drop remapping | **Not implemented.** DnD motion/coordinates use KWin's real geometry. |
| Resize by drawn corner/edge | **Done.** A press within 7 logical pixels of the drawn frame border starts a custom resize; the drawn edge tracks the pointer, clamped to the usable area and client minimum. Verified on the drawn right edge and bottom-right corner. |
| Config watching | **Done.** `QFileSystemWatcher` watches the active file and its directory. |
| Rotation and fractional scaling | Fractional scale is handled through `RenderViewport` coordinates. The overlay damage and upper-window checks now use framebuffer coordinates and the output transform; rotation is unverified because the virtual nest has no rotated output. |
| Mip filtering | **Done.** A custom offscreen texture carries a mip chain sampled with `GL_LINEAR_MIPMAP_LINEAR`. |
| One-frame drag damage flash | Not separately verified; per-motion damage now covers old and new drawn boxes. |
| Screencast/snapshot consistency | Full-output `ScreenShot2` captures include the grid and scaled windows in the nest. KWin's window captures follow KWin's pristine path. |
| Band-sized highlight texture | **Done.** The highlight layer contains only the band that can hold the moving window; it is separate from the grid, so a drag does not rebuild the grid. |
| Per-monitor vertical-line cache | **Done.** The grid texture is cached per `LogicalOutput`. |
| Field-sample helper | The same `scaleFor()` / `scaleAt()` path is used by render, hit test, pointer mapping and clamp. |
| Gated debug logging | Event/move diagnostics use `qCDebug(lcUltrabolic)`; info is limited to load/config. |
| Performance benchmark | Headless nest at 1920×1080, 60 fps animating client: effect scenarios within ~0.5 pp of the loaded-off baseline; no frame drops. Live Plasma still unmeasured. |

## Shared edge cases

See `docs/design/interaction-edge-cases.md` for the press/threshold/release, tiled-drag, focus-damage and popup-anchor cases that every port must test.

When a live interaction bug survives a fix, read `docs/development/debugging-interaction-bugs.md` before adding another patch.
