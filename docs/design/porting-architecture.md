# Porting architecture

How to implement the ultrabolic field in a compositor that was not written for
it. Behaviour lives in [`requirements.md`](requirements.md), interaction cases
in [`interaction-edge-cases.md`](interaction-edge-cases.md), debugging method in
[`../development/debugging-interaction-bugs.md`](../development/debugging-interaction-bugs.md).

Evidence base: Hyprland (render transformer plus function hooks,
`ports/hyprland/src`), KDE/KWin (offscreen effect plus input filter,
`ports/kde/src`), Umbriel (layout-mode patch, `ports/umbriel`). Read them for
the hooks they use, not as templates.

## 1. Core model

### 1.1 Field

One-dimensional along x, sampled per window:

```
u    distance outside the focus band, 0 at the band edge, 1 at the output edge
p(u) 4u² − 5u³ + 2u⁴
s    edgeScale ^ p(u), clamped to [minScale, 1]
```

Bands are configured as weights, normalised by their sum to the output width;
zero disables a side. Curve, anchors and band rules are normative in
[`requirements.md`](requirements.md) §1 and §11. No y component: adding vertical
falloff changes the grid metric and the drag solver together.

### 1.2 Three values, one function

| Name | Definition | Space |
|---|---|---|
| **Field box** `F` | Real geometry plus the window's own decorations and borders; popup-tree extents excluded | logical, output-local |
| **Effective scale** `s` | Field scale at `centre(F)`, capped by the outer-edge fit rule, clamped to `[minScale, 1]`, replaced by the active drag override | scalar |
| **Drawn box** `D` | `centre(F) + (F − centre(F))·s` | logical, output-local |

```
centre = F.centre()
D      = {centre + (F.topLeft - centre)*s, F.size*s}
```

Invariants:

- `F` excludes popups. A menu must not move, grow or re-anchor the drawn window.
  Hyprland: `windowFieldBox()`. KWin: `visibleGeometry()`. Umbriel: surface tree
  plus chrome.
- Anchor is the centre of `F`, never the surface centre and never `D`'s top-left.
  Asymmetric decorations separate these by several pixels.
- `D` is derived, never stored independently. Two copies disagree after the
  first change.
- The drag override is an input to `s`, not a parallel scale. Render, hit test,
  input, clamp and damage read the same value.

Neutral API:

```
Bands  bands(shape, outputWidth)
double scaleAt(shape, x, outputWidth)
double fitScaleAt(scale, centreX, fieldWidth, usableL, usableR, clampL, clampR, shape)
double solveDragScale(shape, anchorX, a, outputWidth, previous, fitArgs...)
Span   highlightBand(layout, kc, span, sMin)   // exact shape is port-specific
```

`fitScaleAt` is the wide-window rule: cap the scale so the drawn outer edge sits
on the usable edge, never below `minScale`. It belongs to the field function,
not the clamp, because render and hit test must see it.

The drag equilibrium is implicit:

```
a      = F.w/2 − hotspot.x          (hotspot in field-box units)
centre = pointer + a·s
s      = effectiveScale(centre)
```

The map folds when a right-edge grab crosses the horizon. Bracket roots and pick
the one nearest the previous scale; do not iterate `s ← scaleAt(centre)`
directly (loop gain > 1 for wide off-centre grabs). Hyprland and Umbriel both
use the bracketing solver.

### 1.3 Why geometry is never rewritten

The concept is a picture transform: the client keeps its real size, the
compositor draws that picture smaller.

- No configure/resize may be caused by the field, or toolkits reflow: rewrapped
  text, appearing scrollbars, changed layouts.
- Real geometry stays the layout's; snapping, tiling, placement and window
  listings keep reporting the real box.
- Clipping the surface instead of transforming the pass yields a full-size frame
  around a cropped image. Hyprland's size/position swap did exactly that.
- Render-time scaling forces three extra subsystems: input coordinate remap,
  hit test against `D`, and damage of `D`.
