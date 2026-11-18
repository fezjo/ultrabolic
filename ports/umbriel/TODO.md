# Umbriel port — task list

Current state and architecture are in [`README.md`](README.md). This list is
checked against the sibling Umbriel checkout (`0c1f125` plus the working-tree
port), not against the README claims.

Status words: **DONE** = code path plus a test or live evidence; **PARTIAL** =
code exists but a named behaviour or test is missing; **MISSING** = no
implementation; **NOT APPLICABLE** = Hyprland-plugin-only concept.

## Verified current state

- **Layout mode and reuse of scrolling. DONE.** `[layout] mode = "ultrabolic"`,
  the keybind cycle (`src/server/actions.cpp`), and the parser
  (`src/config/keybind_parse.cpp`) are wired; `createLayout()` returns
  `ScrollingLayout` for Ultrabolic (`src/layout/layout.cpp`). Every live test
  starts a session in this mode, so selection is exercised; a dedicated
  cycle-keybind test is still missing.
- **Field curve, bands and grid. DONE.** `src/layout/ultrabolic_field.h` has
  `p(u)`, `s(u)`, normalised bands and the exact drag-root solver. The grid and
  band-sized highlight are `src/layout/ultrabolic_overlay.cpp`: real Cairo
  strokes, four-corner `(k, s)` highlight band, per-output cache keyed on output
  size/device scale/config generation, and the grid is skipped under fullscreen.
  Covered by the `scale`, `grid` and `drag` live cases.
- **Floating-window scaling without reflow. DONE.** `view_ultrabolic.cpp`
  scales the surface subtree (subsurfaces included) and chrome in place; it
  never writes client geometry. `s = 1` restores the normal path. Covered by
  `scale` and `drag`, which assert the client size never changes.
- **Pointer mapping, drawn-box hit test and dead-area fallthrough. DONE.**
  Motion/enter coordinates come from the scaled scene subtree; `viewAt()` in
  `src/server/focus.cpp` retries behind a scaled window when the point is
  outside `fieldFullBox(true)`, and always accepts popup surfaces. Covered by
  `pointer` and `dead-area`.
- **Drag grab point, equilibrium solver and monitor-edge clamp. DONE for the
  covered path.** `beginFieldDrag()`/`processFieldDrag()` in
  `src/input/cursor.cpp` record the press-time drawn hotspot, solve the exact
  equilibrium, drive a per-view override and clamp the drawn box to the
  monitor edge. `damageFieldBoxes()` damages the old and new boxes. Covered by
  the mid-drag assertions in `drag`; first-motion and release invariants are not
  covered (Open).
- **Top-level popup anchoring. DONE.** `applyFieldPopupTransform()` translates
  the top-level popup to the drawn parent anchor and scales only the popup
  offset; nested offsets inherit through the parent tree. Covered by `popup`
  for a single top-level popup. Nested/CSD/flip cases are not covered (Open).
- **Config precedence and file watching. DONE.** `resolvePath()` in
  `ultrabolic_config.cpp` prefers `$XDG_CONFIG_HOME/umbriel/ultrabolic.toml`
  and falls back to `$XDG_CONFIG_HOME/ultrabolic/config.toml`; the WM-local file
  replaces the shared one, and no file is created automatically. The file is
  stat-polled at most every 250 ms and is also re-read on an Umbriel config
  reload. Watching is covered by `grid`, which rewrites `grid.mode` and waits
  for the change; precedence (local replaces shared, shared fallback) has no
  test yet.
- **`tiled_scope` composition. PARTIAL.** `Workspace::effectiveStruts()` adds
  the stash bands to the configured struts, and `tiledArea()` composes them with
  layer-shell exclusive zones. No live test enables `tiled_scope = focus`; the
  disabled-field and re-layout cases are wrong (Open).
- **Display matrix. DONE on the headless backend.** `tests/displays.py` covers
  fractional scale `1.5`, a `90°` output, and two outputs side by side with the
  window moved between them and back. It asserts drawn box, no reflow, grid
  presence and pointer mapping. It does not assert grid orientation, and the
  two outputs have the same size/scale (Open).
