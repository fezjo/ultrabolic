# KDE/KWin port — task list

Current state and architecture are in [`README.md`](README.md). The independent
review is in [`REVIEW.md`](REVIEW.md). `docs/design/requirements.md` is the
source of truth.

This file only treats something as verified when it has direct evidence on
KWin 6.8.2 / Qt 6.12. Code that exists but has not been exercised is listed
under “code present, not re-exercised”, not under “done”.

## Evidence from the latest pass (2026-11-13, nested KWin, 1280×720)

- `mise run kde:build` builds `build-kde/bin/ultrabolic.so` against KWin 6.8.2.
- `mise run kde:test` now runs the field-math unit tests (CTest target
  `field-math`): ease anchors, band normalisation, monotonicity, and exact
  drag equilibria.
- `mise run kde:smoke` starts a private headless nest, loads the effect,
  reports `redirects=1`, and asserts `enabled=true` and `redirects >= 1`. The
  screenshot shows the grid and a field-scaled `foot` window.
- D-Bus lifecycle: `org.kde.kwin.Effects.unloadEffect ultrabolic` makes
  `isEffectLoaded` false; `loadEffect` makes it true again; the
  `org.kde.kwin.ultrabolic.state` call still answers; nest shutdown is clean.
- Titlebar drag on a scaled window: press at the drawn titlebar, drag right,
  hold for 1.2 s, release. `moveScale` was `0.184337` both during the hold and
  after release, and the drawn box stayed inside the right edge.
- Alt+left drag from the drawn titlebar to the left edge with symmetric
  one-third bands: `moveScale` was `0.18559` during the hold and after release,
  and the drawn box stayed inside the left edge.
- Esc cancel of a native move started from scale 1: drag from `x = 200` toward
  `x = 900`, press Esc. `frameGeometry` returned to `x = 200` and the window
  was drawn at scale 1, not settled at the pointer.
- Decoration policy: two titlebar left clicks 300 ms apart on a scaled window
  maximized it (the second `processDecorationButtonPress` ran KWin's
  double-click operation), and a single press-and-drag still moved the window.
- Config creation while running: reload with no file made the effect report
  `<defaults>`; writing `~/.config/ultrabolic/config.toml` afterwards was
  noticed and the effect switched to the new file without a D-Bus call.
- Widget card corners: `CaptureActiveWindow` shows alpha 0 at the rounded
  corners after `#ultrabolic-terminal { background: transparent; }`; the GTK
  theme window background (colour and image) no longer shows through.
- Widget detach/reattach: a 15 px pull from the usable edge stays a widget;
  more than `detach_fraction` of the stash band (≈21 px at 1280) restores the
  original; a new press on the restored window wraps it again immediately.
- Window/toplevel capture policy: KWin’s
  `ScreenShotManager::takeScreenShot(Window*)` renders the `WindowItem`
  directly through the scene renderer, bypassing effect `drawWindow`. Source
  inspection only; no runtime window-capture test was added.
- Latest benchmark (1920×1080, 60 fps animating client, 8 s × 2, true median):
  loaded-off 5.6%, grid-only 5.6%, scaled 6.4%, scaled+grid 6.2%,
  scaled+grid without mips 6.4%. The benchmark asserts `redirects > 0` before
  every scaled scenario. It measures the render path; re-run it after any
  render-path change. FPS is still vsync-capped.

## Fixed in the 2026-11-13 follow-up pass

- [x] **Rate-limited drag scale lag.** The limiter was removed; every motion
      solves the exact equilibrium. Evidence: the right and left drags above
      were identical during the hold and after release.
- [x] **`clearHighlight()` without a current GL context.** `finishMove()` now
      makes the compositor context current before clearing the highlight
      layer.
- [x] **Unloading mid-drag left the override cursor.** The destructor removes
      an effects override cursor, and so does a move that is cancelled by a
      window deletion.
- [x] **Disabling did not release client hover.** `setEnabled(false)` now sends
      pointer leave and drops press/grab/decoration state.
- [x] **Config creation was not watched.** Both candidate directories
      (`~/.config` and `~/.config/ultrabolic`) and any existing files are
      watched; creating a local override while the shared file (or no file) is
      active triggers a reload. Verified in the nest.
- [x] **Reserved-edge clamp.** `clampX()` uses
      `workspace()->clientArea(PlacementArea, output)` (panel/dock struts and
      gaps) instead of the raw output rect, and the horizontal bound is
      computed from the decorated frame box rather than the shadow box. The
      port reserves no space of its own, so nothing is added back. The left and
      right clamps were exercised.
