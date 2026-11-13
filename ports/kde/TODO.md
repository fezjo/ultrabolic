# KDE/KWin port — task list

Current state and architecture are in [`README.md`](README.md).

## Open

- [ ] **Resize from the drawn edge/corner.** Custom resize is not hooked; KWin's
      real-geometry resize path remains.
- [ ] **Touch remapping.** Pointer/button/wheel are mapped; touch is left to KWin.
- [ ] **Drag-and-drop remapping.** DnD coordinates still use real geometry.
- [ ] **Popup anchor for scaled parents.** KWin popups are separate windows; they
      keep the real parent anchor and can appear detached.
- [ ] **Popup/dialog stability test.** Verify a menu or attached dialog does not
      change the parent's drawn size.
- [ ] **Rotation.** The overlay texture is built unrotated; fractional scale is
      handled through RenderViewport.
- [ ] **Multi-output.** Geometry and caches are per output, but only one headless
      output has been exercised.
- [ ] **One-frame drag damage at the top/bottom edge.** Per-motion damage covers
      old and new boxes; the flash is not proven eliminated.
- [ ] **Live Plasma performance.** The headless benchmark is within ~0.5 pp of the
      loaded-off baseline; a live Plasma session is unmeasured.
- [ ] **Band-sized highlight texture.** The highlight layer is full-output; it is
      separate from the grid, so dragging does not rebuild the grid.

## Shared rules

See [`docs/design/interaction-edge-cases.md`](../../docs/design/interaction-edge-cases.md).
Before adding a fix for a live interaction bug, read
[`docs/development/debugging-interaction-bugs.md`](../../docs/development/debugging-interaction-bugs.md).