- **Switch-to-widget core mechanic. DONE, reliability PARTIAL.**
  `src/layout/ultrabolic_widgets.cpp` implements ordered case-insensitive
  app-id/title/process regex rules, launch of a standalone widget, hiding the
  original with `setNodeEnabled(false)` rather than unmapping it, exclusion from
  focus/hit tests/cycling, placement pinned to the monitor edge,
  `ULTRABOLIC_WIDGET_PID`, exit supervision, and restore on widget exit,
  drag-back, rule removal/disable and original destruction. Live cases:
  `widget`, `widget-drag-back`, `widget-nonmatch`, `widget-regex-match`,
  `widget-process-match`, `widget-rule-removal`, `widget-program`. The terminal
  widget program is real (`widgets/terminal/terminal_widget.py`) and reads the
  foreground process from `/proc`; `widget-program` asserts that. The daily
  session still does not trigger reliably (Open).
- **Performance baseline. DONE for the headless harness.**
  `tests/bench.py` measures off/grid/1:1/scaled scenarios; the README records
  the results (grid and scaling are inside the forced-screencopy noise). A live
  daily-session measurement is still missing.
- **Logging. DONE.** There are no per-frame Ultrabolic log lines. The port adds
  only the active config path (`ultrabolic_config.cpp`) and one line when a
  widget switch starts plus one when the card is up (`ultrabolic_widgets.cpp`);
  layout changes also log through the normal
  workspace path. The old “info logging still on” item is stale.

## Open

### P1 — correctness

- [ ] **Clamp to the usable edge, not the monitor bezel. PARTIAL.**
      `ultrabolic::clampScaledX()` takes only `monitorX`/`monitorWidth`
      (`src/layout/ultrabolic_field.h`), and `processFieldDrag()` passes
      `output->layoutBox()` (`src/input/cursor.cpp`). Bars, docks and sidebars
      therefore do not move the bound. Read `Output::usableArea()` (layer-shell
      exclusive zones) plus the workspace struts, subtract this port's own
      stash reservation, and pass the resulting usable x/width into the clamp.
      Re-evaluate it on every motion without writing geometry when only the
      reservation changes. The switch trigger and the widget pin must use the
      same usable edge: `dragTick()` and `pinWidget()` currently use
      `output.layoutBox()` (`src/layout/ultrabolic_widgets.cpp`), so a sidebar
      on the stashed side would be ignored. Verify with a layer surface that
      reserves a non-zero zone *inset by a gap*, a sidebar on the non-stashed
      side (must not clamp a zero band), `tiled_scope = focus` alone (must
      still reach the monitor edge), and a sidebar toggled mid-drag.
      Acceptance: requirements §5, §10 and §12.1; interaction-edge-cases
      “Reserved edges”.
- [ ] **A config edit does not re-apply the field to live windows. PARTIAL.**
      A generation change invalidates the overlay, but `Server::refreshUltrabolicOverlay()`
      (`src/server/server.cpp`) never calls `refreshFieldForMove()` on mapped
      floats and never marks an arrange on Ultrabolic workspaces. Editing
      `edge_scale` or a band leaves a parked window at its old drawn scale until
      it next moves/commits, and editing `tiled_scope` or band values leaves
      tiled geometry stale. Fix: on a generation change, resample every mapped
      eligible float, mark every Ultrabolic workspace for arrange, and damage
      the old and new drawn boxes. This also covers config reload of
      `[field] enabled`. Test: park a window in the stash, rewrite
      `edge_scale`/`band_*`, screenshot without moving the pointer or the
      window; then edit `tiled_scope` with a tiled window present.
      Acceptance: requirements §11.3–§11.5 and “Turning the field off”.