- Captures split: output/region shows the field, window/toplevel is pristine.
  That needs an explicit suppression flag in the render path.

## 2. Layers

```
                config (TOML + native)
                         |
                         v
 +------------------ pure field math ------------------+
 | bands, p(u), s(x), fit cap, drag roots, row band    |
 +--------------------------+--------------------------+
                            |
                            v
 +-------------------- compositor adapter -------------+
 | field box, outputs, usable edges, window/stack      |
 | order, reservations, lifecycle signals              |
 +----+-------------+-------------+-------------+------+
      |             |             |             |
      v             v             v             v
  transform      input remap    hit test      drag/clamp
  (render)                                     |
      |             |             |             |
      +-------------+------+------+-------------+
                           |
                           v
                  overlay rendering
                  (grid + highlight)
                           |
                           v
                  widgets / lifecycle
```

Arrows are calls downward. Nothing above the adapter calls a compositor API;
everything below the adapter is compositor-specific. The pure layer compiles
and tests without compositor headers.

| Layer | Responsibility | Invariants |
|---|---|---|
| Pure field math | Curve, bands, fit cap, equilibrium solver, drawn/real conversion, row band | No compositor types. Deterministic. Solver returns nearest root, or best approximation when none exists. |
| Compositor adapter | Resolve window, `F`, output, usable edges, focus/stack order, config, lifecycle | One definition of `F` and usable edges. Never leak raw geometry to callers that should use `F`. |
| Render/transform | Draw the whole pass at `s` around `centre(F)`; normal path at `s ≥ 0.999` | Shared scale; source canvas covers `F` only; filter restored; capture suppression. |
| Input remap | Map pointer/touch/DnD local coordinates through the inverse drawn transform | Same anchor. Resolve from the event surface, walking subsurfaces to root. Popups and layers untouched. |
| Hit test | Return the window whose `D` contains the point; fall through dead areas | Never hit `F` for a scaled window. Popup hits always accepted. Implicit grabs continue after press. |
| Drag/clamp | Keep the grabbed drawn point under the pointer; solve scale; write only the clamp; damage old+new `D` | No write before threshold. One hotspot. No y clamp. Zero band → no clamp. Final geometry and scale agree. |
| Overlay | One cached grid texture per output; one cached highlight texture, ideally band-sized | Device-pixel pass boxes, logical geometry, complete cache key, explicit band damage. |
| Config | Parse both layers, validate, hot reload, report active path | One schema; native overrides only when explicitly set; malformed keeps last good values. |
| Widgets | Replace a matching hidden window with a standalone card in the slot | Original remains mapped; excluded from hit/focus/scanout; one card per slot; every exit restores and clears transient state; a config-driven restore stays passive. |
| Lifecycle | Install/remove hooks, restore state, clear caches, survive unload | Ordered, complete teardown; no call into unmapped code. |

The adapter owes every layer: `fieldBox`, `scale` (override included),
`drawnBox`, `usableEdges`, `outputOf`, `windowAtPoint`, paint order,
`isFieldWindow`, and a rectangle damage primitive with a full-output fallback.
If usable edges are unavailable, the clamp degrades to the monitor box; say so
in the port docs and never infer a sidebar from an app id.

## 3. Capability matrix

Determine this before writing code.

