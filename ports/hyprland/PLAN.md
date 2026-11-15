# Hyprland port — plan and verified state

Handoff for the ultrabolic Hyprland plugin. Other ports have their own READMEs and status notes. Read this before touching
`ports/hyprland/src/main.cpp`; several approaches have already been tried and rejected,
and the reasons matter more than the code. For the implementation-neutral design
checklist (field, grid, highlighting, drag bounds, pointer remap, text
legibility), see `docs/design/requirements.md`. The interaction bugs every port hits
(press/threshold/release math, tiled drags, focus damage, popup anchors) are
listed in `docs/design/interaction-edge-cases.md`. When a live interaction bug
survives a fix, read `docs/development/debugging-interaction-bugs.md` before touching the
code again.

## What this is

A desktop layout where windows shrink as they leave a focus band in the middle
of the screen, stay live and interactive, and park in side "stashes" at a
fraction of their size.

The scale field is settled and validated:

```
u       distance outside the focus band, 0 at the horizon, 1 at the screen edge
p(u)    4u² − 5u³ + 2u⁴        (p(0)=0, p(½)=½, p(1)=1, p′(0)=0, p′(1)=1)
s(u)    edgeScale ^ p(u)        edgeScale = 1/9 by default
```

Anchors: `s(0)=1`, `s(0.5)=1/3`, `s(1)=1/9`. The horizon ease is what makes the
shrink start gently at the focus boundary and still be falling at full
exponential rate at the bezel. `docs/prototype/scale-field.html` is the reference
implementation of the whole interaction, including the drag highlighting.

## Repo layout

```
docs/prototype/scale-field.html     reference behaviour, open in a browser
docs/reference/                     talk frame + forum images, with notes
docs/design/requirements.md         implementation-neutral design checklist (start here for a port)
docs/design/hyprland-input-spike.md why a plugin can drive input at all
common/test-client/                 shared Wayland test tools
ports/hyprland/                      the Hyprland plugin
```

## Environment

Arch, Hyprland 0.57.2 (`extra/hyprland`, headers in `/usr/include/hyprland`),
`hyprpm` installed. The user's daily compositor is Umbriel, but Hyprland is
started as a **VT session** (`start-hyprland` from a TTY) — see dead ends.

The user's config is Lua (`~/.config/hypr/hyprland.lua`), which changes how
dispatchers work. See dead ends.

## Building and loading — read this or waste an hour

```bash
ports/hyprland/dev-run.sh          # build, load, print state
hyprctl ultrabolic         # field parameters for the focused window
hyprctl ultrabolic 0x…     # …for a specific window
hyprctl ultrabolic on|off  # enable/disable the field (scaling + highlights)
hyprctl ultrabolic config  # active values and the config file in use
hyprctl ultrabolic reload  # re-read ultrabolic.toml and re-apply the layout
```

`dev-run.sh` copies each build to `/tmp/ultrabolic-<timestamp>.so` before
loading. **Do not load `build/ultrabolic.so` directly**: `dlclose` does not
unmap a C++ plugin with static TLS, so reloading the same path silently keeps
running the previous build. If something "doesn't take effect", check
`/proc/$(pgrep -x Hyprland)/maps | grep ultrabolic` for `(deleted)`.

Debug log: `/tmp/ultrabolic-debug.log` (append-only). It records init, hook
installation, texture builds, and every command. Set `ULTRABOLIC_DEBUG=0` before
starting the compositor to disable it.

## Current state

Working:

- loads, registers a hyprctl command
- **configuration.** Precedence is native Hyprland values (only when
  explicitly set) > WM-local `~/.config/hypr/ultrabolic.toml` > shared
  `$XDG_CONFIG_HOME/ultrabolic/config.toml` > built-in defaults. The WM-local
  file replaces the shared one; native values overlay per key. No config file is
  created automatically; `common/config/config.toml` is an example to copy.
  Read values through `Config::mgr()->getConfigValue()` and honour
  `setByUser`, not `CFloatValue::value()`: the latter does not track values set
  by a Lua config.
- **three bands.** `band_left`, `band_center`, `band_right` are normalised
  fractions; zero disables a side. The grid metric and the field both follow
  those bands. `edge_scale` is any positive float.
- **grid modes.** `none | grid | highlight`, with separate colour, alpha and
  device-pixel thickness for the grid and the drag highlight.