- [ ] **A malformed TOML falls back to built-in defaults, not the last good
      values. PARTIAL.** `parse()` catches `toml::parse_error` and returns the
      default-constructed `UltrabolicConfig` (`src/layout/ultrabolic_config.cpp`);
      `reload()` then accepts it. This contradicts the README and requirements
      §11.5, and silently disables widgets. Make `parse()` return
      `std::optional<UltrabolicConfig>` (or a success flag) and keep
      `s.config` unchanged on failure, with one clear warning. Add a live/unit
      test that writes valid non-default values, then a malformed file, and
      asserts the old band/edge/widget settings still apply.
- [ ] **Runtime enable/disable is missing. MISSING.**
      `setUltrabolicEnabled()`/`ultrabolicEnabled()` are declared and defined
      (`ultrabolic_config.h/.cpp`) but never called; there is no IPC action,
      keybind or config command that invokes them. Add an
      `ultrabolic on|off` command (action + IPC) that clears the grid and
      highlight, clears drag overrides, restores scaled floats, drops the
      `tiled_scope` reservation and retiles, and damages every output; turning
      it back on re-applies all of it. Add a live `off-restores` test.
      Acceptance: requirements §11.1 and interaction-edge-cases “Turning the
      field off”.
- [ ] **`tiled_scope = focus` is incomplete. PARTIAL.** Three concrete gaps in
      `Workspace::effectiveStruts()` (`src/workspace/workspace.cpp`):
      1. it does not check `config.enabled`, so disabling the field still
         confines tiled windows to the centre band;
      2. it computes the band fractions from `usableArea().width` (layer-shell
         reduced) instead of the monitor width used by the field, so a bar
         changes the tiled band relative to the drawn field;
      3. changing `tiled_scope` or a band does not mark an arrange, so existing
         tiled windows do not move until something else re-lays out.
      Fix all three, compose with user/monitor struts and layer zones without
      overwriting them, and add a live case with two tiled windows plus a
      reserving layer surface, toggling `tiled_scope` and `[field] enabled`.
- [ ] **Widget switch reliability. PARTIAL.** The live suite passes, but the
      daily session reportedly does not trigger reliably. Two code-level risks:
      `finishLaunch()` adopts the first newly mapped, non-attached view without
      checking that it is the widget it spawned, so any unrelated window
      mapping during the 4 s launch window is hidden/paired instead; and
      `switched` is set before launch, so a failed/timed-out launch cannot be
      retried in the same drag. Correlate the launched view by app-id/PID
      (spawn returns a PID or pass an expected app-id), clear the trigger flag
      when `m_pending` times out, and log the rule index, drawn edge distance,
      usable edge and launch latency. Test: map an unrelated window between
      trigger and widget map; run a widget that takes longer than the timeout
      and drag again; then reproduce the daily terminal/Spotify rule with a
      real app-id and process name. Acceptance: requirements §12.1–§12.4.

### P2 — implemented but not verified

- [ ] **Drag invariants: first motion, threshold, release. PARTIAL test
      coverage.** `drag` samples 2.2 s into the gesture, after many motions, so
      a constant first-motion jump or a release jump can pass. Add assertions
      from `docs/development/debugging-interaction-bugs.md`: a mod+press with
      no motion changes nothing; a sub-threshold move changes nothing; on the
      first motion the drawn hotspot stays under the pointer; every motion
      satisfies `drawnTopLeft + hotspot * scale == pointer`; release does not
      change the drawn size/position. Compare the same drag with the field
      disabled. This is the regression test for the historical first-pixel sign
      error and the “release inside the stash grows the window” class of bug.
- [ ] **Nested popups, CSD geometry and constraint flips. PARTIAL.** `popup`
      opens one top-level popup from the test client and checks its anchor. The
      client can also open a child popup (`common/test-client/test_pattern.c`,
      left click inside the popup) but no test does. Add cases for: a nested
      popup offset (must inherit the top-level shift, not be scaled twice); a
      non-zero `set_window_geometry` inset (the real anchor is window position
      `+ floating offset - xdg geometry origin + popup offset`); a menu that
      flips/slides at the real position but not at the drawn position; and an
      attached dialog that must not resize its scaled parent. Check
      `applyFieldPopupTransform()` in `src/view/view_ultrabolic.cpp`.
