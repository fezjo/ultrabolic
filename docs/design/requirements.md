# Scale-field requirements

A design checklist for any compositor implementation of the ultrabolic
concept. The current reference is the Hyprland plugin; `docs/prototype/scale-field.html`
is the behavioural reference. "Must" means the concept breaks without it.
"Should" is quality/tuning, and "may" is optional.

Units are logical pixels unless stated otherwise. Where the compositor works in
device pixels (textures, pass boxes), the document says so.

---

## 1. The field

### 1.1 Geometry

- [ ] There is a **focus band** on an axis. Windows whose centre is inside the
      band are drawn at 1:1. The default is a one-sided band covering the left
      **2/3** of the monitor, with the "stash" on the right. Two-sided
      (centred band) and mirrored layouts must be expressible with the same
      parameters; the current plugin implements the one-sided left case.
- [ ] `u` is the normalised distance **outside** the band on either side:
      `u = 0` at the horizon (the band edge) and `u = 1` at the monitor edge.
      If the band touches the edge, that side has no field.
- [ ] The field is 1-D along x. There is no vertical falloff: the grid stays
      consistent and cells stay square. Do not add a y component.

### 1.2 The scale curve

- [ ] The exponent is

      p(u) = 4u² − 5u³ + 2u⁴

      with `p(0)=0`, `p(½)=½`, `p(1)=1`, `p′(0)=0`, `p′(1)=1`.

- [ ] The scale is `s(u) = edgeScale ^ p(u)`, `edgeScale = 1/9` by default.
- [ ] Required anchors at the defaults: `s(0)=1`, `s(0.5)=1/3`, `s(1)=1/9`.
- [ ] The point of `p` is the horizon ease: shrink starts with zero slope at the
      band edge (no visible step), yet at the bezel the falloff is still
      exponential in `u` (log-linearity in the stash). A plain log-linear curve
      is not equivalent.
- [ ] `edgeScale` and the band fraction are tunable; they are not baked into
      the interpolation.

### 1.3 Sampling and anchoring

- [ ] Scale sampled per window, not per cell, from the **window centre x** in
      monitor-local logical coordinates.
- [ ] Scale uniformly in both axes (`s` for width and height). Never squash
      one axis only.
- [ ] Animate/scale around the **centre of the window's full bounding box**,
      including decorations. The same anchor must be used for rendering, input
      remapping, hit-testing and drag clamping. Using the surface centre when
      the bounding box is asymmetric (CSD shadows, borders) shifts the whole
      body.
- [ ] Apply the scale continuously: re-evaluate every frame while a window
      moves. No snapping to a grid of scales.

---

## 2. Window rendering

- [ ] **The client's real geometry is never written.** No size/position
      `configure` may be sent as a result of the field. Clients must not
      reflow: text and UI keep their own layout and are scaled as a picture.
- [ ] Render-time scaling only. The compositor scales the window's **entire
      pass** — main surface, subsurfaces, decorations/borders, shadows — as one
      unit. Scaling only the surface produces a full-size frame clipped around
      a shrinking image (this was the box-swap dead end in the plugin).
- [ ] The scaled body is drawn at its normal centre; the real box stays where
      the layout put it.
- [ ] Only **floating** windows are affected. Tiled windows belong to the
      layout and must render normally.
- [ ] Fullscreen windows are unaffected.
- [ ] Moving a window between monitors re-evaluates the field against the
      destination monitor's band and width.
- [ ] The window stays live and interactive at every scale (this is the
      point of the concept, not a static screenshot).
- [ ] When a drag changes the scale, damage the transformed box **after** the
      final scale is set. The compositor's own position damage is often
      computed before that and can use the previous scale, which leaves border
      strips stale at a screen edge until an unrelated redraw.
- [ ] Partial off-screen windows must still show the visible border/shadow
      edges; moving the window must damage the whole visible transformed box,
      not only the moved real box.

---

## 3. Grid overlay

The grid is a background layer drawn behind windows.

- [ ] Draw a uniform white grid; there is **no major/minor hierarchy**.
- [ ] **Vertical lines** are straight and sit where the integrated horizontal
      metric crosses cell boundaries:

      A(x) = ∫ dx / s(x),  verticals at A(x) = k·CELL

      With a one-sided field, the left/focus side is uniform every `CELL`.
- [ ] **Rows** are at

      y = H/2 + k·CELL·s(x)

      so they bow toward the vertical centre as the field compresses.
