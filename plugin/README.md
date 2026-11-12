# ultrabolic plugin

Hyprland plugin. This is a scaffold: it loads, registers `hyprctl ultrabolic`
and reports the field parameters for the focused window. The scaling itself is
the next step.

## Build

Against the packaged headers (fastest loop while iterating):

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
```

`hyprpm` builds the same way but against the Hyprland source it clones for the
exact running version, which is what you want once the plugin is worth pinning.

## Load

```bash
./dev-run.sh               # build, load, print the field state
```

`dev-run.sh` exists because the plugin loader does not reliably honor a reload:
`dlclose()` leaves the module mapped (static TLS in C++ plugins keeps the
reference), so reloading the *same path* silently keeps running the old code.
The script copies each build to a fresh `/tmp/ultrabolic-<timestamp>.so` and
unloads the previous one, which forces a real load.

By hand:

```bash
hyprctl plugin load "$PWD/build/ultrabolic.so"
hyprctl plugin list        # confirm it is loaded
hyprctl ultrabolic         # registered IPC command, prints the field state
```

Check `/proc/$(pgrep -x Hyprland)/maps | grep ultrabolic` if you suspect a stale
module — `(deleted)` in that output means the running image is an old build.

`hyprctl dispatch ultrabolic` does **not** work on 0.57 with a Lua config
(`~/.config/hypr/hyprland.lua`): the dispatch path there is a wrapper around
`hl.dispatch(<lua expression>)`, so a dispatcher registered by a plugin is
unreachable from a shell. The plugin registers a hyprctl command instead, which
sits alongside `monitors`, `clients` and the rest.

The `.so` must be built against the same Hyprland version that is running —
0.57.2 here. A plugin built against different headers fails to load rather than
misbehaving, which is the good failure mode.

The `.so` must be built against the same Hyprland version that is running —
0.57.2 here. A plugin built against different headers fails to load rather than
misbehaving, which is the good failure mode.

## Commands

```bash
hyprctl ultrabolic            # field parameters for the focused window
hyprctl ultrabolic 0x55a447559430   # ... or for a specific window address
hyprctl ultrabolic on         # start drawing floating windows at their field scale
hyprctl ultrabolic off        # stop, back to full size
```

Only floating windows are affected: a tiled window's geometry belongs to the
layout, and writing it from outside makes the layout fight back.

Scaling is done at *render* time, not by resizing. The window keeps its real
geometry, so the client is never sent a configure and never reflows; the render
hook swaps in a smaller size and a centred position for the duration of the
`renderWindow` call and restores them after. The pointer hook then divides
surface-local coordinates by the scale, after subtracting the drawn offset.

Consequence: the window's interactive footprint is still the full-size box, so
clicks in the empty area around the drawn window still land on it.

The plugin also draws the field over the wallpaper (`RENDER_POST_WALLPAPER`):
the horizon as a green line and the iso-scale contours at 0.8 / 0.6 / 0.4 /
0.2 / 1/9 as dim amber lines, per monitor, in device pixels.

## Notes for the next step

`IHyprRenderer::renderWindow` builds its draw box from
`pWindow->size(GEOMETRIC_CURRENT)` and `pWindow->position(GEOMETRIC_CURRENT)`,
then hands `renderdata.w/h` and the surface resource to
`CSurfacePassElement`. It does not know or check the surface's logical size.

That means a window whose geometry is smaller than its surface will be *drawn
scaled down* without touching the renderer. The work is keeping the client from
being told about the smaller size, and dividing surface-local pointer
coordinates by the inverse scale, which is what the `setPointerFocus` hook is
for.
