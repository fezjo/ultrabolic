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
      see `ports/hyprland/tests/README.md`. Focus restore follows the user:
      if they move to another workspace while the suite runs, teardown puts
      them back where they are at stop instead of on the window that was
      focused at start.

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
- [x] **Config watching.** A 500 ms event-loop timer polls the active file's
      mtime/size; changes call `reloadAll()`. Covered by `config-watch`.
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
- [ ] **One-frame drag damage flash** at the top/bottom screen edge. The damage
      for a changed highlight band now happens in the drag event, before the
      frame is built, and uses the same goal box the renderer will apply. The
      nested harness forces full repaints, so a real-session visual check is
      still needed.

## Documented / decided

- [x] Magnification (`edge_scale > 1`) is out of scope; range is 0.02..1.
- [x] Debug logging stays while debugging.
- [x] Config precedence: native values explicitly set > WM-local TOML >
      shared TOML > defaults. Native values overlay per key. No config file is
      created automatically.
- [x] **Screencast/snapshot consistency.** Policy: full-screen/region captures
      include the grid and scaled windows (what the user sees); window/toplevel
      captures are pristine and full-resolution. The field transformer is
      suppressed for `standalone`, `ignorePosition` and `renderingSnapshot`
      renders. Covered by `grid`, `window-capture` and `unload` live tests.

## Widgets (after core)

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
      `150`). Widgets render at 1:1, not field-scaled, so the card stays sharp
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
      to the target, release-without-dwell and rule-removal restore.
- [x] **Real terminal drag-to-stash.** `widget-real` launches a real terminal
      (foot, else kitty), matches it by class and runs the actual GTK card. It
      asserts base size, edge pin, finite geometry and a visible on-screen
      restore.
- [x] **Real music card.** `widget-music` points the synthetic window at
      `music-gtk --demo`, so no MPRIS player is needed, with the same geometry
      and restore assertions.
- [x] **Red check for the real cards.** Both cases were run in a worktree at
      `941d932` (before the size-hint fix): both timed out at the card base
      size, and both pass on HEAD.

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
      basis of the total number; profile only real-session regressions. This
      run used the test client as the workload; the bench now animates an
      `es2gears_wayland` client and its numbers are below.
- [x] **Measure mip generation, the grid pass and the transformed-window pass.**
      `ULTRABOLIC_PROFILE=1` enables per-call timers and
      `hyprctl ultrabolic profile [reset]` prints them (`mip`, `transform`,
      `grid`, `gridbuild`, `highlightbuild`, plus a render count). Buckets
      nest: `transform` includes `mip`, and `grid` includes both texture
      builds. Nested 1280x720, one core = 100%, 60 fps, ~240 renders:
      - mip: 0.11–0.19 ms total over 239–241 renders for 400x300 and 1200x800
        sources, i.e. 0.45–0.8 µs per minified window per frame. The mip
        bucket stayed that small while the first transform after a fresh
        start paid ~1.4 ms once, so that one-off is not the mip chain.
      - grid/highlight pass: `drawField` 1.0–1.6 ms total over 240 renders,
        i.e. 4–7 µs per frame for the cache lookup and one `CTexPassElement`.
        The cached texture build was 15–21 ms per rebuild at 1280x720 and
        only runs when the grid key (colour, thickness, shape or monitor
        size) changes.
      - transformed window: `CFieldTransformer::transform` 1.8–2.8 ms over
        240 renders, i.e. 8–12 µs per frame. With an animating
        `es2gears_wayland` client at 60 fps, total compositor CPU was
        0.79 ms/frame scaled against 0.71 ms at 1:1; the rest of the
        difference is the offscreen source render before the transformer.
      - borderangle: an ad-hoc profiler run with the static test-pattern
        client at 60 fps gave 1.0–1.4 ms/frame total compositor CPU at 1:1
        and 1.3–1.6 ms/frame scaled (0.1–0.5 ms/frame more than 1:1 across
        runs). `hypr:bench` drives the animating client and reports 8.0% at
        1:1, 10.0% scaled and 10.2% with the grid against a ~5% base. Border
        damage is issued twice per tick but accumulates into one frame; it
        redraws the whole transformed window. Ring-only damage was tried and
        left the offscreen source pass untouched, so the CPU difference stayed
        inside run-to-run noise. Full-box damage stays.