- [ ] The `k` range must reach `H/2 / (CELL · s_min)` so the edge rows are
      covered (`s_min = edgeScale`).
- [ ] Because vertical spacing and row spacing both use `CELL·s`, cells are
      square by construction. Keep it that way.
- [ ] `CELL = 100` logical px by default.
- [ ] Sample rows finely enough for true curves (the plugin uses 4 logical px;
      16 px is the practical maximum).
- [ ] Render with **real strokes** (`move_to`/`line_to`/`stroke`, or the
      compositor's line primitive). Axis-aligned rect staircases are not
      acceptable.
- [ ] Use a monitor-sized **texture at device resolution**, uploaded once.
      Emit one texture pass per monitor per frame; do not emit a pass per cell
      or per row segment (~1800 rects/frame was the old implementation's
      ceiling).
- [ ] Rebuild the texture only on monitor size, scale, or field-parameter
      change. Cache it.
- [ ] Visibility: ~2–2.5 device px lines, white at ~0.10 alpha on dark
      wallpapers. The prototype's 0.035–0.045 is too faint in practice.
- [ ] The field wash (brightness tracking `s`) is optional; if included it
      should not make the grid softer than the lines.
- [ ] Monitor rotation: the texture must cover `m_transformedSize`; a rotating
      surface (rather than drawing unrotated into a rotated projection) is the
      correct fix if rotation support is required.

---

## 4. Drag highlighting

- [ ] Highlight the lattice rows the dragged window would occupy if it were
      taken to 1:1 with its centre on its current row. Only while dragging, and
      only for **move**, not resize.
- [ ] With `kc = round((cy − H/2) / (CELL·s))` and
      `span = max(0, round(h / (2·CELL)))`, highlight rows
      `kc − span … kc + span`.
- [ ] **Rows are signed and distinct.** Do not mirror `k` to `±k`; that draws
      duplicate curves.
- [ ] Draw the same row curve as the grid, but brighter: ~0.5 alpha, ~2.5 px,
      amber/orange. Thicker than the grid lines by design.
- [ ] Highlight is a background layer, behind windows (matches the prototype).
- [ ] Highlight geometry changes only when `kc`, `span`, or drag state changes;
      cache that texture.
- [ ] **Damage/repaint must cover the whole highlighted band** whenever the row
      set or drag state changes. A row is much wider than the damage caused by
      a moving window; repainting only the frame damage leaves missing tails
      and old rows behind.
- [ ] The band is the bounding box over **both** `k` and `s`:

      y = H/2 + k·CELL·s(x)

      is linear in each, so take the min/max of the four corners
      `(k_min, s_min)`, `(k_min, 1)`, `(k_max, s_min)`, `(k_max, 1)`.
      Using only the `s = 1` edge cuts off the descending tails of rows above
      the centre — this is what made the top-of-screen lines disappear.
- [ ] Clear the band immediately on drag end (signal, not a later frame) so no
      stale highlight survives release.
- [ ] If the compositor cannot damage arbitrary rectangles, damage the band's
      bounding box or the full monitor; correctness beats the saved pixels.

---

## 5. Drag bounds (scaled area)

- [ ] Restrict only the **left/right usable edges**, and only while dragging in
      a scaled stash (`s < 1`). Vertical dragging is never restricted.
- [ ] The horizontal bound is the **usable box**, not the raw monitor box. A
      bar, dock or sidebar at an output edge reduces the usable width even when
      it is inset by gaps, margins or rounded bezels and therefore never touches
      the monitor edge. Read the compositor's reserved / strut area; do not
      infer a sidebar from surface geometry, pixel-exact edge contact, app id or
      namespace.
- [ ] Reservations are per monitor and compose from all sources: layer-shell
      exclusive zones, static user/monitor-rule reservations and equivalent
      struts on other compositors. A reservation on another monitor has no
      effect here.
- [ ] Exclude **this port's own stash reservation** from the inset, otherwise a
      floating window could not reach the stash it is being dragged into.
      Static user reservations on the same edge still count.
- [ ] A side is restricted only if its stash band is non-zero:
      `band_left > 0` protects the left usable edge, `band_right > 0` protects
      the right usable edge. If a band is 0, that side has no restriction; if
      both are 0, there is no clamp at all.
- [ ] Compute the horizontal bound from the visual box and the usable box `U`:

      U.x = M.x + RL
      U.w = M.w − RL − RR

      VISW = E·s
      realX ∈ [U.x + f − (E − VISW)/2,  U.x + U.w + f − (E + VISW)/2]

      `M` is the monitor box. `E` is the drawn field-box width (surface plus
      decorations) and `f` is the field-box left edge relative to the real
      content origin. `RL` and `RR` are the left/right insets reserved by
      everything except this port's own stash bands. With no reservations
      `U = M` and the bounds are the monitor bounds. Apply only the bound for a
      restricted side. If both sides are restricted and the visual box is wider
      than the usable box (bounds crossed), centre it instead.
- [ ] Clamp against the drawn box **at the scale the window will actually be
      drawn with**. Use one effective scale everywhere (render, hit-test,
      pointer mapping, drag solve and clamp): the field scale capped by the fit
      rule below. Do not use the pre-clamp scale or the content width.
- [ ] **Pin the outer edge for wide windows.** If the drawn field box would
      cross a protected usable edge, cap the scale at

      left:  s ≤ 2·(centre − U.left)/E
      right: s ≤ 2·(U.right − centre)/E

      and never below the minimum field scale. The drawn outer edge then stays
      pinned to the usable edge while the window shrinks inward. This is what
      lets a field box wider than the stash band still stash without settling at
      1:1; the window may be drawn smaller than the grid scale at its centre.
- [ ] Re-evaluate the usable box on every motion. A bar or sidebar may open,
      close or change size during a drag: the moving window must stop at the
      new bound instead of being pushed, and a changed reservation by itself
      must never write window geometry.
- [ ] Do **not** clamp when the cursor leaves the monitor **horizontally**:
      dragging toward another output must still work. The cursor moving above
      or below the monitor does not disable the horizontal clamp.
- [ ] Do not clamp normal (`s ≥ 1`) dragging beyond the compositor's existing
      behaviour.
- [ ] Snap/placement logic that intentionally moves a window elsewhere is not
      the drag path and may leave the scaled box partly off-screen.

### 5.1 Grab-point mapping (the cursor in field space)

When a window is scaled, the point you grab on screen is a point on the
**drawn** window, not a coordinate in its real geometry. The drag must preserve
that visible point, or the cursor slides off the window as it scales.

- [ ] At drag start, record the grabbed point in drawn-box-local coordinates:

      u = (pointer − drawnTopLeft) / s
      drawnTopLeft = realBox.pos() + realBox.size()·(1 − s)/2

      where `s` is the field scale at the real box centre.
- [ ] On every pointer move, place the real box so the drawn hotspot returns to
      the pointer:

      realBox.pos() = pointer − u·s − realBox.size()·(1 − s)/2

      The drawn scale is a function of the drawn centre
      (`centre = pointer + s·(size/2 − u)`), so the exact equilibrium is
      implicit. It can **fold**: a right-edge grab dragged from a stash into
      the focus has no intermediate solution, and the exact scale jumps from
      small to 1 in one step. Do not solve it by naive fixed-point iteration
      either (the loop gain exceeds 1 for wide, off-centre grabs). Instead:
      - target = the **exact equilibrium root** of
        `s = scaleAt(pointer + s·(size/2 − u))`, found by bracketing and
        bisection and choosing the root nearest the current value. Do not use
        the field value at the current drawn centre directly: that iteration has
        loop gain > 1 for wide, off-centre grabs and settles into a period-2
        bounce between full and stash size;
      - move the drawn scale toward that target at a bounded rate (a few scale
        units per second, using elapsed time, not one step per event); this
        turns the branch folds into a short scale animation;
      - use that same scale for the render, hit test, clamp and pointer remap
        via a per-window override while the drag is active;
      - position the box with the same scale using the formula above, so the
        hotspot stays exact even while the scale is animating;
      - do not clear the override when it reaches 1 during the drag (that makes
        the field value at the real centre flip the window back); clear it on
        release, when it should already be at the field scale.
- [ ] Read the hotspot from the **drawn** box before the drag moves anything, so
      grabbing a corner (or any off-centre point) does not jump at drag start.
- [ ] Do not warp the hardware cursor to fake this. Doing so while the drag uses
      absolute pointer positions creates a feedback loop: the warp changes the
      next position the drag reads. If a compositor chooses warping, the drag
      must use raw relative device deltas instead.
- [ ] Apply the same mapping when clamping horizontally on a stash side: clamp
      the real x, then the drawn box may leave the grabbed point at the edge,
      which is expected. Never clamp y.
- [ ] The window's drawn size and the pointer stay in sync at every scale:
      moving the pointer by one screen pixel moves the drawn window by one
      screen pixel, and the grabbed point stays under the cursor.

---

## 6. Pointer and input

### 6.1 Coordinate remapping

- [ ] Every pointer coordinate the client receives must be mapped from the real
      window frame to the drawn frame:

      u = (local − centre)/s + centre

      where `centre` is the transform anchor (the full-bounding-box centre).

- [ ] Hook/page **all** coordinate-carrying paths, not just focus acquisition.
      On Wayland this means at minimum:
      - `wl_pointer.enter` / focus-set,
      - **every `wl_pointer.motion`**,
      - drag-and-drop motion if it carries surface coordinates.
      - touch down and touch motion, resolved from the surface that received
        the touch; touch-up carries no coordinates and needs no mapping.
      Hooking only focus acquisition leaves the client with raw coordinates;
      the symptom is that drawing inside the window only reaches a small
      central area of the surface.
- [ ] Resolve the window from the **actual surface** of the event, not from the
      focused window. Hovering an unfocused scaled window must map correctly.
- [ ] Walk subsurfaces up to their root surface before resolving the window,
      and convert the local coordinate through the subsurface's offset and the
      xdg geometry. A pointer event on a subsurface has subsurface-local
      coordinates and its owner view is a `CSubsurface`, not the window.
- [ ] Popups, layer surfaces, lock screen surfaces and cursor surfaces are not
      scaled; leave their coordinates alone.
- [ ] Use the same monitor, anchor and `s` as the renderer, including aim
      correction from goal to current position during animations.

### 6.2 Hit-testing

- [ ] The real box is larger than the drawn box. Hit-test against the **drawn
      box** for floating scaled windows, otherwise clicks in the dead area
      around the window send coordinates outside the client's surface.
- [ ] If the top candidate is a scaled window and the point is outside its
      drawn box, retry the hit test behind it; do not simply drop the click.
- [ ] Always accept a hit that is on one of the window's popups (popups are not
      scaled).
