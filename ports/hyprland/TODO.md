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
      continuity, right-edge fold handling, left/right-only clamping, and the
      effective-scale cap that pins wide field boxes to the usable edge. The
      live suite covers `layer-edge`, `clamp-reserved`, `clamp-overflow` and
      `clamp-wide-pin`.
      New bugs start with a failing test, then the fix.
- [x] **Reproduction (red) checks.** `layer-edge` was run against the pre-fix
      03:50 plugin: the bar was at `x=320` instead of `x=0` and the test
      failed. `clamp-wide-pin` against the same plugin failed with `scale=1.0`
      (the wide terminal did not shrink). The unit test was compiled against a
      no-cap `effectiveScaleAt` variant and failed six wide-box assertions.
      All pass with the current code. `clamp-overflow` is the regression for
      the original overflow; the pre-fix binary predating the first clamp fix
      was not kept, so that case is backed by the numeric unit reproduction.
- [x] **Live test harness.** Private nested Hyprland on a host headless output,
      solid background, reusable test-pattern client, virtual pointer and
      window-capture client. `mise run test:live:hyprland` / `mise run test`;
      see `ports/hyprland/tests/README.md`.

## Core issues

- [x] **Clamp to reserved edges, not the monitor edge.** A bar, dock or
      sidebar that reserves space on a stashed side (including one inset by
      gaps/margins) moves the drag bound inward. `horizontalUsable()` composes
      static rule + layer-shell exclusive zones minus the plugin's own
      `tiled_scope` bands; the drag clamp, effective scale and render all use
      it. The live suite has `layer-edge` (bar stays at the monitor edge
      instead of the stash horizon and reserves its exclusive zone) and
      `clamp-reserved` (a window stops at the bar's inner edge; after removing
      the bar the same drag reaches the monitor edge). The switch-to-widget
      trigger must use the same usable edge when widgets land (§12.1).
- [x] **Clamp follows the drawn field box and final scale.** The old clamp used
      the content width and the pre-clamp scale. Pulling a window inward raises
      its scale, so the drawn box still grew past the edge: the bug reproduced
      at ~37 px overflow for a 1900 px field box. `math::effectiveScaleAt` now
      caps the field scale by the drawn-box fit; `windowScale`, hit-testing,
      pointer mapping, the drag solver and the clamp all use it. Unit tests
      cover the cap on both sides; live `clamp-overflow` drags a 1000 px window
      to the right edge and asserts the drawn box stays inside.
- [x] **Wide windows pin the outer edge.** A field box wider than twice the
      stash band would otherwise settle at 1:1 at the edge. The fit cap makes it
      shrink with its drawn outer edge pinned to the usable edge instead (the
      1008 px terminal with `band_left = 0.25`). Live `clamp-wide-pin` covers
      it. The window is intentionally allowed to be smaller than the grid scale
      at its centre.
- [x] **Popup coordinates on scaled windows.** Top-level popups are translated
      to the drawn parent anchor; nested popups inherit their parent's shift.
      The shift is computed from the popup's real anchor (window position +
      offset), not from the pointer: the pointer is only the anchor's source
      point, while the popup sits at `window + popup offset` in real space. The
      old pointer-based shift left a menu opened at 25% of the window 41 px off
      (at scale 0.372); opening at the window centre happened to agree, which is
      why `popup-csd` passed. Covered by the `popup`, `popup-nested` and
      `popup-csd` live tests.
- [x] **Menus confined to the focus band under `tiled_scope = focus`.**
      Hyprland constrains window-owned popups to
      `PMONITOR->logicalBoxMinusReserved()`, which includes the plugin's own
      stash-band reservation. `applyPositioning` now adds only those band widths
      back before the positioner runs; real static and layer-shell reservations
      stay in effect. `popup-reserved` opens a menu at 25% of a right-stash
      window: it lands at the drawn pointer (1012) instead of being slid into
      the focus band (931). The shared test client now requests the
      `SLIDE`/`FLIP`/`RESIZE` adjustments real toolkits use, so the red case is
      reproducible.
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