- **tiled confinement.** `tiled_scope = "focus"` adds the stash bands to the
  monitor reserved area (composed with the user's monitor-rule reservations),
  so tiled layouts live only in the centre band. The layout is re-invalidated
  on change; `full` restores the whole monitor.
- **overlay as one texture.** The grid is drawn once into a monitor-sized Cairo

  surface (device resolution, real strokes), uploaded with
  `IHyprRenderer::createTexture(cairo_surface_t*)`, and emitted as a single
  `CTexPassElement` per frame. Cached until the monitor size/scale changes.
  The vertical-line levels share one cache; a rebuild costs 30-60 µs and only
  runs when the texture key changes.
- **drag highlighting.** The drag signal is
  `g_layoutManager->dragController()`; when `mode() == MBIND_MOVE`, the target
  window gives `kc`/`span` from the prototype. The highlighted rows are built
  into a second cached texture and emitted as another `CTexPassElement`.
- **scaling via `Render::IWindowTransformer`.** The transformer is attached in
  `hkRenderWindow` and reports a centre-anchored scaled `transformedExtents()`.
  Hyprland then renders the whole window pass — surface *and* decorations —
  into an offscreen buffer and calls `transform()`, which stretches that
  texture onto the scaled output box. Real geometry is never written, so no
  configure is sent and clients never reflow.
- **pointer mapping.** Two hooks are needed: `CSeatManager::setPointerFocus`
  covers the `wl_pointer.enter` coordinate, and `CWLPointerResource::sendMotion`
  covers every motion event — `setPointerFocus` does **not** send motion, so
  hooking it alone leaves the client with raw coordinates. The window is
  resolved from the focused surface (root-of-subsurface walk, then the surface's
  view), so unfocused windows and subsurfaces work. The local coordinate is
  converted through the surface's offset and xdg geometry, scaled around the
  centre of the window's *field box* (`window_box.hpp`: main surface plus
  decorations, no popup-tree extents) — the same anchor the transformer uses.
- **hit-testing.** `CViewHitTester::windowAt` is wrapped: if the top hit is a
  scaled window but the point lies outside its drawn box, the wrapper walks the
  window list below it (applying the same guards as `windowAt`) until it finds
  the window actually drawn at the point. Re-querying with the `ignore`
  argument only excludes one window and cycles between two overlapping dead
  areas.
- **drag clamping.** A hook on `CDragStateController::mouseMove` pulls the real
  box back so the **drawn field box** stays inside the left/right usable edges
  on sides that have a non-zero stash band. The usable edge is the monitor minus
  foreign reserved area (static user reservations plus layer-shell exclusive
  zones) with the plugin's own stash bands excluded, so a sidebar moves the
  bound inward while `tiled_scope` alone does not. The scale is the field scale
  capped by the drawn-box fit (`math::effectiveScaleAt`), used by rendering,
  hit-testing, pointer mapping, the drag solver and the clamp. When a window is
  wider than the remaining stash, its drawn outer edge pins to the usable edge
  and it shrinks inward instead of settling at 1:1. Vertical movement is never
  clamped, a zero stash band disables that side, and the clamp is skipped once
  the cursor leaves the monitor horizontally, so moving a window to another
  output still works. After moving a window, damage the transformed box with
  the final scale override: the layout's own position damage can use the
  previous scale and leave stale border strips when the window is partly
  off-screen.
- **drag grab point.** The point grabbed on screen is a point on the drawn
  window, so the real drag hotspot is not the right anchor. `dragBegin` records
  it in drawn-box-local coordinates; each `mouseMove` places the real box so
  that point returns under the pointer. The scale and the resulting centre are
  mutually dependent and can fold (a right-edge grab crossing the horizon has
  no intermediate solution). The drag solves the exact equilibrium by bracketing
  the roots and bisecting (nearest to the current scale), then sets the
  per-window scale override to that root. The override drives rendering, hit
  testing, clamping and pointer remap, so the hotspot stays exact; do not clear
  it at 1 during the drag. Do not warp the hardware cursor into field space:
  with an absolute drag path that feeds back into the next motion.
- **downscale quality.** `transform()` generates a mip chain for the source
  texture when minifying, so the draw samples a box-filtered level instead of
  sparse bilinear taps. It does not add resolution: the client still renders at
  1x.