- [x] **Resize from the drawn edge/corner.** A left press within 7 logical
      pixels of the drawn frame border starts a custom resize for a field-scaled
      window. The desired drawn frame box is moved by the pointer, clamped to
      the usable area and the client minimum, then converted back to a real
      frame through the shadow margins and the field scale (including the fit
      cap). The cursor changes to the matching resize shape, the press has a
      three-pixel threshold, and release settles without a jump. Verified in the
      nest: a right-edge drag moved the drawn edge 1:1 (right edge 1156→1216 for
      a 60 px pointer move) while the opposite drawn edges stayed fixed; a
      bottom-right corner drag changed both axes. Decoration buttons still take
      priority over the resize border.
- [x] **Usable-edge fit cap.** The shared field math now has `fitScaleAt()`:
      when a drawn field box would cross a clamped usable edge, the outer edge
      is pinned to the bound and the scale shrinks (never below the minimum
      field scale, never growing). `scaleFor()` uses it at rest and `updateMove()`
      applies the same fixed-point cap during a drag. Verified with a 2000 px
      window on a 1280 px output: at rest the drawn right edge was inside the
      output; during a right-edge drag `moveScale` reached the minimum
      `0.111111` and the drawn box stayed at the edge instead of overflowing.
- [x] **Drawn box included shadow margins in the clamp.** The clamp now uses
      `frameGeometry()`; `scaleFor()`/`drawnBox()` still use the visible box
      because that is the render anchor.
- [x] **Native-move cancel was exact-match only.** The press handler records
      `frameGeometry()` at the press, and `beginNativeMove()` uses that frame
      when a press snapshot exists. Esc after a late native-move start was
      verified above.
- [x] **Multi-output drag mixed two outputs.** `clampX()` takes the output used
      by `updateMove()`; the final release clamp uses the window’s output.
- [x] **Per-output caches were not pruned.** `EffectsHandler::screenRemoved`
      now drops the `OverlayCache` entry (with the GL context current) and the
      `m_lastRows`/`m_screenDamage`/`m_gridDrawn` keys.
- [x] **Offscreen render could sample backdrop blur/contrast.** `maybeRender()`
      clears `WindowForceBlurRole` and `WindowForceBackgroundContrastRole`
      around `effects->drawWindow()` and restores them afterwards, matching
      `CrossFadeEffect`. Live Plasma with blur/contrast enabled is still
      unverified.
- [x] **Wheel over a scaled decoration was swallowed.** If the client input
      surface cannot be entered, the wheel is offered to the decoration and,
      if it is not accepted, allowed to fall through instead of being consumed.
- [x] **Band-sized highlight texture.** The drag highlight is built only for
      the vertical band that can contain the moving window
      (`OverlayCache::highlightTextureFor()` returns a `HighlightTexture` with
      its output-local top/height) and rendered at that offset. It is no longer
      a full-output upload per row-set change. Verified mid-drag: the orange
      rows stayed aligned with the gray grid rows.
- [x] **Relative pointer motion and warps were not mirrored.** Motion returns
      now call `relativePointerMotion()` with the delta divided by the field
      scale, and warped motion uses `notifyPointerWarp()`; both mirror KWin’s
      `ForwardInputFilter`. Not exercised with a relative-pointer client yet.
- [x] **Decoration actions beyond buttons.** A titlebar press now runs
      `Window::processDecorationButtonPress()`/`...Release()`, so double-click,
      mouse-command policies and the window menu are KWin’s, while the effect
      still takes over the drag. Double-click maximize and titlebar drag were
      verified; the window menu and a non-default mouse-command binding are
      not.
- [x] **KDE unit tests.** `ports/kde/tests/test_field.cpp` is built by CMake as
      `ultrabolic-field-test` and registered with CTest
      (`mise run kde:test`). The solver test exposed an exact-root bisection
      bug: an endpoint equal to the root was treated as the opposite sign and
      the search moved past it. The bisection now handles exact endpoints and
      compares strict signs.
- [x] **Smoke test assertions.** `kde:smoke` fails if the screenshot is
      missing, the effect is disabled, or `redirects < 1`.
- [x] **Benchmark median.** Even repeat counts average the two middle values.
- [x] **Shell robustness.** `nest.sh` uses arrays instead of a `bash -c` string,
      checks that a PID belongs to KWin before signalling it, and quotes the
      nest environment. `effect.sh` never falls back to the live session when a
      nest bus file exists.
- [x] **`shot.py` cleanup.** Both pipe descriptors are closed in `finally`
      blocks and the decoded image mode is normalised before saving.
- [x] **Unused helpers.** `minScale()` and `m_hoverWindow` were removed.

## Open — behaviour not implemented

- [ ] **Drag-and-drop remapping.** DnD coordinates still use real geometry.
- [ ] **Popup anchor for scaled parents.** KWin popups are separate windows;
      they keep the real parent anchor and can appear detached from the drawn
      box. They are still hit-tested at their real position.
