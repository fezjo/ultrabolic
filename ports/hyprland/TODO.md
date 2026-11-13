# Hyprland port — task list

Working task list for the Hyprland port. Shared port edge cases: `docs/design/interaction-edge-cases.md`;
debugging/reproduction method: `docs/development/debugging-interaction-bugs.md`.
`ports/hyprland/PLAN.md` is the handoff/state document;
`docs/design/requirements.md` is the implementation-neutral checklist and the source of
truth for behaviour. Debug logging is intentionally kept while the core issues
below are open.

## First

- [x] **Automated tests.** Pure field/drag/clamp math extracted to
      `ports/hyprland/src/field_math.hpp`; CTest target covers curve anchors, band
      normalisation, zero-band cases, exact drag-scale solving, left-edge
      continuity, right-edge fold handling, and the left/right-only clamp.
      New bugs start with a failing test, then the fix.
- [x] **Live test harness.** Private nested Hyprland on a host headless output,
      solid background, reusable test-pattern client, virtual pointer and
      window-capture client. `mise run test:live:hyprland` / `mise run test`;
      see `ports/hyprland/tests/README.md`.

## Core issues

- [x] **Popup coordinates on scaled windows.** Top-level popups are translated
      to the drawn parent anchor; nested popups inherit their parent's shift.
      Covered by the `popup` live test.
- [x] **Stashed window grows while a menu/dialog is open.** Field scale, anchor,
      hit test, drag hotspot and transformer extents now use a field box that
      excludes popup-tree extents (`window_box.hpp`). Covered by the `popup`
      live test.
- [ ] **Touch input remapping.** Hooks for `sendDown`/`sendMotion` are installed
      and compile, but still need a real touch device or synthetic-touch check.
- [ ] **Drag-and-drop remapping.** Hooks for data-device enter/motion/leave are
      installed; still needs a real drag source/target.
- [x] **Resize by drawn corner/edge.** `processMouseDownNormal` starts a normal
      resize when the press is in the drawn border ring; `mouseMove` maps the
      drawn delta back to real geometry. Covered by the `resize` live test.
- [x] **Config watching.** Active file mtime/size is polled at most every 500 ms
      from the render loop; changes call `reloadAll()`. Covered by
      `config-watch`.
- [x] **Test rotation and fractional scaling.** `mise run test:live:monitor`
      runs transforms 1/2/3, scale 1.6, and combined transform+scale. Field
      scale, drawn box, grid vertical spacing and pointer mapping pass. The grid
      texture is not rotated incorrectly at these configurations.
- [x] **Fast-drag stale size / stretched text.** Clearing the drag scale
      override now damages with the override still active and again after
      clearing, so the union of the old and new drawn boxes is repainted.
      Covered by the `fast-drag` live test.
- [x] **Popup precision with CSD geometry.** The popup shift uses the renderer's
      exact real anchor: window position + floating offset - xdg geometry origin
      + popup offset. Covered by `popup` and `popup-csd` (8 px geometry inset).
- [ ] **One-frame drag damage flash** at the top/bottom screen edge. Documented
      for now; improved but not eliminated.

## Documented / decided

- [x] Magnification (`edge_scale > 1`) is out of scope; range is 0.02..1.
- [x] One-frame damage flash: documented, not scheduled.
- [x] Debug logging stays while debugging.
- [x] Config precedence: native values explicitly set > WM-local TOML >
      shared TOML > defaults. Native values overlay per key. No config file is
      created automatically.
- [x] **Screencast/snapshot consistency.** Policy: full-screen/region captures
      include the grid and scaled windows (what the user sees); window/toplevel
      captures are pristine and full-resolution. The field transformer is
      suppressed for `standalone`, `ignorePosition` and `renderingSnapshot`
      renders. Covered by `grid`, `window-capture` and `unload` live tests.

## Widgets / other ports (after core)

- [~] Switch-to-widget mechanic: implemented in `ports/umbriel/` with ordered
      app-id/title/process regex rules, hide without unmap, placement in the
      original slot, focus/hit-test exclusion, supervision, and restore on
      drag-back/exit/rule change. Live tests cover the switch, non-matches,
      process matching and the real terminal widget. Hyprland and KDE still
      need it.