- [ ] After a button is pressed, the client's implicit grab continues to
      receive motion outside the drawn box; remapped coordinates may then fall
      outside the surface. That matches an unscaled window and is not a bug.

---

### 6.3 Interaction edge cases

The press/threshold/release, tiled-drag, focus-damage and popup-anchor invariants
that every port must test are listed in `docs/design/interaction-edge-cases.md`.

---

## 7. Text legibility

- [ ] Treat legibility as a product constraint, not a rendering bug: a window
      scaled to `s` is `s` times smaller. At `s = 1/9` a terminal is physically
      unreadable; no filter changes that.
- [ ] Downscale with a real filter. Minimum: generate a **mip chain** on the
      source and sample it with `GL_LINEAR_MIPMAP_LINEAR`; plain bilinear on a
      1x source at `s ≈ 0.4` drops texels and breaks glyph shapes.
- [ ] Restore the texture filter after the draw if the source buffer is
      pooled/shared.
- [ ] True supersampling is platform-dependent. The Hyprland transformer API
      caps the offscreen source canvas at the window's real pixel box and the
      client renders at 1x, so no implementation can add source resolution
      there without hooking the transformed-window renderer and temporarily
      raising monitor scale (fragile; also breaks blur mattes). If a future
      compositor offers a higher-resolution intermediate, use it; otherwise
      document the limit.