- [ ] **Popup/dialog stability test.** Verify a menu or attached dialog does not
      change the parent’s drawn size. KDE uses the parent’s own frame/visible
      geometry and excludes popups, so this should hold, but it has not been
      exercised.
- [ ] **Window menu and non-default titlebar commands.** The default
      double-click and titlebar drag work; verify the window menu from a
      right-click and a user-configured mouse command on a scaled window.
- [ ] **KWin snapping / edge outlines.** While a pointer move is taken over, the
      effect consumes motion at the `Effects` filter weight, so KWin’s electric
      borders, Shift-tiling and edge outlines do not run for the affected
      floating window.
- [ ] **`tiled_scope = "focus"`.** Parsed (`config.h:30`, `config.cpp:139-151`)
      but unused. KWin’s tiling area is not pluggable; this needs an
      approximation or a documented, accepted gap.
- [x] **Widgets (requirements §12).** `effect.cpp` reads the shared
      `[widgets]` rules, matches app id/title/process, triggers after the drawn
      frame reaches the usable stash edge and holds for `dwell_ms`, launches
      the widget detached with a correlation token and size environment,
      correlates it by token/descendant PID, pins it to the usable edge at its
      authored size (**1:1**, not field-scaled), hides the original with
      `Window::setHidden()`, and restores it on widget drag-back (using
      `detach_fraction`), widget deletion, rule change, disable and unload.
      Verified in the nested KWin: hold-trigger launch, 1:1 widget, drag-back
      restore, and an immediate release that correctly does not trigger.
      The trigger uses the drawn frame edge rather than a minimum field scale,
      so wide windows whose centre stays above `edge_scale` still switch; the
      usable edge is the placement area, so it works with no panel/sidebar.
      A widget stays 1:1 for the whole drag gesture; the field solver is
      skipped until `switchBackDuringMove()` swaps the original window in under
      the cursor, so un-sticking no longer shrinks the card first. Detach uses
      the pull distance from the usable edge (`detach_fraction` of the stash
      band), matching the Hyprland port, rather than waiting for the focus
      horizon; a new press re-arms the original immediately, and leaving the
      edge band during a move clears the suppression. The source window is
      hidden before the card is placed. The `terminal-gtk` card window is
      styled by the `ultrabolic-terminal` widget name with the `background`
      shorthand, which clears the desktop GTK theme's window background
      (colour and image) and leaves the rounded corners transparent.
      `push_fraction` widens the edge tolerance. A real noctalia/dux widget
      process and multiple simultaneous slots are still unexercised.
- [ ] **Rotation verification.** The overlay damage clip and the "upper window
      in damage" test now use framebuffer coordinates and the output transform,
      and the projected grid quad carries the transform. This is still
      unverified: the virtual nest has no rotated output. Test 90/180/270 and a
      flipped transform, including the highlight band and partial damage.
- [ ] **Multi-output runtime test.** Geometry, caches and the drag clamp now use
      one output consistently, but only one headless output has been exercised.
      Test a cross-output drag and a removed output.
- [ ] **Grid fallback can draw over the cursor.** When only the wallpaper is
      damaged, the grid is painted from `paintScreen` after the scene, so it can
      cross the cursor overlay. A scene/background hook is needed for a complete
      fix.
- [ ] **Live Plasma verification.** The headless nest is tested; a live tty
      Plasma session, real noctalia/dux shell and panel struts still need a pass.
      In particular, re-check backdrop blur/contrast with the new role clearing.
- [ ] **Noctalia/dux layering.** Quickshell background + top bar was tested; a
      real noctalia/dux configuration has not.

## Open — correctness / lifecycle

- [ ] **Dead-area clicks over a bare wallpaper are still swallowed.**
      `windowAt()` now returns the shell/window surface behind a scaled
      window's dead area instead of `nullptr`, so clicks and wheel pass through
      to a background layer-shell surface, panel or window behind. When no
      surface exists at all (a bare wallpaper with no desktop surface), the
      event is consumed rather than synthesized into a desktop click.
- [ ] **Verify the fit cap with a panel strut and mid-drag reservation.** A
      crossed-bounds wide window is verified; the nest has no panel strut, so a
      live sidebar/bar, a changed usable area during a drag, and the port's own
      tiled reservation still need a live-session pass.
- [ ] **CSD native-move takeover does not start on Pinta.** Re-tested
      2026-11-13: the press is delivered to the client path and `forwardButton`
      sends press/release, but Pinta never issues `xdg_toplevel.move`, so no
      native move starts. Alt+left-drag still works. The surface-local
      coordinate delivered to the client after `enter()` did not match the
      expected frame-local coordinate; investigate the CSD surface position /
      input transform before claiming this as supported.