| Capability | Hyprland | KWin | Umbriel / sway-like | If absent |
|---|---|---|---|---|
| Scale whole window pass | `Render::IWindowTransformer`, offscreen includes decorations | `OffscreenEffect` + `apply()` rewrites quads | Layout/scene node carries scale | No field; see fallbacks |
| Draw behind windows | Render stage after wallpaper + `CTexPassElement` | `paintWindow` before first non-desktop window | Scene layer above wallpaper | Draw after wallpaper if a stage exists |
| Pointer focus + motion | Hooks on seat focus and pointer resource | `InputEventFilter`, re-delivers via seat | Compositor-owned input path | Pointer mapping impossible → not interactive |
| Hit test override | Hook `windowAt` | Filter runs before KWin hit resolution | Compositor-owned | No dead-area fallthrough |
| Drag interception | Drag controller hook | Input filter + per-frame `move` re-assert | Layout owns the drag | Reposition fights the compositor |
| Foreign reserved area | Monitor reserved area (static + layer-shell) | `clientArea(PlacementArea)` | Layout usable area | Clamp uses monitor edges |
| Tiled-area reservation | Reserved area + layout invalidation | No public per-output area → `tiled_scope` unimplemented | Native, layout is patched | `tiled_scope = focus` unavailable |
| Popup anchor translation | Hook popup coords relative to parent | Popups are separate windows, no public anchor hook | Popup layout in compositor | Popup opens at real anchor |
| Capture suppression | `standalone`/`ignorePosition`/snapshot context | Window capture path pristine by default | `m_captureScene` split implemented, untested | Field leaks into captures |
| Safe unload | Remove transformers before `dlclose` | Effect unload destroys filter/redirects | Rebuild without patch | Crash or stale texture |

Verify each row against installed headers (`/usr/include/hyprland/src` for
Hyprland) and mark anything unconfirmed as "verify against the compositor API".

### 3.1 Viable shapes

**Window transformer.** The compositor already renders a pass offscreen for
effects. Implement the interface, return drawn extents, map the requested
visible slice back to the real source. Cheapest correct route: the compositor
owns the offscreen lifecycle, damage and filters.

**Paint effect.** Redirect the window, draw to a texture, rewrite quads in
`apply()`. The same effect can own input because KWin lets it run before its own
interaction filters. Cost: native move/resize must be taken over or suppressed;
popups are separate windows outside the effect.

**Layout engine.** Patch the scene/surface tree so subsurfaces, xdg geometry and
chrome carry the scale. Cleanest model — reservations, tiling scope, popups,
touch and damage live in one code path — at the cost of maintaining a fork.

### 3.2 Fallbacks and costs

| Fallback | Buys | Cost |
|---|---|---|
| Configure/resize and let the client reflow | No render API | Rewrapped text, changed UI; not the concept |
| Clip the main surface, leave decorations | Bare compositor | Full-size frame around cropped image, stale pixels (Hyprland dead end) |
| Snapshot/thumbnail overlay, hide real window | Overlay-only APIs | Not live, not interactive, breaks video/cursor; kwin-canvas needs windows off-screen |
| Nested/proxy compositor | Full control | Latency, input indirection, another compositor in the stack |
| X11 pixmap compositing | Works on X11 | Clients unaware, input still needs remap/warp, CSD/shape handling manual |
| Overlay only (grid) | Render diagnostic | Not a port |

If none of the first three is available, stop and report the missing capability.
Do not ship a fallback that sends configures.

## 4. Event and state flows

### 4.1 Render frame

```
frame event for output O
  +-- fields = eligible windows on O
  +-- per window: F, s, D
  |     s >= 0.999 -> normal path, detach transform/effect
  |     else       -> ensure attached (re-attach if dropped), extents = D
  +-- overlay: rebuild grid on key change; rebuild highlight on row change;
  |            damage old/new band on change
  +-- compositor draws wallpaper, overlay, windows
  +-- standalone/snapshot/window-capture renders suppress the field
```

The transform is re-attached **before** forwarding the render call when the
compositor drops inactive effects on position updates (Hyprland does). The
source canvas contains `F`, not popup extents. `s ≥ 0.999` allocates no
offscreen buffer.

### 4.2 Pointer motion

```
device motion -> compositor resolves surface S, local point L (real space)
  +-- root = walk subsurface chain to toplevel
  +-- w = adapter.windowFor(root)
  +-- if w is scaled and S belongs to w:
  |     L' = anchor + (L - anchor)/s         (anchor = centre(F))
  |     deliver L' to S
  +-- else deliver L unchanged
```