- [ ] Consider a tuning knob for a **minimum effective scale** or a
      "readable stash" mode if users need to read stashed content.
- [ ] Scaling must not blur the focus band: at `s = 1` the window must be
      pixel-identical to normal rendering (no offscreen pass, no filtering).

---

## 8. Lifecycle and performance

- [ ] Cache the grid texture per monitor; cache the highlight texture per
      monitor/row-set. Rebuild only on relevant changes.
- [ ] Do not allocate a new offscreen buffer or texture per frame unless the
      compositor pools them anyway; reuse.
- [ ] If the compositor drops inactive transforms/effects on position updates
      (Hyprland does), re-attach the scaling effect before the next render.
- [ ] Remove the window's effect/transformer before unloading the
      implementation; the vtable lives in the plugin/shared object.
- [ ] When the feature is disabled, restore full-size rendering, drop caches,
      and damage the screen so the change is visible immediately.
- [ ] A window at `s = 1` must take the normal rendering path (no offscreen
      copy) and must not block direct scanout.

---

## 9. Known limits / non-goals

- Popups are not scaled (in Hyprland, transformers only affect the main pass).
  Top-level popups must open at the drawn parent anchor; nested popups translate
  with their parent popup.
- Text resolution cannot exceed the client's buffer resolution.
- Window snapping and layout logic still operate on the real box.
- The overlay texture in the current plugin does not handle monitor rotation.
- The interactive footprint follows the drawn box for normal hits, but an
  active implicit grab spans the pointer until release.