- [x] **Switch-to-widget mechanic (Hyprland).** `src/widgets.cpp` implements
      ordered case-insensitive app-id/title/process regex rules, launches the
      widget with an exec `float;no_initial_focus` rule so it never re-tiles the
      workspace, correlates it by an inherited `ULTRABOLIC_WIDGET_TOKEN`, hides
      the original with `setHidden()` without unmapping it, pins the widget to
      the usable stash edge, passes `ULTRABOLIC_WIDGET_PID`, excludes the
      original from focus/hit tests, and restores on widget drag-back, widget
      exit, rule change, plugin disable and unload. Window→widget happens while
      the drag is live and requires the window to be at its **effective minimum
      scale for that window**, a small push past the usable edge and a
      continuous dwell (`edge_threshold`, `push_fraction`, `dwell_ms`, default
      `100`). Widgets render at 1:1, not field-scaled, so the card stays sharp
      and keeps its authored size. A hover-time minimum-size request grows the
      card inward while the outer edge stays pinned; releasing it shrinks back
      to the rule base. Hovering raises the card to the front without stealing
      keyboard focus. A width/height rule change resizes the live card; a
      removed rule, disabled feature or changed command restores the original.
      A widget is not a free-floating window: an
      in-stash nudge snaps back to the outer edge, and pulling it inward by
      `detach_fraction` of the stash band ends
      the widget drag and starts a move drag of the restored original at the
      same pointer. Both distances are relative so they scale with resolution.
      Live `widget-switch` covers the switch, a tiled neighbour keeping its
      geometry, the pinned placement, 1:1 rendering, hover growth/shrink with
      the outer edge pinned, in-stash snap-back, the mid-drag swap continuing
      to the target, release-without-dwell and rule-removal restore. KDE
      implements the older constant-threshold flow and has not been retuned
      yet.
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

## Widget follow-ups

- [x] **`terminal-gtk` honours a rule slot below its default size.**
      `configure_window` asks for a 480x300 default and a 96x110 minimum;
      `request_size` clamps a rule slot to that minimum and updates both sizes
      for hover growth, and the settle paths reset the request to the minimum
      on collapse. A slot smaller than 96x110 is clamped.
- [x] **Hover raise loop.** Raising from `setPointerFocus` made two overlapping
      widgets alternately steal pointer focus and raise each other. The raise
      now happens on actual pointer motion and only when the hovered widget
      changes.
- [x] **A widget could become tiled.** The supervision tick now forces a slot
      widget back to floating before pinning and resizing it.
- [x] **Closed terminal cards leaked their process.** `terminal-gtk` called
      `GtkWindow::close()` when its target disappeared or a newer card took its
      lock. That closed the surface but kept the app alive: the window reference
      prevented the `destroy` signal, so the main loop never quit and the lock
      file stayed behind. The card now destroys the window and quits its own
      main loop, and removes its lock.

## Review leftovers

- [ ] Band-sized highlight texture instead of full-monitor per row change.
- [x] Per-monitor vline cache: measured at 30-60 µs per rebuild at 1920-3840
      px, and the cache is only consulted when the grid texture key changes. A
      per-monitor cache has no observable benefit; the single cache stays.
- [x] Field-sample helper: `windowFieldBox()` and `windowScale()` are the
      shared centre/scale path for render, hit test, pointer mapping, the drag
      hotspot, the clamp and the transformer. Direct `effectiveScaleAt()` calls
      remain in the drag-release clamp and the widget-edge equilibrium solver,
      which solve for a scale; the drag highlight, edge resize and diagnostics
      sample `scaleAt()` directly.
- [x] Gated debug logging: `ULTRABOLIC_DEBUG=0` disables it; unset or any other
      value keeps it enabled.
- [x] Touch/DnD and snapshot requirements reflected in
      `docs/design/requirements.md` (§6.1 and §10.1).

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
      separately. Border damage currently redraws the whole transformed box
      twice per animation tick, so a looping `borderangle` animation re-renders
      every scaled window each frame; damage only the drawn ring if that shows
      up in a profile.
- [x] **KDE headless benchmark.** `mise run kde:bench`: 1920×1080, 60 fps
      animating client, 8 s × 2. KWin CPU 5.9% loaded-off, 6.1% grid-only,
      6.5% scaled, 6.4% scaled+grid, 6.2% scaled+grid without mips; 60 fps
      throughout. The benchmark asserts that scaling is active before
      measuring.

## Hyprland open bugs (reported live, latest build)

- [x] **A window under two overlapping dead areas is unfocusable and
      undraggable.** Reported first as Spotify, then a terminal and a widget
      card: visible and drawn, but no click, hover focus or Super+drag reached
      it. Root cause: the dead-area fallthrough re-queried the compositor with
      `windowAt(pos, props, window)`, and that `ignore` argument excludes only
      one window. With two overlapping dead areas the query returned the same
      pair (`A, B, A, B, …`) until the 16-step guard returned `nullptr`, so the
      window that *was* drawn at that point was never visited. Removing one
      neighbour broke the 2-cycle, which is why the report looked intermittent.
      Fixed by walking `Desktop::windowState()->windows()` down from the first
      hit instead of re-querying with `ignore`, applying the same guards as
      `CViewHitTester::windowAt()` (`mapped`, `acceptsInput`, hidden,
      `no_focus`, modal-child blocking, workspace visibility, pinned; tiled via
      `layoutBox()`, floating via `getWindowBoxUnified()` + `hasPopupAt()`),
      and keeping `FOCUS_PRIORITY` queries as-is. Regression: live case
      `exposed-two-dead`
      (`test_exposed_lower_window_between_two_dead_areas`) — two upper windows
      whose real boxes cover the visible window's drawn centre while their drawn
      boxes sit above and below it. It fails on the old loop (`the visible lower
      window received no click: []`) and passes after the fix; `exposed-lower`
      covers the single-dead-area case. `hyprctl ultrabolic hittest <x> <y>`
      was added to print the decision and the raw candidate chain (drawn box,
      scale, `inDrawn`, `hasPopup`, `noFocus`, modal) without moving the
      pointer.