Resolve from the event surface, never from focus: hovering an unfocused scaled
window must map. Touch down/motion use the same conversion; touch-up carries no
coordinates. Popups, layers, lock and cursor surfaces stay unmapped. During a
drag use the override scale so hover, drawing and visible size agree.

### 4.3 Drag begin / move / end

```
press
  |  record press point, F, scale; NO write, NO override, NO reservation change
threshold reached
  |  hotspot = (pointer - D.topLeft)/s        (drawn-box local)
  |  fieldOffset = windowPos - F.topLeft
motion
  |  a = F.w/2 - hotspot.x
  |  target = solveDragScale(...)             (nearest root)
  |  s' = advance override toward target, or exact solve
  |  topLeft = pointer - hotspot*s' - F.size*(1-s')/2
  |  pos = topLeft + fieldOffset
  |  pos = clampX(pos, pointer, s')           (no y clamp)
  |  recompute s' at the clamped centre; they must agree
  |  write pos only if changed; damage old and new D
release
  |  settle scale/position; damage with override, clear, damage again
  |  clear hotspot and row highlight
```

Press and release use the same stored hotspot and equations. A rate-limited
override is allowed only if the position formula uses the scale that was last
drawn. A fast drag that stops must not leave the old size.

### 4.4 Config reload

```
trigger (mtime/size poll, watcher, compositor reload, explicit command)
  +-- parse into a temporary; on error log and keep last good
  +-- validate/clamp
  +-- swap snapshot atomically
  +-- invalidate overlay texture keys for all outputs
  +-- reapply/drop tiled reservations; invalidate layout if changed
  +-- reconcile widget rules (restore first, re-evaluate)
  +-- damage every output
```

Never parse per frame. Never rewrite window geometry because a value changed. A
malformed file is not a reset to defaults.

### 4.5 Disable / unload

```
disable: stop field work -> clear overrides -> clear highlights
         -> restore widgets -> drop reservations -> clear caches -> damage all

unload:  stop timers/listeners -> cancel drag/resize -> restore widgets
         -> clear overrides -> remove transforms/effects while module is mapped
         -> drop reservations -> clear caches -> damage all -> unregister commands
```

Transformers/effects must be removed before the shared object is unmapped; their
vtable lives in the module. Hyprland also requires explicit event-loop timer
removal: the loop keeps a strong reference and would later call unmapped code.

## 5. Scenario checklist

| # | Scenario | Observable check |
|---|---|---|
| 1 | Focus band | `s = 1` uses the normal path, no offscreen pass |
| 2 | Stash | Continuous shrink, window stays live and interactive |
| 3 | Clamp with reserved areas | Drawn box stops at usable edge; inset bar/sidebar counts; own reservation excluded |
| 4 | Wide window | Outer edge pins to usable edge, scale below 1, never parks at 1:1 |
| 5 | Multi-monitor | Destination band/width/reservations used; horizontal exit not blocked |
| 6 | Fractional scale + rotation | Box, grid, pointer and overlay damage agree in framebuffer space |
| 7 | Popups | Not scaled; top-level at drawn anchor; nested inherit one translation; parent does not grow |
| 8 | Subsurfaces | Event reaches root window and is mapped through offset and xdg geometry |
| 9 | Touch / DnD | Down/motion and DnD mapped; up/leave need no mapping |
| 10 | Resize from drawn edge | Delta divided by `s`; drawn edge tracks pointer |
| 11 | Captures / screencasts | Output shows field; window capture pristine; no leak to next frame |
| 12 | Widgets | Hidden without unmapping; 1:1, interactive, one per slot; restores on every exit path |
| 13 | Disable / unload | Immediate full-size redraw, no stale overlay, session survives, no callback after unload |
| 14 | Config | Both paths, native overrides, hot reload, malformed keeps last good |

## 6. Gotchas

Symptom → cause → prevention. See §8 for the regression layer.