- Only floating windows are in scope; tiled layouts are not part of the
  concept.

---

## 10. Acceptance checklist

Observable tests on a live session:

- [ ] A floating window moved from the band into the stash shrinks smoothly and
      keeps updating (video, terminal cursor, animations).
- [ ] The client is never reconfigured: no reflow, no text re-wrapping, no
      change in `hyprctl clients` size/position (or the platform equivalent).
- [ ] At the horizon `s = 1`; halfway through the stash `s = 1/3`; at the
      bezel `s = 1/9` (with defaults).
- [ ] The grid has straight verticals, bowed rows, square cells, uniform line
      weight, and stays aligned with the field at every monitor size/scale.
- [ ] Dragging a window highlights the correct signed row band, full width,
      behind the window; lines are thicker/brighter than the grid.
- [ ] The highlight appears across the whole screen, including near the top
      edge and in the parts not covered by the dragged window, and disappears
      cleanly on release.
- [ ] In a non-zero stash, the drawn window cannot be dragged past the
      left/right **usable edge**; it can still move above and below the screen
      and be dragged to another output. A side with `band_* = 0` has no
      restriction. With no bars, docks or sidebars the usable edge is the
      monitor edge.
- [ ] With a sidebar reserving space on a stashed side (including one inset by
      gaps or margins), the drawn box stops at the sidebar's inner edge. With
      `tiled_scope = focus` and no other reservation, it still reaches the
      monitor edge: the port's own stash reservation is not treated as a
      sidebar.
- [ ] The drawn box ends at the bound within 1 px, including after the
      post-clamp scale change: a window pulled inward by the clamp must not
      grow past the edge. This is checked with a wide window, where the error
      is largest.
- [ ] A window wider than the usable stash band still shrinks instead of
      parking at 1:1: its drawn outer edge stays pinned at the usable edge and
      its scale goes below 1. It is allowed to be drawn smaller than the grid
      scale at its centre.
- [ ] Opening or closing a sidebar during a drag tightens or relaxes the bound
      without moving the window on the reservation change itself.
- [ ] Grabbing a scaled window at a corner or any off-centre point keeps that
      exact drawn point under the cursor for the whole drag, including while
      the scale changes; no jump at drag start.
- [ ] Clicking/hovering inside the drawn window lands on the expected client
      pixel, including near its edges and on subsurfaces.
- [ ] Clicking in the dead area around the drawn window does **not** go to the
      scaled client; it reaches whatever is behind.
- [ ] Drawing/dragging inside an application tracks the cursor 1:1 at the
      application level (when scaled down, a full-width stroke across the
      visible window corresponds to a full-width stroke across the logical
      window).
- [ ] Text at `s ≈ 0.4` is as sharp as a mip-filtered downscale allows; at
      `s ≈ 0.17` it is expected to be unreadable.
- [ ] Loading, unloading and reloading the implementation leaves the session
      alive, windows at normal size, and no stale grid/highlight on screen.

### 10.1 Captures and snapshots

The policy is split by capture kind:

- [ ] A full-screen or region capture shows exactly what the user sees: the
      grid and the field-scaled windows. A region capture must match the same
      crop of a full capture pixel-for-pixel.
- [ ] A window/toplevel capture is pristine: the full client buffer resolution,
      no scaling, and no grid. It must not return the drawn (scaled) box.
- [ ] A snapshot used for an animation is pristine for the same reason; a
      transient menu or dialog must not change the captured window.
- [ ] Suppressing the field for a window capture must not leak into the next
      on-screen frame.

### 10.2 Live test harness