- [x] **Release inside the stash grows the window; Super+click jumps; first
      1 px drag moves toward the centre.** Root cause: the drag position write
      added `fieldBox.pos - windowPos` to a value already in field-box
      coordinates, double-counting decoration extents. The first move jumped by
      `2 * extents`; later moves looked normal because the constant offset
      remained. Fixed with `fieldOffset = windowPos - fieldBox.pos()` and the
      matching inverse for clamp reconciliation. Case study:
      `docs/development/debugging-interaction-bugs.md`.
- [x] **Popup/menu logs after the latest reload.** The debug log contains
      `popup:` lines from real windows (Pinta menus), so the live menu is an
      xdg_popup and the translation path runs; no popup code change was
      needed.
- [ ] **Popup placement in real apps.** Synthetic, nested, CSD and reserved-area
      tests pass; the `tiled_scope = focus` confinement is fixed. The live log
      shows translated menus, but constraint flips/slides and non-pointer
      anchors still need a visual re-check. The anchor comes from
      `CPopup::coordsRelativeToParent` (the popup's final real position); the
      old mouse-anchor capture in `applyPositioning` was removed.
- [x] **Tiled drag.** A tiled window dragged with Super is floated by
      Hyprland; the field must not write its geometry. The new `tiled-drag`
      control compares field off, field on with `tiled_scope = full`, and field
      on with `tiled_scope = focus`: while held the window follows the pointer
      by the same delta in all three, and on release Hyprland re-tiles it to the
      same slot in all three. Any remaining "wrong place" report is Hyprland's
      own re-tile/swap behaviour, not plugin geometry.
- [x] **Focus highlight is partial.** Hyprland's border damage
      (`CHyprBorderDecoration::damageEntire`) covers the real border ring only.
      A scaled window draws its border at the transformed box, so animated
      gradient transitions left the drawn outline stale after the focus
      damage's first frame. The hook now extends border damage to the
      transformed window box. Verified against the live report; the nested
      harness cannot observe this, because every capture forces a full monitor
      repaint.
- [x] **Turning off.** Reported resolved on the latest build: grid removal,
      reservation drop and retiling work. `off-restores` stays as the regression
      test.
- [x] **Accidental border resize while dragging.** Reported resolved on the
      latest build after gating on `general:resize_on_border` and focusing the
      window when enabled. `resize` stays as the regression test.
- [x] **Menus from tiled windows are drawn behind floating windows.**
      `renderWorkspaceWindows` draws tiled popups before the floating pass, so
      any floating window hides them. The render hook now defers the
      `RENDER_PASS_POPUP` calls and replays them after the floating pass.
      `popup-over-floating` covers a tiled owner with a floating window over
      part of its menu; the old build clipped the menu to the exposed 50 px.
      The hit test now returns the tiled popup owner before a floating window
      hit, and a drawn-border resize no longer starts on a press that belongs
      to that popup. The dead-area walk also scans all tiled windows: a tiled
      window sits at a later window-list index when it was raised most recently,
      even though it is drawn below every floating window, and the old walk
      only looked below the hit's index. `menu-near-floating` opens a menu
      through a scaled floating window's real box (after raising the tiled owner
      in the window list), clicks it where it overlaps the floating window, and
      checks that focus stays on the tiled owner. Only the non-fullscreen
      workspace path is hooked; a fullscreen workspace keeps Hyprland's order.
- [x] **A stash drag lands in the next workspace, gets larger and never becomes
      a widget.** Reported with the right stash: the window crossed the monitor
      edge and appeared on workspace 3/4 instead of clamping. Root cause was not
      the field: the live suite's private headless host output (`UBT-<pid>`) was
      auto-placed to the right of the real monitor, and killed runs left theirs
      behind. The window then entered that output's workspace, where the facing
      side has no stash band, so it drew at 1:1 (larger), the widget trigger
      never saw the minimum scale plus an edge push, and the clamp correctly
      allowed the move to another output (requirements §5). The harness now
      places its output below the host layout, removes stale `UBT-*` outputs
      whose process is gone on start, and unwinds `SIGTERM`/`SIGHUP` so `stop()`
      removes its own output. Stale `UBT-*` outputs were removed from the live
      session. If a report says "goes to another workspace", check
      `hyprctl monitors` for a phantom output before touching drag code.