| Symptom | Cause | Prevention |
|---|---|---|
| Grid offset/stretched on HiDPI or rotation | Device-pixel pass box vs logical stroke geometry | One conversion helper; texture at `transformedSize`, strokes divided by device scale, framebuffer coordinates on rotated outputs |
| Content grows vertically near top/bottom edge | Transformer stretched full drawn box over the visible slice | Destination is the visible output slice; map it back to the source region |
| First motion jumps to screen centre | Decoration extents double-counted | `fieldOffset = windowPos − F.topLeft`, added exactly once; assert the invariant |
| Transform stops after the window moves | Compositor drops inactive transforms on position update | Re-attach before every render; never assume it survives |
| Scaled outline freezes after focus/animation | Compositor damages the real border ring only | Damage `D` on focus change and border-damage events |
| Tiled popup appears under a floating window | Popup pass drawn before floating pass | Defer and replay the popup pass after floating; match input order |
| Highlight tails / old rows | Damage covers only the moving frame | Damage the whole band on row/drag change; clear on the release signal |
| Highlight missing near the top | Band computed at `s = 1` only | Four-corner bbox over `(k_min/max, sMin/1)`, clamped to output |
| Full size returns mid-drag at horizon | Override cleared at `s ≥ 1` during drag | Keep override for the whole drag; clear only on release |
| Release changes size/position | Release recomputed from different state | Same hotspot and equations; settle before clearing; damage before and after |
| One-frame flash at drag start/end | Rate-limited scale applied after position/damage | Scale first, then position and damage; damage old and new `D` |
| Cursor feedback loop | Cursor warped into field space, absolute positions read back | Never warp; if unavoidable, drive the drag from raw relative deltas |
| Window lags the pointer | Current vs goal geometry mixed | Use goal/current consistently; add `(goal − current)` during animation; re-assert target while held |
| Popup 40+ px off | Anchor taken from mapped pointer, not real popup anchor | `realAnchor = windowPos + floatingOffset − xdgGeometryOrigin + popupOffset`; shift by `(realAnchor − centre)(s − 1)` |
| Config value ignored | Reading registered default instead of "set by user" | Native values only when explicitly set; default must not mask TOML |
| New WM-local config does nothing | Watcher watches the file, not its directory | Watch both candidate paths and directories; poll mtime/size off the frame path |
| Reload builds stale textures | Cache key misses transform, scale, shape, colour, thickness or rows | One key per texture with every input; revision counter for global invalidation |
| Mushy downscale / broken glyphs | Bilinear on a 1× source at `s ≈ 0.4` | Mip chain when minifying; `GL_LINEAR_MIPMAP_LINEAR`; restore filters |
| Focus band looks blurred | Offscreen path taken at `s = 1` | `s ≥ 0.999` uses the normal path; do not block direct scanout |
| Hidden widget still gets input/focus | Hide-render does not remove it from hit test/stack | Exclude hidden originals from hit, focus cycling and scanout |
| Click reaches a hidden window or one on an invisible workspace | An input path used its own window filter | One predicate for hit test, resize edges, popup owners and fallthrough; include workspace visibility, input acceptance, hidden and modal state |
| Band split changes after a config edit | Each band was clamped independently | Bands are weights: clamp at zero, normalise by the sum |
| Widget card collapses, or restored windows jump off-screen | Client min/max size hints were cast as sizes; an unset maximum may arrive as a huge sentinel (for example `DBL_MAX`) and the cast is undefined | Treat a maximum at or beyond the output as no constraint; keep the arithmetic in the hint type and convert once, bounded by the output |
| Config reload steals focus or restores at a stale scale | Restore always activates and transient per-window state survives | Config-driven restores do not raise or focus; clear transient state on every restore |
| Widget supervision stops while idle | Driven by frame or animation ticks | Use an explicit timer; frame ticks may stop when nothing animates |
| Dead-area click reaches scaled client | Hit test against `F` | Hit `D`; when top candidate is scaled and outside `D`, continue behind; test two overlapping dead areas |
| Drawing reaches only central area | Only focus acquisition mapped; motion raw | Hook enter, motion, touch down/motion, DnD; resolve from event surface |
| Unload crashes compositor | Transformers/effects/timers reference module code | Ordered teardown while mapped; remove timers explicitly |
| Window capture contains grid | Suppression flag missing or reset too early | Suppress for the whole capture call, restore afterwards |