- [ ] Use a deterministic compositor set-up: solid background, fixed output
      size, a reusable test-pattern window with measurable borders, corners,
      fine patterns and pointer-event logging, plus a virtual pointer.
- [ ] Test with pixel assertions, not screenshots reviewed by eye. Keep the
      harness opt-in and isolated from the user's session.
- [ ] Record a performance baseline (compositor CPU and commit rate) before
      optimizing; do not treat a missing measurement as a bottleneck.

---

## 11. Configuration

Configuration must be hot-reloadable: editing the active file must apply
without a restart or an explicit reload command (poll mtime/size; do not parse
per frame). Numbers are floating point unless stated;
"fraction" means a fraction of the monitor's logical width on that output.

### 11.1 Layout and field

- [ ] `band_left`, `band_center`, `band_right` — widths of the three bands as
      fractions. **Zero is valid** and disables that band (a zero stash means no
      field on that side; a zero centre means the field wraps the whole width).
      The three values are normalised, so they do not have to sum to 1. If all
      three are zero, treat the centre band as 1.0.
- [ ] `edge_scale` — scale at the monitor edge; default `1/9`. Accept floats
      in `0.02 … 1.0`. `1` disables the field (no shrink), smaller values shrink
      more; clamp out-of-range values. Magnification (`> 1`) is out of scope:
      it needs a hit-test path that can reach pixels outside the real window
      box.
- [ ] Runtime enable/disable (`on` / `off`) is separate from configuration:
      disabling stops scaling and highlights but does not rewrite config.

### 11.2 Grid and highlight

- [ ] `grid_mode` — `none | grid | highlight` (0/1/2):
      - `none`: no grid and no drag highlight,
      - `grid`: grid only,
      - `highlight`: grid plus the drag highlight.
- [ ] `grid_color` — colour; use its RGB and take opacity from `grid_alpha`
      (do not silently multiply two alphas).
- [ ] `grid_alpha` — 0…1.
- [ ] `grid_thickness` — device pixels.
- [ ] `highlight_color`, `highlight_alpha`, `highlight_thickness` — the same
      three knobs for the drag rows. Highlight should remain visibly thicker
      than the grid at defaults.
- [ ] Grid/highlight caches must be invalidated when any of the above, any band
      size, or `edge_scale` changes.

### 11.3 Tiled windows

- [ ] `tiled_scope` — `full | focus`:
      - `full`: tiled layouts use the whole monitor (default),
      - `focus`: tiled layouts are confined to the centre band; the stash bands
        become reserved area so no tiled window can enter them.
- [ ] The reservation must compose with the user's own monitor reservations and
      layer surfaces rather than overwrite them.
- [ ] Changing `tiled_scope` or a band size re-lays-out tiled windows
      immediately.
- [ ] Floating windows, popups, layers and fullscreen windows are unaffected by
      `tiled_scope`.

### 11.4 Configuration mechanics

- [ ] Register values with the compositor's plugin/config system where one
      exists, so they appear in `getoption`/settings and survive reloads. In
      Hyprland this is `plugin:ultrabolic:<key>` (`plugin.ultrabolic.<key>` in
      the Lua config).
- [ ] If a native layer exists, distinguish values the user actually set from
      registered defaults. Only user-set values participate in precedence; a
      default must never mask a TOML value.
- [ ] Validate and clamp on read; never crash on an out-of-range value.
- [ ] Unknown keys are ignored with a warning, not fatal.
- [ ] Config reload refreshes values, invalidates caches, re-applies tiled
      reservations, and damages the screen so the change is visible without a
      restart.
- [ ] Document a minimal config example and the full key list.

Example (Hyprland Lua):

```lua
hl.config({
    plugin = {
        ultrabolic = {
            band_left = 0.0,
            band_center = 2/3,
            band_right = 1/3,
            edge_scale = 1/9,
            grid_mode = "highlight",
            grid_color = "rgba(ffffffff)",
            grid_alpha = 0.105,
            grid_thickness = 2.25,
            highlight_color = "rgba(ffb454ff)",
            highlight_alpha = 0.55,
            highlight_thickness = 2.6,
            tiled_scope = "full",
        },
    },
})
```

### 11.5 Config file location and precedence

The same config file must work for every implementation (Hyprland, Umbriel, KDE
and any future port), while still allowing per-compositor overrides.

