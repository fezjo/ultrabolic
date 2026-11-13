# Interaction edge cases (all ports)

These are the behaviours that break first in every implementation. They are
implementation-neutral: use them as a checklist for Hyprland, KWin/Umbriel and
any future port. Each item should have a test, not just a manual check.

## Dragging: press, threshold, release

- **Press must not move the window.** A Super+click with no movement must leave
  position, size and field scale unchanged. Do not apply drag math on press,
  and do not call a layout-changing operation (e.g. dropping reservations) until
  a drag has actually started.
- **Respect the compositor's drag threshold.** Until the threshold is reached,
  do nothing: no scale override, no position write, no reservation change. A
  1–2 px movement must not jump to a different field solution.
- **Press math and release math must be identical.** Store the grabbed point in
  drawn-box coordinates once, at press. Every motion and the release must use
  the same equation:
  `centre = pointer + (extent/2 - hotspot) * scale`,
  `scale = fieldScale(centre)`,
  `drawnTopLeft = pointer - hotspot * scale`.
  If release recomputes from different values, the window grows/shrinks or
  shifts on release.
- **Live size must be correct while dragging,** not only on release. Rate
  limiting a scale override makes a fast drag lag: the window is the wrong size
  until the next mouse event. Either solve exactly every motion or converge
  independently of motion events. Do not leave a stale override at release.
- **No release jump.** The scale that was drawn at the last motion must equal the
  scale derived from the final real geometry. If they differ because of rounding
  or an animation, fix the geometry before clearing the override; do not let
  release change size.
- **Damage both the old and new drawn boxes** when an override is cleared. The
  old (override) box and new (field) box can differ; damaging only one leaves a
  stale full-size window behind.

## Reserved edges (bars, docks, sidebars)

- **The clamp edge is the usable edge.** When a bar, dock or sidebar reserves
  space at the output's left or right side, the horizontal drag bound moves
  inward by that reservation. Do not assume the surface touches `x = 0` or
  `x = width`: gaps, margins and rounded bezels keep bars inset, while the
  compositor still reports their exclusive zone.
- **Read reservations, not identities.** A layer-shell namespace, window class
  or process name is not a reliable "this is a sidebar" signal. Use the
  compositor's reserved/strut area (or equivalent) and treat a reservation on
  the stashed side as a bound.
- **Exclude your own stash reservation.** The port's own reserved stash bands
  must not feed back into the clamp, or a window can never be dragged all the
  way into the stash. Static user reservations on the same edge do count.
- **A reservation change is not a window move.** If a sidebar opens or closes
  during a drag, update the bound on the next motion; never write window
  geometry just because the reserved area changed.
- **Clamp the drawn box at the final scale.** Pulling a window inward raises
  its field scale and widens the drawn box. Clamping with the pre-clamp scale,
  or with the content width instead of the decorated field-box width, leaves
  the window past the edge. Iterate or solve the final drawn edge, and test
  with a wide window, where the error is largest.
- **A window wider than twice the stash band is pinned, not parked at 1:1.**
  The scale is sampled at the centre, so a plain field scale would move the
  centre inward and grow the window instead of shrinking it. Cap the effective
  scale by the drawn-box fit (`2·(centre − edge)/W`), never below the minimum
  scale: the outer edge stays pinned to the usable edge and the window shrinks
  inward. The window may then be smaller than the grid scale at its centre;
  that is intentional. Do not “fix” wide windows by allowing unbounded
  off-screen overflow.
- Test with: a bar inset by a gap; a sidebar on the stashed side; a sidebar on
  the non-stashed side (it must not add a clamp when that band is zero);
  `tiled_scope` on and off; and a sidebar toggled mid-drag.

## Tiled windows

- **A tiled window is never a field window.** Do not write its geometry, do not
  attach the transformer, do not remap its pointer coordinates, and do not start
  a field resize for it.
- **Never change layout state on press for a tiled drag.** Dropping/adding
  reservations or invalidating monitor geometry at drag-begin reflows the layout
  on a simple click and makes tiled windows jump. If reservations have to change
  during a tiled drag, do it only after the drag threshold and restore them on
  drop.
- **`tiled_scope = focus` reservations must not leak into other modes.** Turning
  the field off must drop the reservation, invalidate the layout and retile.
- Test: two tiled windows, Super+drag one slightly, compare geometry with the
  field on and off. The layouts must be identical.

## Focus and borders

- **Focus changes must damage the full old and new windows.** The field-scaled
  border is drawn from the transformer's offscreen pass; a partial damage box
  leaves half of the old/new focus outline on screen.
- Hovering or moving onto a border must not start a resize unless
  `resize_on_border` (or the platform equivalent) is enabled.
- When a drawn-border resize is enabled, focus the window before starting it;
  do not swallow the press into a half-focused resize.
- Resize delta must be divided by the field scale so the drawn edge tracks the
  pointer one-to-one.

## Popups, menus, tooltips

- **Never scale popup content.** The parent window is scaled; the popup is not.
- **Map the positioner anchor, not just the popup origin.** `anchor_rect`,
  `anchor`, `gravity`, offsets and constraint flips/slides decide where the
  popup origin sits relative to its anchor. A menu anchored at the cursor must
  have its *anchor point* at the drawn cursor; the origin may be a menu-width
  away after a flip and must stay unscaled.
- **Nested popups use the top-level popup's translation.** A submenu's offset
  from its parent popup is unscaled; it inherits the top-level shift, not an
  extra per-popup scaling.
- **CSD geometry origin matters.** Real anchor is
  `window position + floating offset - xdg geometry origin + popup offset`.
  Test with a non-zero `xdg_surface.set_window_geometry` inset.
- **Constraint flips/slides are the hard case.** A menu that flips to the left
  at the real position may not need to flip at the drawn position. Re-run the
  positioning logic in drawn space, or map the anchor and preserve the
  unscaled origin-to-anchor offset. Do not just scale the real origin.
- In-client menus (Electron/web apps) are part of the scaled window and will
  scale with it; compositor popup hooks cannot move them. Detect this before
  treating it as a popup bug.

## Turning the field off

- Remove the grid immediately (grid rendering must require enabled state).
- Clear highlights and drag overrides.
- Drop tiled reservations, invalidate monitor geometry and retile.
- Damage every monitor so windows return to their real size.
- Turning it back on must re-apply reservations and redraw the grid.

## When something is still wrong

Do not guess. Reproduce the smallest gesture and log the full state on both
sides of the compositor call. The case study and the coordinate invariants are
in `docs/development/debugging-interaction-bugs.md`; the first-pixel drag bug was a sign
error that five speculative fixes failed to find.

## Testing these cases

Synthetic test clients are useful for geometry, but they miss real toolkit
behaviour. For each port keep:

- a test window with a measurable pattern and pointer-event log;
- a virtual pointer for press/move/release and small movements;
- a real toolkit window (GTK/Qt) for menus, CSD geometry and positioner flips;
- mid-drag captures (not only after release);
- a tiled-drag control run with the field disabled;
- captures taken while the compositor is idle, with a forced damage path.

## Port status

- Hyprland: [`ports/hyprland/TODO.md`](../../ports/hyprland/TODO.md)
- KDE/KWin: [`ports/kde/TODO.md`](../../ports/kde/TODO.md)
- Umbriel: [`ports/umbriel/TODO.md`](../../ports/umbriel/TODO.md)