- [ ] **Pointer remap on subsurfaces and CSD geometry. PARTIAL test coverage.**
      The scene subtree scale should cover subsurfaces, and
      `applyFieldSurface()` subtracts `geometryBox().x/y`, but the test client
      has no subsurface and no non-zero xdg geometry inset. Add a test client
      mode (or a small GTK/Qt client) with a subsurface and a CSD inset, then
      assert pointer coordinates at several points and the dead area around the
      drawn box. Acceptance: requirements §6.1–§6.2.
- [ ] **Touch remapping. PARTIAL.** `handleTouchDown()` goes through `viewAt()`
      and `handleTouchMotion()` divides by the field scale (`src/input/cursor.cpp`),
      but no touch device or synthetic touch path is exercised. Add a virtual
      touch device to the live harness and assert down/motion coordinates and
      hit-testing on a scaled window, including a subsurface. Requirements §6.1
      and the Hyprland TODO’s touch item remain the shared checklist.
- [ ] **Drag-and-drop remapping. PARTIAL / unverified.** There is no explicit
      data-device coordinate hook in the port. Pointer events use the scaled
      scene subtree, and wlroots computes data-device drag focus through the
      seat, so the drawn box may already be handled; nothing traces or tests
      it. Add a real drag source/target to the live client (a text or URI drag
      into a scaled window) and compare the drop coordinates with a 1:1 window.
      If it is wrong, hook data-device enter/motion/leave and map through
      `mapDrawnToRealContent()`. Do not assume the scene graph is enough.
- [ ] **Resize by the drawn edge. PARTIAL.** `floatResizeEdges()` maps the
      drawn press point with `mapDrawnToRealContent()`, and `processResize()`
      divides pointer travel by `grab.fieldScale` (`src/input/cursor.cpp`), but
      there is no resize live test. Add a case that presses the drawn border
      ring of a scaled window, drags a corner/edge, and asserts the drawn edge
      follows the pointer 1:1 while the client size changes by
      `pointerDelta / fieldScale`; also verify a press just outside the drawn
      box does not start a resize.
- [ ] **Mip filtering / text legibility. MISSING.** There is no mip-chain code
      in the Umbriel tree (`grep` finds no mip path). Scaled windows are sampled
      through `wlr_scene_subsurface_tree_set_scale()` with the normal scene
      filter, so glyphs at `s ≈ 0.4` get sparse bilinear taps. Requirements §7
      asks for at least a mip chain on the source and mipmap-linear sampling.
      Implement a filtered/downsampled source path or document the limit
      explicitly; then capture text at `s ≈ 0.4` and compare with the focus
      band. Keep `s = 1` on the existing direct path.
- [ ] **Capture policy verification. PARTIAL.** The architecture is probably
      already the intended split: output captures render the live scene (grid +
      field-scaled windows), while window captures use the separate
      `m_captureScene`, which only receives output scale (`src/view/view_role.cpp`),
      never the field scale. There is no test. Add: full-screen and region
      captures contain the grid/scaled window and match each other pixel-for-pixel
      in the crop; a toplevel/window capture is full buffer resolution, has no
      grid and is not the drawn box; a snapshot/animation capture is pristine
      and does not leak the suppression into the next on-screen frame.
      Acceptance: requirements §10.1.
- [ ] **Grid geometry and orientation on rotated/fractional outputs. PARTIAL.**
      `displays.py` checks that grid pixels exist and that the drawn box and
      pointer map are correct, but it does not assert that vertical lines stay
      vertical (or rotate correctly), that rows bow, or that cells stay square
      on the `90°` case. Add orientation/line-spacing assertions for normal,
      `90°`, and fractional scale. A real rotated panel and a real fractional
      desktop are still unexercised (the headless matrix is not a hardware
      test).