## Architecture review pass

- [x] **One drawn-box definition.** `scaledFieldBox()` in `window_box.hpp` is
      used by render, hit test, pointer test, drag hotspot, widget pinning and
      the `hittest` report. The five copies were identical; one helper keeps
      them from drifting apart later.
- [x] **Widget restore covers every exit.** The supervisor un-hides a mapped
      original even when it stopped being floating or became fullscreen while
      the card was shown. Previously that branch closed the card and erased the
      slot while leaving the original hidden.
- [x] **`finishLaunch` no longer reads a destroyed pending.** It copies
      `atRight` before `g_pending.reset()`.
- [x] **Widget drags stay at 1:1.** The move path skips the field solve and the
      clamp reconciliation for cards. A centre grab hid the old bug; an
      off-centre grab moved the card by `(1 - s) * offset`.
- [x] **Resize uses the effective scale.** The drawn-to-real conversion uses
      `windowScale()` like rendering, hit testing and the clamp, instead of the
      uncapped field scale.
- [x] **Drag solver seed follows the clamp.** After the post-clamp override is
      set, `g_dragGrab.scale` is refreshed so the next motion does not start
      from the pre-clamp root.
- [x] **`minimumScaleAtEdge` deleted.** The fit cap pins the drawn outer edge
      at the current scale, so the first iteration always returns `minScale`;
      the 24-step loop was dead.
- [x] **Status no longer consumes a pending reload.** `ultrabolic config` and
      the status command print active values without calling `refreshConfig()`,
      which used to record the new mtime and suppress `reloadAll()`.
- [x] **Scale overrides die with the window.** The window-destroy listener
      erases the override, so a recycled `CWindow*` cannot inherit a drag
      scale.
- [x] **Dead-area walk uses `shouldntFocus()`** like the popup-owner and tiled
      walks, but keeps X11 override-redirect windows hittable as upstream's
      floating hit test does.
- [x] **Status applies a pending config edit.** `ultrabolic config` and the
      status command call `configFileChanged()` and run `reloadAll()` when the
      file changed, so they report active values without swallowing the watch.
- [x] **Widget target respects the client maximum size.** The supervisor clamps
      the requested size to `maxSize()` before comparing, so a client cap does
      not cause a 10 Hz re-pin loop now that the tolerance is 2 px.
- [x] **Duplicate config defaulting and dead fields removed.**
      `fileconfig.cpp` no longer rewrites widget rule sizes; widget consumers
      apply the single default; colour alpha is not written from the separate
      alpha knobs; `[switch]` is no longer accepted silently;
      `maxScale`/`exponent` wrappers are gone.
- [x] **Compiler flags apply to the plugin.** `-Wall -Wextra` moved before the
      targets; the header fallback no longer adds `-I/..`.
- [ ] **One drag session.** Move `g_dragGrab`, `g_dragResize`,
      `g_dragActive`/`g_dragWindow`/`g_dragIsWidget` into one state with one
      teardown. Widget-swap re-entry stays a two-phase handoff.
- [x] **Field policy instead of `windowScale()` calling widgets.**
      `visualScale()` in the widget module applies the 1:1 card policy; the
      field sampler no longer reaches into widget state, so the
      `field -> widgets -> field` source cycle is gone.
- [x] **Table-driven config.** Native registration, explicit-value reads and
      reset are one descriptor table per value type. The missing native
      `widget_enabled` key is registered. TOML parsing stays separate because
      its section/key names and colour syntax differ.
- [x] **One hit-test predicate.** `interactiveCandidate()` owns the mapped,
      input, hidden, focus, override-redirect and modal guards used by the
      popup-owner, floating and tiled walks.
- [x] **Hook-install table.** One template installs all twelve hooks, retries
      every matching symbol, and separates required from optional. A failed
      required hook now raises a notification instead of only logging while
      announcing "loaded".
- [x] **Band-sized highlight texture.** The highlight surface and upload cover
      only `highlightBand()` instead of the whole monitor (about 33 MB at 4K).
      Grid and highlight share one pass-element emitter, and the grid cache key
      no longer includes `gridMode` (the grid texture does not depend on it).
- [ ] **Live coverage.** Fractional-scale tests still mix logical and device
      pixels, and `bench.py` measures the grid in its "no grid" rows (`None`
      becomes an unknown mode and the default grid remains).

