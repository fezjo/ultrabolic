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
hyprctl plugin load "$PWD/build/ultrabolic.so"
hyprctl plugin list        # confirm it is loaded
hyprctl ultrabolic         # registered IPC command, prints the field state
hyprctl plugin unload "$PWD/build/ultrabolic.so"
```

`hyprctl dispatch ultrabolic` does **not** work on 0.57 with a Lua config
(`~/.config/hypr/hyprland.lua`): the dispatch path there is a wrapper around
`hl.dispatch(<lua expression>)`, so a dispatcher registered by a plugin is
unreachable from a shell. The plugin registers a hyprctl command instead, which
sits alongside `monitors`, `clients` and the rest.

To reload after rebuilding, unload then load again. If a load fails mid-way the
compositor can be left with the old copy resident; restarting the session is the
reliable reset.

The `.so` must be built against the same Hyprland version that is running —
0.57.2 here. A plugin built against different headers fails to load rather than
misbehaving, which is the good failure mode.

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