- [ ] **Multi-output beyond two identical outputs. PARTIAL.** `displays.py`
      moves a window between two 1280-wide outputs at scale 1. Add outputs with
      different sizes, scales and transforms, and verify that the field is
      sampled against the destination output’s width/bands and that clamp and
      widget placement use the destination’s usable edge. Requirements §1.3,
      §2, §5.
- [ ] **Two-sided / mirrored bands. PARTIAL.** `bandsPx()`, `scaleAt()` and
      `clampScaledX()` support a non-zero left band, but every live test uses
      `field_shape() = (0, 2/3, 1/3, 1/9)` and only the right stash is
      exercised. Add a case with `band_left > 0` (and both sides non-zero) that
      checks the drawn box, both clamps, grid verticals and widget trigger.
      Requirements §1.1; no port has this test today.
- [ ] **Focus-change damage on scaled borders. PARTIAL.** `damageFieldBoxes()`
      is called on drag, apply/restore and override clear, but not from
      `setBorderFocused()`/focus changes. The border is part of the scaled
      content, and a partial damage box can leave half of an old/new focus
      outline on screen. Add a capture test that focuses/unfocuses a parked
      window and asserts the full old and new drawn boxes are repainted; damage
      both if needed. Cases: interaction-edge-cases “Focus and borders”.
- [ ] **Unit tests for the pure field/config code. MISSING.** Umbriel’s
      `umbriel:test` runs upstream tests only; nothing under `tests/` references
      `ultrabolic_field.h` or `ultrabolic_config.cpp`. Add a small CTest suite
      for curve anchors (`s(0)=1`, `s(0.5)=1/3`, `s(1)=1/9`), band
      normalisation and zero bands, both-side clamping, the drag-root fold and
      nearest-root choice, config precedence (local replaces shared, malformed
      keeps last good, unknown keys warn, values clamp). This is the same gap
      Hyprland closed with `field_math.hpp` and `test_math.cpp`.

### P3 — session / hardware

- [ ] **Xwayland scale composition. PARTIAL.** `applyFieldSurface()` composes
      the field with `m_xScale`, and `applyXwaylandScale()` recomposes when the
      output scale changes, but no Xwayland client is exercised. Add an X11
      client (or a small Xwayland test window) in the headless suite and check
      drawn box, pointer mapping and drawn-edge resize with field scale plus
      output scale. Requirements §2 and the README known limit.
- [ ] **Runtime layout across VT switches. PARTIAL.** `overrideLayoutMode()`
      sets `m_layoutModeOverride`, and metadata refreshes preserve it
      (`src/workspace/workspace.cpp`, `refreshWorkspaceMetadata()` and the
      dynamic-workspace paths), but `refreshLayouts()` deliberately drops
      runtime overrides on a config reload. No VT/DRM reproduction exists.
      Reproduce on the `umbriel:session` DRM path: cycle to Ultrabolic, switch
      VT and back; confirm whether the VT switch triggers a config reload. If
      it does, preserve the override across a display/session reconcile and
      keep dropping it only for an explicit config reload. Add a log line with
      the cause and the previous/current mode.
- [ ] **One-frame drag damage flash at the top/bottom edge. PARTIAL.** Per-motion
      and release damage now covers old and new drawn boxes, but the flash is
      not proven eliminated, especially for a fast drag into the stash. Add a
      high-rate capture during the first and last frames of a vertical drag and
      assert no stale strip. Document if it is a compositor frame-order limit.
- [ ] **Live-session performance. PARTIAL measurement.** `tests/bench.py`
      measures a headless compositor with a forced one-pixel screencopy and one
      static test window. Measure the daily DRM session (CPU/commit rate) with
      the field off, grid-only, 1:1 and scaled, and check widget launch latency.
      Do not optimize on the headless total; only investigate a real-session
      regression.

## Shared / other ports

