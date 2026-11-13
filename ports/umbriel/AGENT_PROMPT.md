# Agent prompt — Umbriel port

This is the brief from the first implementation pass. Current state is in
[`README.md`](README.md) and [`TODO.md`](TODO.md).

You are completing the Umbriel port of **ultrabolic**.

## Repositories and orientation

- Main project: `/home/fezjo/src/ultrabolic`
- Umbriel clone: `/home/fezjo/src/umbriel` (commit `0c1f125`; the ultrabolic
  patch is already applied there)
- Read first, in this order:
  1. `/home/fezjo/src/ultrabolic/docs/design/requirements.md` — the behaviour spec and
     acceptance checklist. Sections 1–13 all apply.
  2. `/home/fezjo/src/ultrabolic/ports/hyprland/PLAN.md` — architecture and gotchas.
  3. `/home/fezjo/src/ultrabolic/ports/hyprland/src/*` — the working Hyprland reference.
  4. `/home/fezjo/src/ultrabolic/ports/umbriel/README.md` and
     `0001-ultrabolic-layout-mode.patch`.
  5. Umbriel's `docs/user/layout.md`, `src/layout/layout.h`,
     `src/workspace/workspace.*`, `src/view/*`, `src/input/cursor.cpp`,
     `src/scene/cairo_buffer.*`, `SCOPE.md`.
- Do not modify `/home/fezjo/src/ultrabolic/ports/hyprland/`, `ports/kde/`, or
  `widgets/`. Report changes as a patch in `ports/umbriel/` when finished.

## What already exists

The patch adds `LayoutMode::Ultrabolic` as a scrolling-compatible mode:

- `[layout] mode = "ultrabolic"` in Umbriel's config, plus the keybind-cycle
  and parser entries.
- `src/layout/ultrabolic_config.{h,cpp}` reads
  `$XDG_CONFIG_HOME/umbriel/ultrabolic.toml` then
  `$XDG_CONFIG_HOME/ultrabolic/config.toml` (mtime-cached).
- `Workspace::effectiveStruts()` adds `band_left`/`band_right` (fractions of
  output width) to the tiled area, so tiled windows stay in the centre band.
- Floating windows, the grid, pointer remapping, highlighting, clamping and
  widgets are **not** implemented yet. It compiles but was only tested nested.

## Goal

Make the `ultrabolic` layout mode deliver the full concept, in this order.
Compile after every stage; do not leave the tree broken.

1. **Grid scene buffer.** Draw the field grid with Cairo into
   `src/scene/cairo_buffer.*`, behind the workspace's windows. Rebuild on output
   resize/scale and config change. Follow requirements §3: verticals at
   `A(x) = ∫dx/s(x)` multiples of `CELL`, rows at `y = H/2 + k·CELL·s(x)`, square
   cells, real strokes, one texture per output, 2–2.5 device px at ~0.10 alpha.
   Add the drag-highlight rows (§4) with the signed-row and four-corner band
   damage rules.
2. **Floating-window scaling.** Umbriel has no `IWindowTransformer`. Scale the
   view's content and chrome in place: per-view scale from the real box centre
   (requirements §1.3), apply it by scaling every `wlr_scene_buffer` destination
   and the border/shadow/blur nodes, and offset the content tree to the scaled
   box. The overview's thumbnail code (`src/overview/overview.cpp`) is the
   reference for scaled buffers/chrome. Keep the client's real geometry; never
   send a configure. At `s = 1` take the normal path.
3. **Pointer mapping and hit test.** Map surface-local coordinates in the cursor
   path (`src/input/cursor.cpp`) for enter and motion, including subsurfaces and
   the xdg geometry offset. Reject hit tests outside the drawn box and retry
   behind it. Follow requirements §6 exactly; the Hyprland input hooks are the
   reference, including the visual-hotspot drag formula (§5.1).
4. **Dragging.** Record the drawn hotspot at drag start; place the real box so
   the drawn hotspot stays under the pointer. Solve the exact scale equilibrium
   by bracketing/bisection, animate a per-view scale override toward it, use
   the override for render/input/clamp, and clear it on release. Clamp only the
   left/right edges, only on sides whose stash band is non-zero; never clamp
   vertically. Damage the transformed box after the final scale (see ports/hyprland/PLAN.md).
5. **Config.** Same precedence as every port: native Umbriel overrides if the
   port exposes them, then `~/.config/umbriel/ultrabolic.toml`, then
   `$XDG_CONFIG_HOME/ultrabolic/config.toml`, then defaults. Do not create a
   config file automatically. Re-read on mtime change or Umbriel config reload.
6. **Switch-to-widget.** Add the rule matching and hide/restore mechanics from
   requirements §12. The two widget programs already exist in
   `/home/fezjo/src/ultrabolic/widgets/`; launch them as ordinary windows in the
   stash slot, hide the original without unmapping it, and restore it on
   drag-out. Supervise widget exit.
7. **Docs/tests.** Update `ports/umbriel/README.md` with status, patch, build
   and test steps. Keep code comments behavioural, not historical.

## Environment and testing

- Meson/ninja, wlroots 0.20.2. `nlohmann_json` was missing on this machine; the
  current build used a local pkg-config shim at
  `/tmp/opencode/pkgconfig/nlohmann_json.pc` and headers in
  `/tmp/opencode/nlohmann_json/include`. On a normal machine install
  `nlohmann-json`; then `rm -rf build && meson setup build --buildtype=release`.
- Build: `ninja -C /home/fezjo/src/umbriel/build`. It must compile cleanly.
- Do **not** run Umbriel as the user's main session. Test nested inside the
  current Hyprland session:
  ```bash
  cd /home/fezjo/src/umbriel
  WAYLAND_DISPLAY=wayland-1 WLR_BACKENDS=wayland \
    ./build/umbriel -c /tmp/opencode/umbriel-test.toml -s foot
  ```
  A minimal validated config is at `/tmp/opencode/umbriel-test.toml`. Use
  `umbriel msg` to inspect, and close the nested window when done.
- The user's daily compositor is Umbriel: never kill or reconfigure the running
  session, and do not overwrite `~/.config/umbriel/config.toml`.
- Screenshots: `WAYLAND_DISPLAY=wayland-1 grim ...` works from the Hyprland
  session; inside nested Umbriel use its own test tooling.

## Definition of done

- `ultrabolic` mode passes the relevant acceptance checks in
  `docs/design/requirements.md` §10, §13.3 on a nested session.
- Grid, floating scaling, pointer remap/hit test, drag grab/clamp and widget
  switch work; `s = 1` is the normal path.
- No client reconfigure from the field; no crash on config reload, output
  hotplug, or widget exit.
- A rebased patch in `ports/umbriel/`, README updated, build clean.
- Report: files changed, patch path, build/test commands and results, anything
  unverified (e.g. real multi-output or Xwayland).