## 7. Ownership rules

### 7.1 One drag session

One object owns: window, kind (move or resize), widget flag, hotspot, field
box, field offset, previous scale, override, clamp result, threshold state.
Hyprland stores this in `SDragSession` (`drag.hpp`); input writes the move and
resize fields, widgets marks the card, and one `endDragSession()` runs the
release path. Move and resize are different fields of the same record, not
parallel records: only one can be valid, and starting either clears the other.
KWin adds a press snapshot that feeds the move state; only the move state writes
geometry.

Duplicated: two writers alternate the override (flicker); native move pulls the
window back to the real pointer; release takes scale from one path and position
from another (grows on release).

### 7.2 One drawn-box helper

One function computes `D` from `F` and `s`; render, hit test, input, clamp,
resize edges, widget pinning and debug output call it. Hyprland uses
`scaledFieldBox()` for all of these. KWin still repeats the expression in
`drawnBox` and `drawnRect`; new code should call one helper. Duplicated, one
copy includes popups and another does not, so a menu changes hit area or damage
but not the image.

### 7.3 One config schema

One `Config` struct, one parser per syntax, one precedence implementation.
Colours stay separate: `#rrggbb` in TOML, `rgba(...)` natively. Duplicated: two
defaults drift, a native default masks TOML, hot reload updates one copy, a
malformed file resets the field.

Bands are weights, not fractions of the output: validate at zero, then
normalise by the sum. Clamping each band to 1 independently turns a valid
1:3:0 split into 1:1:0.

### 7.4 One cache key per texture

Grid and highlight are separate. Each key contains output identity, logical and
device size, transform, shape, colour, alpha and thickness; the highlight adds
`kc`/`span`. Do not key the grid on its mode: the texture is mode-independent,
so a mode toggle would rebuild it for nothing. Global invalidation uses a
revision. Duplicated or incomplete: drag rebuilds the grid every motion, or a
rotation/scale change reuses a texture built for the old framebuffer.

### 7.5 One teardown path

Disable and unload are separate states sharing one ordered teardown. Every
subsystem registers a cleanup step; nothing relies on module destructors.
Duplicated: listeners go but a timer or transformer stays, and the next frame
calls unmapped memory. Hyprland timers are handed back with `removeTimer()`;
KWin's input filter must die with the effect.

### 7.6 One eligibility predicate

Every input path that resolves a window — hit test, dead-area fallthrough,
drawn-border resize, popup owner — uses one predicate for mapped, accepts-input,
hidden, focus policy, modal state and workspace visibility. A bespoke filter
drifts: one path can start a resize or take focus on a window the user cannot
see.

### 7.7 Hints are not sizes

Client `min`/`max` size values are protocol hints, not dimensions. An unset
maximum may reach the adapter as a huge sentinel (for example `DBL_MAX`);
casting it to an integer is undefined and can corrupt the card and every window
restored from its slot. Treat a maximum at or beyond the output as no
constraint, keep the arithmetic in the hint type, and convert once into a card
dimension bounded by the output. One interpretation and one conversion, not a
clamp at every consumer.

## 8. Testing strategy

Layer split in [`../development/testing.md`](../development/testing.md).

**Pure math (no compositor).** Anchors at defaults; band normalisation for
one-sided, two-sided, zero and all-zero; `edgeScale` clamping and flat field at
1; drawn/real round trip for random points and scales; drag solver monotone, no
branch flip on slow horizon crossing, nearest root, best approximation instead
of NaN when no root exists; fit cap clamped to `minScale` (the outer edge can
cross the usable edge when the minimum wins); highlight band extremes at four
corners. Do not restate constants.