- **stable field box.** Scale, anchor, hit test, drag hotspot and transformer
  extents use `windowFieldBox()`, which excludes popup-tree extents. A menu can
  grow the real box (for damage/snapping) without changing the drawn window.
  `sourceBoxForOutput()` maps the scaled output back to the field region, so the
  offscreen source canvas contains no popup margin.
- **popup z-order.** `renderWorkspaceWindows` draws tiled popups before the
  floating pass. The hook defers `RENDER_PASS_POPUP` and replays it after the
  floating pass, so a menu from a tiled window stays above floating windows.
  Only the non-fullscreen workspace path is hooked. Other tiled-window popups
  (tooltips) move with the menu. Input follows the same rule: the hit test
  returns the tiled popup owner before a floating window hit, and the
  drawn-border resize ignores presses that belong to that popup. The dead-area
  walk checks all tiled windows separately: a recently raised tiled window can
  sit at a later window-list index than a floating window even though it is
  drawn below it, so list order alone cannot be trusted.
- **border damage.** Hyprland's animated border changes damage the real border
  ring only (`CHyprBorderDecoration::damageEntire`). The hook adds the
  transformed window box, so a scaled window's drawn outline follows focus and
  gradient transitions instead of freezing after the first frame. Verified
  against the live report and the damage path; the nested live suite cannot see
  missing damage because its captures force a full repaint. Damage is the whole
  transformed box, twice per animation tick, so a looping `borderangle`
  animation redraws every scaled window per frame.
- **popup anchoring.** `CPopup::coordsRelativeToParent` is hooked for
  top-level popups of a scaled window: the popup is not scaled, but its offset
  is moved to the drawn parent anchor. The real anchor is reproduced exactly:
  window position + floating offset - xdg geometry origin + popup offset.
  Nested popups are relative to their parent popup and inherit the shift.
- **drawn-edge resize.** `CInputManager::processMouseDownNormal` starts a normal
  Hyprland resize when a press is in the drawn border ring; the floating resize
  path is then driven from the stored drawn box, dividing the pointer delta by
  the field scale so the drawn edge tracks the pointer.
- **config watch.** A 500 ms event-loop timer polls the active TOML's
  mtime/size; a change calls `reloadAll()`. Parsing never happens per frame, and
  an idle compositor still notices edits. Explicit `hyprctl` queries check the
  file unconditionally. A reload does not end a live drag; the next motion
  re-solves with the new shape.
- **fast-drag settle.** Clearing a drag scale override damages the window with
  the override still active and again after clearing. Otherwise a fast drag into
  the stash can leave the old drawn size on screen until the next movement.
- **capture policy.** Full-screen/region captures show the live field (grid and
  scaled windows). Window/toplevel captures are pristine: the transformer is
  suppressed for `standalone`, `ignorePosition` and `renderingSnapshot`, so the
  capture renders at the origin at full buffer resolution with no grid.
- **live tests.** `ports/hyprland/tests/` starts a nested Hyprland on a private host
  headless output with a solid background and reuses a Wayland test-pattern
  client, virtual pointer and `ext-image-copy-capture` client. `mise run
  test:live:hyprland`; `mise run hypr:bench` measures CPU/commits.

Notes that were expensive to learn:

- `CWindowTransformerList::removeInactive()` is called on every position update
  (`resetMotionBlur`/`resetWobble`). The transformer must therefore be re-added
  in `hkRenderWindow` before forwarding to the original. `active()` returns
  false for disabled, tiled, fullscreen, or `s >= 1` windows, so a window in
  the focus band pays nothing.
- The highlight rows are much wider than the damage a moving window produces.
  Repainting only the frame damage leaves partial rows and old rows behind, so
  the plugin damages the highlighted band whenever the row set or drag state
  changes, and the drag-ended signal clears it immediately.
- The highlight band must be the bounding box over *both* `k` and `s`: row
  `y = H/2 + k·CELL·s(x)` is linear in each, so the extremes are at the corners
  `(k_min/max, s_min/1)`. Using only `s = 1` misses the descending tails of rows
  above the centre, which is where the "lines near the top are not drawn" bug
  came from.
- `transform()` must return an output box that matches
  `pixelBoxForLogical(context.outputBox.copy().expand(1 / scale), scale)`, or
  the caller discards it as malformed.
- The config file is watched by a 500 ms event-loop timer. `hyprctl ultrabolic
  reload` still forces a re-read.
- The overlay and highlight pass boxes are in **device pixels**, but the
  transformer's `currentBox`/`transformedExtents()` are in monitor-local
  logical coordinates.