- [ ] Precedence, highest first:
      1. **native compositor values that were explicitly set**
      2. `<wm-config-dir>/ultrabolic.toml`
      3. `$XDG_CONFIG_HOME/ultrabolic/config.toml`
         (fallback `~/.config/ultrabolic/config.toml`)
      4. built-in defaults
- [ ] This order is identical in **every** implementation. "Native" means the
      platform's own configuration mechanism, not a file the port invents:
      - **Hyprland**: `plugin.ultrabolic.*` values (`hl.config`, or
        `hyprctl keyword` where supported).
      - **Umbriel**: values explicitly set through its runtime config override
        mechanism if the port exposes one; otherwise this layer is empty.
      - **KDE/KWin**: KConfig values explicitly set by the user if the port
        adds them; otherwise this layer is empty.
- [ ] A platform with no native layer simply skips level 1. It must not reorder
      levels 2–4 or substitute its own file for them.
- [ ] Native values override **per key**, and only when the user actually set
      them. A registered default is not an override. This lets a user keep one
      shared TOML and add a few values in the compositor's own config.
- [ ] The WM-specific file **replaces** the shared file; it is not merged. This
      gives either one shared config for all compositors or a complete override
      for one of them, with native values layered on top.
- [ ] Per-compositor WM config directories:
      - Hyprland: `~/.config/hypr/ultrabolic.toml`
      - Umbriel: `~/.config/umbriel/ultrabolic.toml`
      - KDE/KWin: `~/.config/ultrabolic.toml` (KDE's config directory is the
        XDG config directory; the shared path is still
        `~/.config/ultrabolic/config.toml`)
- [ ] Do not read or write the compositor's own config file. `ultrabolic.toml`
      is a separate file in the same directory.
- [ ] **Do not create a config file automatically**, in any implementation.
      All files are optional; with none, use built-in defaults plus native
      values. Each port ships a commented example in its own source tree
      (Hyprland: `common/config/config.toml`; Umbriel/KDE: the port's
      documentation or examples directory), but never writes to the user's
      config directory.
- [ ] Reload the file when the compositor config reloads, on an explicit
      `reload` command, or via a file watcher. Never require a restart.
- [ ] A malformed file logs a clear error and keeps the last good values; it
      does not crash or silently reset the field.
- [ ] The chosen path is visible in status/debug output so it is obvious which
      file is active.
- [ ] Unknown keys are ignored with a warning; a future implementation can add
      keys without breaking the others.

TOML colours use `#rrggbb` or `#aarrggbb`. Native compositor values use their
own syntax (Hyprland accepts `rgba(...)`), so do not share one colour parser
between the layers.