- [x] **`grid-only` in the benchmark draws the grid.** The row used to run
      `ultrabolic off`, which also hides the grid, so its +0.4pp above
      measured "plugin loaded, nothing drawn". It now runs enabled with the
      window at 1:1, and `hypr:bench` drives a continuously animating
      `es2gears_wayland` client (the old SIGUSR1 pokes do not wake the
      test client's `wl_display_dispatch`). A 6 s run: unloaded 5.0%,
      focus 5.0%, grid-only 4.3% (within noise), scaled 5.5%,
      scaled-grid 6.0% (the grid delta is ±0.5pp, below the run-to-run
      spread). The bench delta is the full render pass; the profiler's
      4–7 µs/frame `drawField` figure is plugin CPU only. `hypr:bench` also
      has `borderangle`, `scaled-borderangle` and `scaled-borderangle-grid`
      rows.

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
      targets; the header fallback adds `-I/..` only for a source-tree
      `HYPRLAND_HEADERS` override.
- [x] **One drag session.** `SDragSession` owns kind, window, widget flag,
      hotspot, scale and resize start. Input writes move/resize state, widgets
      marks a card, and `endDragSession()` performs the only release teardown.
      Widget-swap re-entry still resets and starts a new session explicitly.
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
- [x] **Hook-install table (input).** One template installs the input hooks,
      retries every matching symbol, and separates required from optional. A
      failed required hook now raises a notification instead of only logging
      while announcing "loaded". The render and layout installers keep their
      own match predicates because their symbols need extra signature filters.
- [x] **One window drawn box.** `windowDrawnBox()` replaces the duplicate
      `drawnFieldBox()` and `drawnBox()` wrappers in input and widgets.
- [x] **One local-coordinate remap.** `remapLocal()` serves the pointer, touch
      and drag-and-drop hooks; their five bodies were identical.
- [x] **One config normaliser.** `normaliseConfig()` is shared by the native
      and TOML entry paths instead of two clamp blocks that had to match.
- [x] **Failed texture builds retry.** A null grid or highlight texture no
      longer records the cache key, so one transient failure does not disable
      the overlay until the config changes.
- [x] **Reservation drop is scoped.** `dropTiledReservations()` restores only
      monitors this plugin reserved, so `off` and unload do not force a
      re-layout under `tiled_scope = full`.
- [x] **Dead surface removed.** `SDragSession::active()`, the always-constant
      deferred-popup pass mode, the unused init-time reservation call, the
      `g_registered` vector-as-bool, unused test imports and helpers.
- [x] **Widget dwell teardown is one helper.** `resetDwell()` clears the state
      and cancels the timer at every exit; the highlight cache is skipped in
      grid-only mode.
- [x] **A pending launch always expires.** `beginLaunch()` arms the supervisor
      timer, so a widget command that never maps is dropped after the launch
      deadline instead of blocking its source window indefinitely.
- [x] **Band-sized highlight texture.** The highlight surface and upload cover
      only `highlightBand()` instead of the whole monitor (about 33 MB at 4K).
      Grid and highlight share one pass-element emitter, and the grid cache key
      no longer includes `gridMode` (the grid texture does not depend on it).
- [x] **Live coverage.** The suite runs at scale 1.6 (two tests skip for
      space); grid, popups, captures, dead areas, clamps and widgets use
      logical coordinates. `bench.py` maps a missing grid mode to `none`.
- [x] **Serialize live suites across runtimes.** The session lock is global
      (`/tmp/ultrabolic-live-suite.lock`); per-runtime locks allowed two suites
      to create host outputs and inject input into the same compositor.
- [x] **Popup deferral scope checked.** A lower floating window's menu stays
      under a floating window raised above it; the workspace popup sink needs
      no floating-owner filter.
- [x] **Drawn-border resize ignores invisible workspaces.** The press path used
      its own filter and could focus a scaled window on another workspace and
      start a resize. It now uses `interactiveCandidate()`; `border-workspace`
      covers it.
- [x] **Reservation drop covered.** `off-reservation` asserts that
      `monitor().reserved` returns to its baseline after `off` and is applied
      again by `on`.
- [x] **One supervisor driver.** The animation-tick listener is gone. Hyprland
      emits `tick` only while animations run, so the 100 ms supervisor timer
      and the dwell one-shot are the real drivers; a third path was dead.
- [x] **Config restores do not steal focus.** `restoreSlot()` only raises and
      focuses when the user caused the restore (dragging a card out); rule
      removal and `ultrabolic off` now leave focus alone. `widget-focus`
      covers it.
- [x] **Widget restores resample the field.** A drag that ended in a widget
      switch left its scale override on the hidden source; restoring it kept
      the dragged scale until the next gesture. All restore paths clear it,
      and `widget-focus` checks the scale after moving the window to the
      centre.
- [x] **Per-case test isolation.** `reset_case()` releases pointer buttons and
      Super, disables and re-enables the plugin (restoring hidden windows),
      removes both config files, reloads and focuses workspace 1. The runner
      calls it before every case, and the widget test no longer releases a
      button defensively.
- [x] **Point maps are not one map.** Only the popup anchor shift and
      `sourceBoxForOutput()` are the same affine inverse of the drawn box.
      The pointer remap also reconciles goal/current positions and surface
      offsets, and the drag top-left is an implicit solve around the grabbed
      hotspot; folding them into one helper would hide those differences.
- [x] **Band ratios are preserved.** Bands are weights normalised by their sum,
      so an individual value above 1 is valid: `1/3/0` is a 25% left stash and
      a 75% focus band. `normaliseConfig()` clamps bands only at zero;
      `config-bands` covers it.
- [x] **Grid assertions use explicit colours.** `grid` and `off-restores` write
      a violet grid config and count that colour, so the default white/alpha
      blend is no longer restated. `fast-drag` keeps its tuned highlight
      exclusion: an anti-aliased line edge has no single exclusion colour, and
      it is a diagnostic mask, not a value assertion.
- [x] **Resize is not clamped by design.** The resize invariant is that the
      drawn edge follows the pointer; the fit cap already keeps the drawn box
      inside the usable edge, and clamping the real box would only add a dead
      zone where the pointer moves and the edge does not.
- [x] **Widget size hints are interpreted, not patched.** Hyprland reports an
      unset client maximum as a huge double. The supervisor keeps the target
      size in doubles and treats a maximum at or beyond the monitor as "no
      constraint"; a minimum may exceed the monitor but a card cannot.
      `cardDimension()` is the single double-to-int conversion and bounds a
      card to `[1, monitor]`; rule sizes and re-pins use it too, so
      `pinWidget()` assumes a valid size. `widget-switch` launches its card
      with `--unbounded-max`, which fails against the old casts.
- [x] **One drag-edge computation.** `applyMoveDrag` computes
      `horizontalUsable()` once per motion and passes it to the solve, clamp
      and reconcile.
- [x] **Usable edges are one value.** `SUsableEdges` lives in `field_math.hpp`
      and is passed to `effectiveScaleAt()`/`solveDragScale()`, so the bounds
      and clamp flags cannot be swapped at a call site.
- [x] **One stash-reservation predicate.** `reservesStashBands()` replaces the
      `tiledScope == 1 && center > 0.5` copy in the field, the layout
      reservation and the popup constraint.
- [x] **Widget rules reconcile at the config change.** The per-tick snapshot
      comparison is gone; `widgetsConfigChanged()` reconciles slots and drops a
      pending launch only when its rule no longer matches.
- [x] **The config watch is independent of frames.** A 500 ms event-loop timer
      polls the file; the render stage no longer reloads config. Explicit IPC
      queries check unconditionally, so a command right after `reload` cannot
      return stale values.
- [x] **Drag solver roots at saturation.** The bracket test now uses strict
      signs and includes the lower sample, so an exact root at `minScale` is
      returned instead of one sample off. The capped-edge sweep in
      `test_math.cpp` covers both sides.
- [x] **Drag offsets use current geometry.** `applyMoveDrag` derives the field
      offset from `GEOMETRIC_CURRENT`, matching `clampDrawnX`; a staged goal box
      can no longer leak into the field box. Live `drag-hotspot` drags an
      off-centre grab through the field and checks the client-local point.
- [x] **Drawn resize starts at the threshold and writes a field box.** The
      resize path waits for `dragThresholdReached()`, subtracts the decoration
      extents before writing the content box, and no longer resizes from the
      first sub-threshold event. The mouse-down ring also respects session lock
      and client decoration input.
- [x] **Highlight damage leaves the render pass.** The drag event damages the
      old and new row band using the goal field box; the render pass compares
      the row index and span and keeps a fallback for changes that happen
      outside a drag. The open visual check is tracked above.
- [x] **Widget state has one reveal path.** `revealOriginal()` clears the hidden
      flag and any scale override even when the original is unmapped;
      `placeAtCardCentre()` and `stashEdgeX()` replace four copies. A launch is
      refused while another is pending, so a second parked window cannot orphan
      the first widget. `g_suppressed` was removed: every trigger starts a new
      drag, which already cleared it.
- [x] **Configuration defaults come from one source.** Native colour defaults
      are derived from the default `SConfig`; the TOML parse no longer
      normalises twice.
- [x] **Layout hooks fail visibly.** Both reservation hooks are required;
      a missing one is logged and the load notification says install is
      incomplete.
- [x] **Widget restore writes a content box.** `placeAtCardCentre()` subtracts
      the decoration extents before restoring the original, so repeated widget
      cycles cannot grow the window.
- [x] **Popup damage is preserved.** `transformBoxForDamage()` keeps the popup
      tree in the damage union only for windows that actually have popups.
- [x] **Transformers are attached only while scaled.** A floating window at
      1:1 no longer pays for an identity offscreen transform.
- [x] **The inner resize ring belongs to the client.** Only the scaled
      decoration border (2 px tolerance) can start a drawn resize; override-
      redirect windows are skipped.
- [x] **The fallback walk uses the active workspace.** It takes the workspace
      from the monitor under the pointer, not from the hit window, so pinned
      windows do not hide the active tiled windows.
- [x] **A late widget launch is closed.** Timed-out or abandoned launch tokens
      are retained briefly; a client that maps with one is closed instead of
      becoming a stray floating window.
- [x] **Native `widget_enabled` is a bool.** It is registered and read as
      `CBoolValue`, not an integer.
- [x] **Shared timer teardown.** The config poll uses the same cancel/remove
      helper as the widget timers.
- [x] **Rotated grid/highlight thickness.** Row line width uses the vertical
      canvas scale, not the horizontal one.
- [x] **Non-finite config values fall back.** `nan`/`inf` floats are replaced
      with the built-in default before clamping, and a malformed file no longer
      claims to be the active source.

### Remaining refactor candidates

- [ ] **Drawn resize constraints and snapping.** The drawn resize path does not
      clamp to client min/max or preserve `keep_aspect_ratio`; the move path
      overwrites Hyprland snapping. Add a min-size client and a snap-enabled
      live case before changing either.
- [ ] **Former tiled drags.** A tiled window that Hyprland floats during a move
      drag stays outside the field hotspot/clamp path for that gesture.
- [ ] **Fallback hit-test drift.** The dead-area walk still re-implements parts
      of `CViewHitTester` (border grab, follow-mouse shrink, special
      fall-through, allowed-over-fullscreen).
- [ ] **Reservation ownership.** The plugin still replaces the monitor's full
      static reserved area; another plugin's static reservation would be
      overwritten.
- [ ] **A drawn-ring press still pre-empts a mouse bind.** Starting Super+drag
      inside the 12 px drawn border ring begins a resize; there is no query for
      the held modifiers, and calling the original press first forwards the
      click and can raise the window below. Leave the current order until a
      read-only modifier or bind query exists.
- [ ] **Super-modifier waits.** `_drag_to_x`, `_drag_tiled` and the clip sweep
      sleep 0.35 s after holding Super; three retry loops cover the same race.
      Hyprland exposes no current-modifier query, so there is nothing to poll
      instead; revisit only if an IPC query appears.

### Considered and rejected

- **Regex memoisation for widget rules.** `matchRule` runs only after the
  edge, minimum-scale and push gates; a compiled-rule cache would add
  invalidation and equality hazards for a few milliseconds in a rare 150 ms
  hold.
- **Floating-popup owner filter.** A lower floating window's menu stays below
  a window raised above it, so the deferral does not need an owner filter.
- **Merging the grid and highlight texture caches.** Their keys differ
  deliberately: the grid must not rebuild while `kc`/`span` change during a
  drag.
- **Folding the point maps into one helper.** Only the popup shift and
  `sourceBoxForOutput()` are the same affine inverse; the pointer remap
  reconciles goal/current positions and surface offsets, and the drag top-left
  is an implicit solve.
- **A `hitTestReport` visited set.** Manual diagnostic; the 16-entry cap is
  readable and nothing consumes the report.
- **A table-driven IPC command parser.** Seven short branches are clearer than
  a dispatcher table for this surface.
- **`configInt` -> `readNative`.** The border-resize path deliberately ignores
  `setByUser`; sharing the helper would blur that.
- **Clamping the resize path to the usable edge.** It would fight the pointer;
  the fit cap already keeps the drawn box inside.
- **Splitting `test_widget_switch`.** The per-case reset and shared helpers
  removed the cross-test contamination; splitting a 200-line sequential
  scenario adds setup cost without a demonstrated failure it would catch.
- **Removing the Python field-math copy.** It is an independent oracle: the
  live suite checks the plugin against the specification, not against its own
  header.
- **`renderBorderSize()` in `windowFieldBox`.** The installed Hyprland 0.57.2
  header exposes only `borderSize()`; the newer source's `renderBorderSize()`
  is not available to the plugin build.
- **Replacing `g_dataEntered` with `dndPointerFocus`.** The seat state exists,
  but the drag-and-drop path is not exercised end-to-end on 0.57.2; removing
  the map is not justified until it is.
- **One hook-installer for input, render and layout.** The match predicates
  differ (some symbols need extra signature filters); sharing the template
  would make a wrong match look like a successful load. The failure policy is
  shared instead.
- **Removing the shared vline cache.** It is correct and only runs on a grid
  texture rebuild; deleting it is churn, and a per-monitor cache has no benefit.
- **Dropping the 10 Hz widget supervisor.** Hover growth comes from the
  client's minimum-size request, which has no event; polling is the only
  reliable driver.
- **Drawing the padded source canvas into the whole output canvas.** Tried and
  reverted: `drag-clip` measured the content ~4 px too wide against its
  certificate, and the existing slice mapping is the intended canvas contract.
- **Subtracting the xdg geometry offset in the pointer inverse.** Hyprland
  0.57.2 feeds these hooks from `windowSurfaceAt()`, which is already
  geometry-free. The offset belongs to `surfaceLocalAt()` and the popup anchor,
  not this remap.
- **Defaulting debug logging off.** It stays on while the port is under active
  interaction debugging; the file-write cost is deliberate.