- `PLUGIN_EXIT` must drop the transformers (set `g_unloading`, then
  `removeInactive()` on every window) while the module is still mapped; their
  vtable lives in the plugin.

## Remaining work / known gaps

- Text at small scales is inherently limited: clients render at 1x, and
  Hyprland caps the transformer's offscreen source canvas at the window's real
  pixel box, so true supersampling is not possible through
  `IWindowTransformer`. Doing it would require hooking the transformed-window
  renderer and temporarily raising the monitor scale (fragile, and it breaks
  the blur matte path).
- Hit-testing is filtered for normal window hits, but **pointer grabs** still
  span the real box: once a client holds an implicit grab, motion outside the
  drawn window is delivered to it (with mapped coordinates). This matches how
  an unscaled window behaves.
- Window snapping operates on the real box, not the drawn one.
- Popups are not scaled: Hyprland transformers only affect the main pass.
  Top-level popups are translated to the drawn anchor; nested popups inherit
  the translation. Popup contents are never scaled.
- The live matrix covers monitor transforms 1/2/3 and scale 1.6 (including
  combined): field scale, drawn box, grid vertical spacing and pointer mapping
  pass. Other unusual transforms/fractional scales remain untested.
- No smoothing of the scale across the window: `s` is sampled at the window
  centre each frame.
- The highlight is drawn at `RENDER_POST_WALLPAPER`, i.e. behind windows, which
  matches the prototype.

## Dead ends — do not repeat

- **`hyprctl dispatch <plugin-dispatcher>` does not work.** With a Lua config,
  0.57 turns `dispatch X` into `hl.dispatch(X)`, which only accepts Lua
  dispatcher objects. Plugins must use `registerHyprCtlCommand` (done).
- **Nested Hyprland under Umbriel crashes.** Umbriel advertises
  `wl_compositor` v5; aquamarine binds v6 and the connection is killed with
  `CBackend::create() failed!`. The live harness therefore probes host sockets
  and picks one advertising v6 (normally the Hyprland VT session). Do not nest
  under Umbriel. (niri does not
  help: smithay's default `CompositorState::new` also offers v5.)
- **Swapping the window's size/position around `renderWindow` does not scale.**
  `CSurfacePassElement` draws the surface 1:1 and *clips* to the box; the
  decorations are separate passes and keep their real size. Result: full-size
  border, content clipped into the corner, stale pixels. Use the transformer.
- **Writing the window's geometry** (`sizeAnimation()->setValueAndWarp`) makes
  Hyprland send a configure: clients reflow instead of scaling. Text stays the
  same size and the window just shows less.
- **Mirroring row indices** in the highlight (`±k`) draws six curves for three
  rows; rows are signed and distinct.
- **Relying on frame damage for the highlight** leaves partial rows and trails;
  damage the band explicitly.

## Verification recipe

`mise run hypr:unit` covers the pure math; `mise run test:live:hyprland` runs
the nested live suite. For manual checks, the old recipe still applies:

```bash
export HYPRLAND_INSTANCE_SIGNATURE=$(for d in /run/user/1000/hypr/*/; do
  hyprctl --instance "$(basename $d)" version >/dev/null 2>&1 && basename "$d"; done | head -1)

hyprctl clients -j | jq -r '.[] | select(.floating) | "\(.address) \(.at) \(.size)"'
hyprctl ultrabolic <address>
hyprctl ultrabolic on
hyprctl dispatch 'hl.dsp.window.move({x=1400, y=300})'   # Lua dispatch syntax
```

To move a specific window, focus it first with the Lua selector:
`hyprctl dispatch 'hl.dsp.focus({window="address:0x…"})'`.

Compare the plugin's reported `field=` against the expected `9^-p(u)`. At
1920 wide with a 2/3 focus band, the horizon is x=1280 and the expected scales
at the edges of the stash are: 0.8 → 1395, 0.6 → 1468, 0.4 → 1558, 0.2 → 1733.

Sanity check after every load: `hyprctl version` must still answer. A crash
here means the user's session is gone.

## Style notes

The user is direct and has been burned by guesses. Verify against the headers in
`/usr/include/hyprland/src` rather than from memory; the plugin API changed
substantially in 0.57 (views, event bus, Lua config). When a hypothesis can be
checked with `hyprctl` output, check it before writing code.