Minimal shared file:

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
```

A computer with different stashes per compositor can keep the shared file and
add `~/.config/hypr/ultrabolic.toml` (or `~/.config/umbriel/ultrabolic.toml`)
with only the fields that differ; because that file replaces the shared one,
copy any other keys that must stay non-default.

---

## 12. Switch to widget (proof of concept)

The idea: a window parked all the way in a stash is not useful as a tiny
picture of an application. When it is pushed to the outer edge, a rule may
replace it with a purpose-built widget that shows the same information in a
readable, appropriately sized form.

### 12.1 Trigger

- [ ] A switch can only happen while a floating window is being dragged in a
      stash band (never for tiled or fullscreen windows).
- [ ] Trigger when the drawn window reaches the outer edge of the stash: its
      visual box touches or crosses the **usable edge** (with a configurable
      tolerance), or its centre passes the band's outer threshold. The usable
      edge follows the drag-bounds rule in §5: a reserved bar or sidebar moves
      the trigger inward, and the port's own stash reservation does not. The
      window must still be on the monitor before the switch; the switch is
      deliberate, not accidental.
- [ ] The trigger is opt-in per matching rule; a window with no rule stays a
      scaled window.

### 12.2 Matching rules

- [ ] Rules are ordered and the **first match wins**.
- [ ] A rule may match on `app_id` / class, title (regex or glob), and process
      name where the platform exposes it. Matching is case-insensitive by
      default.
- [ ] Each rule names the widget to show (an executable plus arguments, or a
      registered widget id) and may override widget width/height.
- [ ] Unmatched windows and rules whose widget fails to start fall back to the
      normal scaled window (never a blank slot).
- [ ] Rules are configuration, not code; adding a widget must not require a
      rebuild of the compositor/plugin.

### 12.3 Switch behaviour

- [ ] On match: hide the original window's rendering and input **without
      killing or unmapping the client**. The client keeps running with its
      state and geometry; it is simply not drawn or hit-tested.
- [ ] Show the widget in the same stash slot, at the same field scale and
      centre, so the visual transition is positionally stable.
- [ ] The widget is interactive; the original window is not, until restored.
- [ ] The hidden window must be excluded from focus cycling, hit tests, and
      direct scanout while hidden.
- [ ] Only one widget per slot; switching again replaces the previous widget.
- [ ] The switch is reversible: dragging the widget slot out of the stash (or
      an explicit restore action) dismisses the widget and restores the
      original window at its real geometry and scale.
- [ ] If the original window is destroyed, closes, or becomes fullscreen/tiled
      while hidden, dismiss the widget and forget the association.
- [ ] On disable, config reload that removes the rule, or plugin shutdown,
      restore every hidden window and dismiss all widgets.
- [ ] Never switch the same window twice in one drag without an intervening
      restore; suppress re-trigger loops.

### 12.4 Configuration

- [ ] `widget_switch_enabled` — master switch.
- [ ] `widget_edge_threshold` — how far past the stash edge (logical px or
      fraction) the drawn box must go before the switch fires.
- [ ] `widget_rules` — ordered list of `{ match = …, widget = …, width, height,
      restore = … }`.
- [ ] Widget processes are supervised: if a widget exits, restore the original
      or retry per policy, but never leave the slot empty.
- [ ] Hidden windows and running widgets survive a config reload that keeps the
      same rule; a rule change restores first, then re-evaluates.

---

## 13. Proof-of-concept widgets

Both widgets must run as separate programs so the mechanic is
compositor-agnostic; the compositor only places and scales them.

### 13.1 Terminal job widget

Purpose: replace a parked terminal with an at-a-glance job status card.

- [ ] Show whether the job is **running** or **finished**.
- [ ] Show the program/command name (the foreground process or the command
      launched by the wrapper).
- [ ] Show the elapsed runtime, updating at least once per second while
      running; freeze the final duration when finished.
- [ ] On completion show a green icon for exit code 0 and a red icon for a
      non-zero exit code (also cover signals if the platform reports them).
- [ ] Show nothing misleading when the state is unknown (e.g. the terminal
      predates the wrapper): fall back to a neutral/idle state.
- [ ] State source must be decoupled from the compositor: the relay log (with
      OSC 133 markers), a small status file, or a socket written by a
      shell/terminal wrapper, read by the widget. The widget must not need to
      inspect the compositor.
- [ ] The wrapper is optional: terminals started without it simply do not
      expose job status.
- [ ] Reopening/restoring the original terminal shows the real terminal again;
      the widget must not consume or affect the job.

### 13.2 Spotify widget

Purpose: replace a parked Spotify window with a readable now-playing card.
`gustavogamarra95/spotify-widget` is a valid starting point or direct reuse.

- [ ] Show track title, artist and album art, updating when playback changes.
- [ ] Show playback state (playing/paused) and progress within the track.
- [ ] Provide at least previous/play-pause/next controls; they operate on the
      real Spotify session.
- [ ] Read state from MPRIS (`org.mpris.MediaPlayer2.spotify`) so no API keys
      or credentials are bundled.
- [ ] Degrade gracefully when Spotify is not running or MPRIS is unavailable:
      neutral "not playing" state, no crash, no error dialog in the slot.
- [ ] Album art must be cached and must not make the widget resize the slot.
- [ ] All text is legible at the input stash size; prefer truncation with an
      ellipsis over overflow.
- [ ] The widget must not take exclusive focus from the desktop and must not
      play audio itself.

### 13.3 Widget acceptance checks

- [ ] Dragging a matching terminal to the edge replaces it with the job widget;
      the terminal process keeps running and its output is intact on restore.
- [ ] A long-running job shows a timer; finishing flips to a green or red icon
      according to the exit code.
- [ ] Dragging a Spotify window to the edge replaces it with the Spotify
      widget; play/pause and next/previous work and the visual updates within
      one track-position tick.
- [ ] Dragging the widget slot back into the normal area restores the original
      application.
- [ ] A non-matching application is never replaced.
- [ ] Killing the widget process (or Spotify/terminal) restores or neutralises
      the slot rather than leaving it blank or crashing the compositor.
- [ ] Disabling the feature or unloading the implementation restores every
      hidden window.