- [ ] **Verify grid partial damage.** The independent review claimed the grid
      scissor is vertically flipped twice. A direct red-grid scissor test showed
      the current pre-flip is required, but this needs a partial-damage
      screenshot (not `ScreenShot2`, which forces a full repaint). Do not change
      the flip without reproducing a partial-damage artifact.
- [ ] **One-frame drag damage at the top/bottom edge.** Per-motion damage covers
      old/new boxes; the flash is not proven eliminated.
- [ ] **Show-desktop verification.** Hidden-by-show-desktop windows are excluded
      from the redirect/field set and caches are cleared on the signal, but the
      headless nest has no functional show-desktop toggle. Live Super+D test
      pending.
- [ ] **Screencast region/window capture runtime test.** Full-output
      `ScreenShot2` includes the grid and scaled windows (seen in the nest).
      Window capture is pristine by KWin’s source path; add a real capture test
      and check that a region capture matches the same crop of a full capture.

## Code present, not re-exercised after the latest edits

These were exercised in an earlier nest pass, but the latest input changes
touched the same paths, so they are not “done”:

- [ ] Pointer mapping 1:1 in `wev`, subsurface mapping, and dead-area rejection.
- [ ] Titlebar drag of an SSD window at scale 1 and CSD native-move takeover
      from `s = 1` (Pinta and `foot`).
- [ ] Implicit-grab continuation when the pointer leaves the drawn box.
- [ ] Decoration close button on a scaled SSD window.
- [ ] Grid behind a Quickshell background and a top bar; grid behind a KDE panel.
- [ ] Mipmapped text sharpness at `s ≈ 0.4` (rendering works; sharpness has not
      been compared).
- [ ] Mipmap fallback stickiness and the no-mips path after a driver failure.
- [ ] Maximized/tiled/fullscreen exclusion and show-desktop exclusion.
- [ ] Seat timestamps and `nativeButton` forwarding.
- [ ] Touch remapping: a touch sequence that starts on a scaled window is
      mapped through `toReal()` and delivered with `notifyTouchDown/Motion/Up`
      (and cancelled on window deletion/disable). The nest has no touch
      injector, so this is code-only.
- [ ] Relative-pointer client behaviour after the new delta scaling and warp
      forwarding.

## Source-confirmed only (no runtime claim)

- `kwin.ultrabolic` logging defaults to `QtInfoMsg`; event logs are `qCDebug`.
- Metadata has no `Id` field.
- Config is never created automatically; `common/config/config.toml` is the
  example.
- Non-finite TOML values are sanitized; unknown keys warn.
- Mipmap failure is sticky until `mipmaps` changes.
- Second-button presses stay with the active implicit grab.
- Moving into a decoration sends pointer leave to the client; `leave()` checks
  the seat’s focused surface.
- `leave()` does not clear another component’s seat focus.
- GL context is made current around overlay invalidation, window unredirect,
  highlight clearing and effect teardown.
- Offscreen renders clear and restore the forced blur/contrast roles.
- `nest.sh script` uses a unique KWin script name; `bench.py` asserts
  `redirects > 0`.
- `nest.sh down` refuses to signal a PID that is not KWin.

## Open — tooling / benchmark / tests

- [x] **Abandoned nests and fixtures piled up.** Each `nest.sh up` that no one
      stopped kept a `kwin_wayland --virtual`, its private bus, portals and
      clients alive; 35 such nests held about 5 GB and swapped out the rest of
      the machine. Nests now stop themselves after `NEST_IDLE_TIMEOUT` or
      `NEST_MAX_LIFETIME`, `up` reaps expired ones, `reap` stops all, and `down`
      kills the session's process group. `run-session` applies the same rule to
      fixtures (an explicit `--state`).
- [ ] **Benchmark frame-time metric.** `frameCount` is a vsync-capped
      `paintScreen` counter, so wall-clock FPS is not a render-cost metric. The
      benchmark now documents this and reports `cpu_ms/frame` (KWin CPU time per
      painted frame) as the primary relative number. A true frame-time
      histogram still needs external capture/profiling.
- [ ] **`tiled_scope` is parsed but unused.** Either implement the focus-band
      reservation or remove the key and the `Config::tiledScope` field.
- [ ] **Hyprland adoption of the shared field math.** The KDE port now uses
      `common/field/field_math.h`; the Hyprland copy still needs to switch to it
      (including the shared exact-root bisection fix).

## Shared rules

See [`docs/design/interaction-edge-cases.md`](../../docs/design/interaction-edge-cases.md).
Before adding a fix for a live interaction bug, read
[`docs/development/debugging-interaction-bugs.md`](../../docs/development/debugging-interaction-bugs.md).
