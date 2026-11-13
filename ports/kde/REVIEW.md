# Independent code review

An independent reviewer with fresh context reviewed the KDE/KWin port on
2026-11-13 against KWin 6.8.2, the shared requirements, and the Hyprland
reference. The review was read-only; this file records its findings and what
happened to them.

## Fixed after the review

- **Release clamp overflow.** The drag clamp used the in-drag override scale.
  `finishMove()` now iterates the visual-box clamp with the final field scale
  before dropping the override.
- **Benchmark measured an unscaled window.** `nest.sh script` reused the same
  KWin script name, so KWin ignored the second placement. It now uses a unique
  name, and the benchmark asserts `redirects > 0` for scaled scenarios.
- **Debug logging was enabled by default.** `kwin.ultrabolic` now defaults to
  `QtInfoMsg`; per-event `qCDebug` diagnostics stay off unless explicitly
  enabled.
- **Drag end rebuilt the grid texture.** Highlight invalidation is now separate
  from the grid cache; a drag release only drops the highlight layer.
- **Mipmap fallback retried every frame.** Failure is now sticky until the
  `mipmaps` setting changes again.
- **Maximized windows were field-scaled.** `MaximizeRestore` is now required.
- **Second-button presses broke an active implicit grab.** Presses while a
  grabbed client is active are forwarded to that client.
- **Decoration hover left the client's hover state active.** Moving into a
  decoration now sends pointer leave for the client surface.
- **`leave()` could clear another component's seat focus.** It now checks the
  seat's focused surface before sending leave.
- **Native move takeover handled keyboard moves and cancellations.** Only moves
  with a real press snapshot are taken over; a native cancel restores the
  initial geometry instead of settling to the pointer.
- **Input forwarded stale timestamps and Qt button numbers.** Handlers set the
  seat timestamp and forward `nativeButton`.
- **Non-finite TOML values** are replaced with defaults during validation.
- **GL context handling** was added around scaled-window and overlay teardown.
- **Metadata Id warning** removed from the effect metadata.
- **Config seeding** no longer creates a file automatically; it follows the
  current commented-example policy. `common/config/config.toml` is the copy
  source.

## Follow-up pass (2026-11-13)

A second pass addressed most of the actionable review items. Details and
runtime evidence are in [`TODO.md`](TODO.md); the short version:

- Removed the drag scale rate limiter. Every motion solves the exact
  equilibrium, so a fast drag that stops no longer leaves the drawn size
  behind. Held-drag state was identical before and after release on both sides.
- Native-move cancellation compares against the frame captured at the press,
  not at the later interactive-move start; an Esc test restored the original
  geometry.
- Clamp uses the usable placement area (`clientArea(PlacementArea, output)`)
  and the decorated frame box. Per-output caches are dropped on
  `screenRemoved`, and the drag clamp uses one output.
- Offscreen renders clear/restore `WindowForceBlurRole` and
  `WindowForceBackgroundContrastRole`, matching `CrossFadeEffect`.
- Highlight clearing and effect teardown make the GL context current; the
  destructor and `setEnabled(false)` remove the override cursor, send pointer
  leave and drop grab state.
- Config watching covers both candidate directories, so creating a local file
  while no file (or the shared file) is active is noticed.
- Relative motion is scaled and forwarded, warps use `notifyPointerWarp()`, and a
  wheel over a scaled decoration falls through instead of being consumed.
- Titlebar presses now go through KWin’s decoration policy
  (`processDecorationButtonPress/Release`): double-click maximize and titlebar
  drag work on a scaled window.
- Added a `field-math` CTest target and `mise run kde:test`. Writing the test
  found and fixed an exact-root bisection bug in `solveFieldScale()`.
- Smoke test assertions, benchmark median, shell quoting/PID checks, D-Bus nest
  isolation and `shot.py` descriptor cleanup were fixed.

## Open / not addressed

- **Grid fallback draws over the cursor.** When only the wallpaper is damaged,
  the fallback grid is painted after the scene, so it can cross the cursor
  overlay. A scene/background hook is needed for a complete fix.
- **Popups still use the real parent anchor.** They are usable, but a menu
  opened from a scaled window can appear detached from the drawn box.
- **Reserved-edge verification.** The usable-area clamp is implemented, but a
  live panel/sidebar strut, a crossed-bounds wide window and a mid-drag
  reservation change have not been exercised.
- **Window menu / custom titlebar commands.** The default double-click and
  drag path work; right-click menus and user-configured mouse commands on a
  scaled window are unverified.
- **CSD native-move takeover does not start on Pinta.** The forwarded press
  reaches the client path but Pinta never calls `xdg_toplevel.move`; Alt+drag
  works. The delivered surface-local coordinate differs from the frame-local
  expectation, so the CSD input transform needs a dedicated fix.
- **KWin snapping/edge outlines** are bypassed while a pointer move is taken
  over; the effect consumes motion at the `Effects` filter weight.
- **Touch remapping** is implemented (code-only; the nest has no touch
  injector). Drag-and-drop is not remapped.
- **Rotation** is transform-aware in the overlay path (framebuffer damage,
  projected quad), but it has not been verified on a rotated or flipped
  output; the virtual nest has none. Fractional scale is handled through
  `RenderViewport`.
- **Relative-pointer clients** have code but no runtime test.
- **Live Plasma blur/contrast** with the new role clearing is unverified.
- **Dead-area clicks over a bare wallpaper** are still consumed. A click or
  wheel now passes through to a shell/window surface behind the scaled window
  (including layer-shell backgrounds and panels); only a point with no surface
  at all remains swallowed.
- **Benchmark frame time** is still derived from a vsync-capped paint-pass
  counter; the benchmark now documents this and reports `cpu_ms/frame` as the
  relative frame-cost metric. A true wall-clock frame-time histogram needs
  external capture.

## Disputed finding

The reviewer reported that the grid scissor is vertically flipped twice. A
direct red-grid scissor test in the nest (pass a top-left rectangle to
`GLTexture::render`) showed the grid appearing in the bottom-left, so the
pre-flip currently in `drawGrid()` is required. The reviewer's code reading was
not reproduced; this item should be rechecked before changing it.

## Verification performed

- Build with `mise run kde:build` against KWin 6.8.2
- Private headless nest, 1280×720 and 1920×1080
- Effect load, grid + scaled windows, Alt-drag and highlight
- D-Bus reload, enable/disable, unload/load and nest shutdown
- Valid benchmark run with the scaled-state assertion
