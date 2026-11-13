# Umbriel port — task list

Current state and architecture are in [`README.md`](README.md).

## Open

- [ ] **Drag-and-drop remapping.** Touch down/motion is mapped; DnD coordinates
      are not.
- [ ] **Capture policy.** Output captures currently show unscaled windows and no
      grid; decide whether to match the Hyprland split (live field for
      output/region, pristine for window capture).
- [ ] **Real rotated panel / fractional desktop.** The headless display matrix
      passes; a real rotated or fractional output is unexercised.
- [ ] **Xwayland scale composition.** Field scale is composed with the X11 output
      scale, but not on a real Xwayland client.
- [ ] **Runtime layout across VT switches.** A keybind-selected layout can revert
      after switching TTY and back; diagnostics are in place.
- [ ] **One-frame drag flash** at the top/bottom edge in rare drags.
- [ ] **Band-sized highlight texture.** Still full-monitor per row-set change.
- [ ] **Gated debug logging.** Info-level logging is still on during bring-up.

## Shared rules

See [`docs/design/interaction-edge-cases.md`](../../docs/design/interaction-edge-cases.md).
Before adding a fix for a live interaction bug, read
[`docs/development/debugging-interaction-bugs.md`](../../docs/development/debugging-interaction-bugs.md).