- [ ] **Widget placement and legibility policy.** The Umbriel widget is pinned
      to the monitor edge and is itself field-scaled (the live test asserts
      `widget["field_scale"] == scale_for(widget)`). A 320×200 card at the
      default edge scale is roughly 35×22 logical pixels, which conflicts with
      requirements §12.3 (“same stash slot, same field scale and centre”) and
      §13 (“legible at the input stash size”). Decide whether a widget is
      exempt from field scaling, uses a minimum readable scale, or must be
      authored at a much larger size; then update requirements §12.3/§13 or the
      Umbriel placement code. Only Umbriel has the widget switch; Hyprland and
      KDE do not.
- [ ] **Real Spotify test.** `widgets/spotify/spotify_widget.py` is exercised
      against a fake MPRIS service and a browser MPRIS player, but not real
      Spotify (see `widgets/README.md`). Verify track metadata, album art,
      previous/play-pause/next, progress and the offline/degraded state against
      a real session.
- [ ] **Terminal wrapper live test.** `widgets/terminal/test_state.py` covers
      the state parser only. Add an end-to-end case with `job-wrapper.sh`: a
      long-running job shows a ticking timer, exit 0 shows green, a non-zero
      exit shows red, and restoring the terminal leaves the job/output intact.
      The current `widget-program` case only proves `/proc` foreground-process
      display.
- [ ] **Two-sided/mirrored field coverage.** Umbriel’s math supports a left
      band; the Hyprland port implements the one-sided left case only. Add the
      shared acceptance case from requirements §1.1 (centred/mirrored bands) so
      at least one port proves the parameters are not one-sided by accident.
- [ ] **Shared touch/DnD/capture harness.** No port has a real touch device or
      data-device drag source/target; Hyprland has capture tests, while Umbriel
      and KDE do not yet. Keep these on the shared checklist and add the
      reusable harness pieces once; do not duplicate speculative per-port work.
- [ ] **Requirements key schema for widgets.** Requirements §12.4 names
      `widget_switch_enabled`, `widget_edge_threshold` and `widget_rules`; the
      implemented Umbriel schema is `[widgets] enabled`, `edge_threshold` and
      `[[widgets.rules]]`. Align the spec with the actual schema (or add a
      compatibility layer).

**Not applicable to Umbriel:** plugin unload / `PLUGIN_EXIT` transformer
lifetime, per-monitor global vline cache, the Hyprland field-sample helper, and
gated debug logging. Umbriel is an in-tree layout mode, not a loadable plugin;
its equivalent of unload is disabling the layout/field. These items belong to
the Hyprland plugin and should not be copied here.

## Docs / review leftovers

- [ ] **README corrections.** `ports/umbriel/README.md` still says a malformed
      file keeps the last good values (it currently resets to defaults), says
      the highlight is full-monitor (the code is band-sized), says capture policy
      is an open choice (the split is implemented by `m_captureScene`), and
      lists DnD as unmapped without evidence. It also omits the `[field]
      enabled` key from the config key list.
- [ ] **`ultrabolic_config.h` default comment.** The comment says
      `tiledScopeFocus` is “the port’s default”, but the initializer and README
      default are `full`.
- [ ] **`AGENT_PROMPT.md` body is stale.** The header marks it as the brief from
      the first pass, but the body still says floating windows, grid, pointer
      remapping and widgets are “not implemented yet”; the current tree has all
      of them. Rewrite the body or keep it only as the original brief.
- [ ] **Test-coverage claims.** The README says the live suite covers “popup
      anchoring” and “drag scaling/clamping” without noting that nested popups,
      CSD geometry, first-motion drag, release and drawn-edge resize are not
      covered. Update the list after adding those cases.

- [ ] **Python widgets removed.** `test_widget_program` now runs
      `widgets/target/release/terminal-card`; its 320x200 size and title
      assertions were written for the Python card and are unverified. The
      patch example still names `terminal_widget.py`.

## Shared rules

See [`docs/design/interaction-edge-cases.md`](../../docs/design/interaction-edge-cases.md).
Before adding a fix for a live interaction bug, read
[`docs/development/debugging-interaction-bugs.md`](../../docs/development/debugging-interaction-bugs.md).
