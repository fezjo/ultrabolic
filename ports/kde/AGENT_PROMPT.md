# Agent prompt — KDE / KWin port

You are implementing the KDE Plasma (KWin) port of **ultrabolic**.

## Environment

This machine has **no KWin/Plasma** installed and no sudo. Work on a Plasma 6
machine, or first install:

```bash
sudo pacman -S --needed kwin plasma-workspace plasma-desktop \
    qt6-base qt6-declarative extra-cmake-modules cmake ninja
```

The effect QML package needs no compilation. The C++ input plugin must be built
against the **running** KWin version and rebuilt after every KWin upgrade.

## Read first

1. `/home/fezjo/src/ultrabolic/docs/design/requirements.md` — behaviour spec and
   acceptance checklist; all of §1–13 applies.
2. `/home/fezjo/src/ultrabolic/ports/hyprland/PLAN.md` — architecture and gotchas.
3. `/home/fezjo/src/ultrabolic/ports/hyprland/src/*` — the working Hyprland reference
   (render transformer, pointer remap, visual hit test, drag hotspot, clamp).
4. `/home/fezjo/src/ultrabolic/ports/kde/README.md` — the chosen KWin
   architecture and API mapping.
5. `github.com/aaronsb/kwin-canvas` — reference for a QML `KWin.SceneEffect`
   plus a C++ "passthrough" plugin and a nested KWin harness. Check its
   GPL-2.0-or-later licence before reusing code or assets.
6. KWin's public effect/input-filter APIs for the installed Plasma version.

Do not modify `ports/hyprland/`, `ports/umbriel/`, or `widgets/`. Keep the port in
`ports/kde/` unless a KWin patch is genuinely required; document any patch.

## Architecture

KWin can paint a scaled window with an effect but cannot remap input, so use two
pieces, the same split as kwin-canvas:

1. **Render effect** — QML `KWin.SceneEffect` package under
   `~/.local/share/kwin/effects/ultrabolic/`:
   - reads the shared `ultrabolic.toml`;
   - paints each window at its field-scaled, centre-anchored box;
   - draws the grid and the drag-row highlight behind windows;
   - leaves real window geometry untouched (no client configure/reflow).
2. **Input plugin** — C++ `KWin::Plugin` / `InputEventFilter`, built against
   the running KWin, loaded for that exact version:
   - maps global pointer positions through the inverse field transform;
   - forwards clicks/motion/wheel to the window under the **drawn** box;
   - rejects hits outside the drawn box and lets them fall through;
   - implements the drag hotspot and the left/right-only clamp from
     requirements §5 and §5.1 (zero stash band = no clamp on that side; never
     clamp vertically; no hardware cursor warp).

## Tasks, in order

1. **Scaffold**: `effect/metadata.json`, `effect/contents/ui/main.qml`, install
   script, disabled-by-default effect. Load it in a nested KWin session and
   paint windows unmodified first.
2. **Config**: TOML reader for the same keys/defaults as the Hyprland port.
   Precedence: native KDE values if implemented, then
   `~/.config/ultrabolic.toml`, then `$XDG_CONFIG_HOME/ultrabolic/config.toml`,
   then defaults. Reload on change or via a helper. Do not create a config file
   automatically; the repo template is the example to copy.
3. **Field render**: scale windows at `s(centreX)` with the curve
   `edgeScale^p(u)` from requirements §1. Apply the scale to the whole window
   (frame, contents, shadows). At `s = 1` bypass the effect.
4. **Grid and highlight**: same geometry as requirements §3–4. Cairo/Qt painting
   is fine; draw behind windows; cache per output; damage the band on row
   changes.
5. **Input plugin**: pointer enter/motion/button/wheel remap, subsurface-aware
   surface resolution, visual-box hit test, drag hotspot, drag clamp. Verify
   with a real app: clicking near the drawn edges must land on the expected
   client pixel.
6. **Tiled scope**: KWin's tiling area is not pluggable. Approximate
   `tiled_scope = "focus"` with a KWin script or effect-side re-tiling only if it
   can be done without fighting the user's layout; otherwise document the gap.
7. **Widgets hook**: if time allows, implement requirements §12: match a window
   being dragged to the outer edge, hide it without unmapping, place the
   matching widget program from `/home/fezjo/src/ultrabolic/widgets/` in the
   stash, restore on drag-out. Without compositor support this is the last
   piece, not a prerequisite for the field.
8. **Docs and tests**: update `ports/kde/README.md` with status, build/install,
   the exact KWin version tested, and the nested test procedure. Report
   unverified items.

## Testing

- Nested KWin is mandatory; never test by replacing a live daily session.
  `kwin-canvas`'s `dev/nest.sh` is a usable starting point: second
  `kwin_wayland`, own D-Bus/config, test clients, screenshots, fake input.
- Acceptance: requirements §10 (field, grid, no reflow, smooth drag, pointer
  mapping, dead-area clicks, clamp rules, legibility) and, if implemented, §13.3
  for widgets.
- Rebuild the C++ plugin after every KWin update; a version mismatch must fail
  to load rather than misbehave.

## Definition of done

- A KWin effect package and input plugin that build, install and work on a
  Plasma 6 session: scaled floating windows stay interactive, the grid and drag
  highlight render, pointer mapping is 1:1 inside the drawn window, dead-area
  hits fall through, and left/right clamp rules are respected.
- Shared TOML config with WM-local override; no auto-created file.
- `ports/kde/README.md` updated; no regression to the Hyprland/Umbriel ports.
- Report: KWin/Plasma versions, files, build/install/test commands, nested
  screenshots, and every requirement item not verified.