- [x] Umbriel visual field: grid, floating scaling, pointer remap/hit test,
      highlight/clamp, config seeding (`ports/umbriel/`).
- [ ] KDE/KWin port: implemented in `ports/kde/`; nested render, grid with a
      real Plasma desktop and Quickshell layer background, config reload,
      titlebar/Alt/native CSD drag, pointer mapping, dead-area rejection, right
      clamp, decoration buttons and tight clipping verified on KWin 6.8.2.
      Not yet ported: popup translation, touch/DnD, drawn-edge resize,
      `tiled_scope = focus`, widgets, and rotation. Live-session performance
      and left/two-sided clamp still need a pass.
- [ ] Real Spotify test; real terminal drag-to-stash test with a wrapped job
      (the terminal widget itself runs in the Umbriel live suite).

## Review leftovers

- [ ] Band-sized highlight texture instead of full-monitor per row change.
- [ ] Per-monitor vline cache instead of a global.
- [ ] Field-sample helper (single centre/scale predicate across render/input).
- [ ] Gated debug logging (keep enabled now).
- [ ] Touch/DnD and snapshot requirements reflected in `docs/design/requirements.md`.

## Performance (measure before optimizing)

- [x] **Benchmark the current implementation before changing it.**
      `mise run hypr:bench` (nested Hyprland, continuously damaged test window).
      15 s run, one core = 100%, baseline is the plugin **unloaded**:
      unloaded 32.3%, loaded-off 32.0%, grid-only 32.7% (+0.4pp),
      focus 31.4% (-0.9pp), scaled 28.3% (-4.0pp), scaled+grid 28.3% (-4.0pp).
      The ~30% is the nested test compositor + animated client, not the plugin.
      The plugin's marginal cost is under 1 point for the grid and negative for
      scaled windows (fewer pixels are drawn). Do not optimize the plugin on the
      basis of the total number; profile only real-session regressions.
- [ ] Measure the cost of mip-chain generation on first minification, the
      per-frame grid/highlight pass, and the transformed-window offscreen pass
      separately.
- [x] **KDE headless benchmark.** `mise run kde:bench`: 1920×1080, 60 fps
      animating client, 8 s × 2. KWin CPU 5.7% loaded-off, 6.2% grid-only,
      6.2% scaled, 6.0% scaled+grid, 6.0% scaled+grid without mips; no frame
      drops. Differences are within noise at this workload.

## Hyprland open bugs (reported live, latest build)

- [x] **Release inside the stash grows the window; Super+click jumps; first
      1 px drag moves toward the centre.** Root cause: the drag position write
      added `fieldBox.pos - windowPos` to a value already in field-box
      coordinates, double-counting decoration extents. The first move jumped by
      `2 * extents`; later moves looked normal because the constant offset
      remained. Fixed with `fieldOffset = windowPos - fieldBox.pos()` and the
      matching inverse for clamp reconciliation. Case study:
      `docs/development/debugging-interaction-bugs.md`.
- [ ] **Popup placement in real apps.** Synthetic, nested and CSD tests pass;
      live right-click menus are still off. Anchor comes from
      `CXDGPopupResource::applyPositioning`; constraint flips/slides and
      non-pointer anchors still need real-app evidence.
- [ ] **Tiled drag.** No plugin code writes tiled geometry now, and the
      press-time reservation drop was removed. A control test (field on vs off,
      full vs focus) is still missing; live report says tiled windows still end
      up in the wrong place.
- [ ] **Focus highlight is partial.** Full-box damage was added on focus change,
      but the live report still shows half a border/highlight until a later
      repaint.
- [x] **Turning off.** Reported resolved on the latest build: grid removal,
      reservation drop and retiling work. `off-restores` stays as the regression
      test.
- [x] **Accidental border resize while dragging.** Reported resolved on the
      latest build after gating on `general:resize_on_border` and focusing the
      window when enabled. `resize` stays as the regression test.
- [ ] **Popup/menu logs after the latest reload:** no `popup:` line was logged
      after the newest init, so the live menu may not be an xdg_popup. Confirm
      with the owning app before changing popup code again.