**Live pixels.** Private nested/headless compositor, fixed output, solid
background, shared test-pattern client, virtual pointer. Assert: focus band
pixel-identical to field-off; stash `D` within 1 px; straight verticals, bowed
rows, square cells; dead area transparent; output vs window capture split;
unload leaves no grid and normal sizes. Screenshots are for human debugging
only. Run at least one real card process, not only the synthetic test client:
toolkits differ in size hints, map timing and hover behaviour.

**Event log.** The client logs pointer/touch. Assert: first delta proportional
to pointer delta (catches constant offsets that end-state tests miss); hotspot
under the pointer at every step while scale changes; local coords consistent
with `toReal`; press without motion changes nothing; release changes no
geometry; field-off drag produces identical layout.

**Benchmark validity.** Assert the scenario actually redirects/scales before
timing; use a `loaded-off` baseline with the same client and damage rate;
medians over repeated runs; state that it is a relative render-path measurement,
not a power measurement; no capture cost inside the timed loop.

**Scale-1 assumption.** Use `s ≥ 0.999` everywhere (render, hit test, input,
damage, `active()`/`isScaled()`), never `== 1.0`. Test that band-centre pixels
match with the effect enabled and disabled, and that no offscreen allocation or
redirect is recorded.

**Regression map.** Drag jump/release → event log during gesture; popup anchor →
live off-centre popup with CSD inset; popup order → tiled menu over floating
window; highlight tails/top → mid-drag capture; grid spaces → fractional scale
and rotation; stale override → event log plus before/after pixels; stale cache →
config reload and output matrix; capture split → output vs window capture;
unload → load/unload/reload; dead area → two overlapping scaled windows.

## 9. Porting checklist

Each step is independently verifiable; do not merge them.

1. **Capability audit.** For every §3 row, record the exact header and
   function/interface, or mark it missing before designing around it.
2. **Pure maths.** Port the shared field header and tests. Verify anchors and
   solver without a compositor.
3. **Adapter, read-only.** `fieldBox`, `scale`, `drawnBox`, `usableEdges`,
   `isFieldWindow`, debug dump. Compare against the compositor's own geometry at
   `s = 1`.
4. **Overlay only.** Grid with no scaling. Validates coordinates, device scale,
   rotation and damage cheaply.
5. **Render at `s < 1`.** Attach transform/effect. Assert no configure, no
   reflow, normal path at `s = 1`.
6. **Input remap.** Enter and every motion. One screen pixel moves one client
   pixel at any scale.
7. **Hit test and dead area.** Inside `D`, outside `D`, on a popup.
8. **Drag.** Press/threshold/hotspot/override/release; assert the invariants
   from the debugging doc during the gesture.
9. **Clamp and wide windows.** Reserved area, own-reservation exclusion, crossed
   bounds, pinned outer edge.
10. **Multi-monitor, fractional scale, rotation.** Separate sessions or output
    matrix; check box, grid, pointer, damage.
11. **Popups, subsurfaces, touch, DnD.** Separate coordinate paths.
12. **Resize from drawn edges.** Delta divided by scale, usable-area clamp.
13. **Captures.** Output shows field; window pristine.
14. **Config.** Both paths, precedence, hot reload, malformed file, active-path
    reporting.
15. **Widgets.** Optional; every exit path restores. Run a real card process,
    not only the synthetic client, and assert finite, on-output geometry.
16. **Lifecycle.** Disable, re-enable, unload, reload. Damage all.
17. **Live suite and benchmark.** Add to the shared test client and the port's
    own harness; record a baseline before optimizing.

## 10. Do not do this

- **Do not write window geometry to scale.** It sends a configure and clients
  reflow. The central rule.
- **Do not swap size/position around render.** The surface clips, decorations
  stay full size, stale pixels remain.
- **Do not scale only the main surface.** Surface, subsurfaces, borders and
  shadows move as one picture.
- **Do not include popup extents in the field box.** Menus would move and grow
  the drawn window.
- **Do not anchor on the surface centre.** Use the full decoration box centre
  everywhere.
- **Do not use the pre-clamp scale for final geometry,** and do not clamp using
  the content width instead of the decorated field box.
- **Do not naively iterate the drag scale.** It bounces between full and stash
  size for wide off-centre grabs. Bracket and bisect.
- **Do not clear the drag override at `s = 1`.** The field value at the real
  centre flips the window back before release.
- **Do not warp the hardware cursor into field space** while the drag reads
  absolute positions. The warp feeds the next motion.
- **Do not rely on frame damage for the highlight,** and do not mirror row
  indices (`±k`) or compute the band at `s = 1` only.
- **Do not rebuild the overlay per cell, row segment or frame.** One cached
  texture per output, one pass per frame, real strokes.
- **Do not add a rate limit, ignore the first N pixels, or reposition on release
  to hide a wrong first frame.** Fix the conversion and add the invariant to the
  regression test.
- **Do not change reservations or layout state on press.** Wait for the drag
  threshold.
- **Do not treat an app id, namespace or class as "a sidebar".** Read the
  reserved/strut area. Do not feed your own stash reservation back into the
  clamp.
- **Do not implement `tiled_scope = focus` by writing geometry.** Reserve and
  retile, or leave it unimplemented and document it (KWin does).
- **Do not fake scaling with a QML overlay effect.** Real windows stay visible
  underneath; there is no public stop-painting hook.
- **Do not dispatch a plugin command through Hyprland's Lua `dispatch` path.**
  Register a hyprctl command.
- **Do not reload the same plugin `.so` path after a rebuild.** C++ static TLS
  keeps the previous mapping; copy to a fresh path or restart.
- **Do not parse config per frame,** treat a malformed file as defaults, or let
  a registered native default mask TOML.
- **Do not leave hidden widget originals in hit test, focus or scanout.** Hiding
  the render is not hiding the window.
- **Do not clamp normalised bands independently.** Clamp at zero and normalise by
  the sum; a weight above 1 is meaningful.
- **Do not cast a protocol size hint to an integer.** An unset maximum may be a
  sentinel; interpret it, then convert once within the output bounds.
- **Do not supervise from frame or animation ticks.** They may stop when nothing
  animates; use an explicit timer.
- **Do not let a config-driven restore raise or focus a window.** Only a
  user-caused restore activates.
- **Do not unload before removing transformers/effects/timers.** Their code
  lives in the module.
- **Do not block direct scanout at `s = 1`.** The focus band must be as cheap as
  no plugin.

## Open questions

- Field maths exists twice (`ports/hyprland/src/field_math.hpp`,
  `common/field/field_math.h`) with different root tie-breaks (`nearest
  previous` vs `preferStash`). Should all ports consume one header with one
  solver contract?
- Rotation handling is not settled: the requirements list it as a known limit
  for the current Hyprland overlay, and KWin's rotated path is unverified. Is
  the reference "texture covers transformed size" or "draw into a rotated
  projection"?
- KWin popups are separate windows with no public anchor hook. Accept detached
  popups as a port limit, or require an upstream API?
- DnD remap exists only in Hyprland; Umbriel is unverified (wlroots may already
  route it through the scaled scene). Required capability or documented gap?
- Umbriel captures use the separate `m_captureScene` for window captures; the
  split is implemented but untested. Hyprland/KWin split output vs window
  captures explicitly. Which policy is normative?
- Widget triggers differ (Hyprland dwell + push + minimum scale, KWin drawn
  edge + dwell). One trigger definition or platform-specific?
- Is a minimum readable scale part of the field function, or a tuning knob above
  it?
