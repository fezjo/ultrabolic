# ultrabolic plugin

Hyprland plugin implementing the scale field. Floating windows shrink as they
leave the focus band, stay live, and remain interactive; the field grid and the
drag-row highlight are drawn as cached textures. The window keeps its real
geometry, so clients are never reconfigured.

## Build

```bash
# Arch
sudo pacman -S --needed cmake cairo tomlplusplus
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
```

`hyprpm` builds from the repository root (`hyprpm.toml`) against the Hyprland
source it clones for the exact running version. The plugin requires C++23
(GCC 13 or newer) and `tomlplusplus.pc`.

## Load

```bash
./dev-run.sh               # build, load, print the field state
```

`dev-run.sh` copies each build to a fresh `/tmp/ultrabolic-<timestamp>.so` before
loading. Do not reload `build/ultrabolic.so` directly: `dlclose()` leaves a C++
plugin with static TLS mapped, so reloading the same path silently keeps running
the previous build. If a change does not take effect, check
`/proc/$(pgrep -x Hyprland)/maps | grep ultrabolic` for `(deleted)`.

By hand:

```bash
hyprctl plugin load "$PWD/build/ultrabolic.so"
hyprctl plugin list        # confirm it is loaded
hyprctl ultrabolic         # registered IPC command, prints the field state
```

The `.so` must be built against the same Hyprland version that is running. A
plugin built against different headers fails to load rather than misbehaving,
which is the good failure mode.

`hyprctl dispatch ultrabolic` does **not** work on 0.57 with a Lua config
(`~/.config/hypr/hyprland.lua`): the dispatch path there wraps the argument in
`hl.dispatch(<lua expression>)`, so a dispatcher registered by a plugin is
unreachable from a shell. The plugin registers a hyprctl command instead, which
sits alongside `monitors`, `clients` and the rest.

## Session

Hyprland started from a bare TTY does not update the `systemd --user` or D-Bus
activation environment. D-Bus activated applications then keep the socket name
of a previous compositor and open on a dead or different display. Install the
session hook and call it from `hyprland.lua`:

```bash
mise run hypr:install-session-env
```

```lua
hl.on("hyprland.start", function()
  hl.exec_cmd("$HOME/.config/hypr/session-env.sh")
end)
hl.on("hyprland.shutdown", function()
  hl.exec_cmd("$HOME/.config/hypr/session-env.sh --clear")
end)
```

To run Hyprland with its own runtime directory and private D-Bus bus (useful
next to another compositor):

```bash
mise run hypr:session              # full DRM/VT session, from a text VT
mise run hypr:session --nested     # inside the current Wayland session
mise run session status hypr
mise run session exec hypr -- hyprctl monitors
```

## Commands

```bash
hyprctl ultrabolic                  # field parameters for the focused window
hyprctl ultrabolic 0x55a447559430   # ... or for a specific window address
hyprctl ultrabolic on               # enable scaling and drag highlighting
hyprctl ultrabolic off              # back to full size
hyprctl ultrabolic reload           # re-read the config and re-apply the layout
hyprctl ultrabolic config           # active values and the config file in use
hyprctl ultrabolic profile          # render-pass timings, ULTRABOLIC_PROFILE=1
```

Only floating windows are affected: a tiled window's geometry belongs to the
layout. `tiled_scope = "focus"` instead confines the tiled layout itself to the
centre band.

## Testing

```bash
mise run hypr:unit        # pure field/drag/clamp math, CTest
mise run test:live:hyprland
mise run test             # both
mise run hypr:bench       # compositor CPU benchmark, no optimization implied
```

The live suite runs in a private nested Hyprland on a private headless output:
solid background, 1280x720, a reusable Wayland test-pattern window, scripted
pointer input and pixel assertions. It covers scaling, no-reflow, grid and
region capture, pointer mapping, dead-area fallthrough, popup anchoring, drawn
corner resize, window capture at full resolution, config watching and unload.
See `common/README.md` and `ports/hyprland/tests/README.md`.

## How it works

Scaling is done at *render* time by a `Render::IWindowTransformer`, not by
resizing. Hyprland renders the window's whole pass — surface and decorations —
into an offscreen buffer, and the transformer draws that buffer back into the
field-scaled, centre-anchored box. When the source is minified, a mip chain is
generated so the downscale is box-filtered rather than sampled with sparse
bilinear taps.

Pointer input needs three pieces: the `wl_pointer.enter` coordinate
(`CSeatManager::setPointerFocus`), every motion event
(`CWLPointerResource::sendMotion`), and the window hit test
(`CViewHitTester::windowAt`). All three are mapped through the scale; a point
outside the drawn box does not hit the scaled window, so the dead area around it
falls through to whatever is behind. Subsurfaces are resolved to their root
surface and their local offset is accounted for.

Dragging keeps the grabbed *drawn* point under the pointer and clamps the
left/right **drawn field box** on sides that have a non-zero stash band
(vertical movement is free). The bound is the usable edge (monitor minus
foreign reserved area, with the plugin's own stash bands excluded). The
effective scale is the field scale capped so the drawn box fits: when a window
is wider than the remaining stash, its outer edge pins to the usable edge and
it shrinks inward instead of parking at 1:1. It animates the scale through
field branches that would otherwise jump (right-edge grabs crossing the
horizon). Resizing from a drawn corner or edge starts a normal Hyprland resize,
with the delta divided by the field scale so the drawn edge follows the
pointer. Touch and drag-and-drop coordinate hooks are installed; they still
need a device/DnD end-to-end check.

The grid is drawn once into a monitor-sized Cairo texture
(`RENDER_POST_WALLPAPER`) and emitted as one `CTexPassElement` per frame. While
a window is dragged, the lattice rows it covers are highlighted in amber; that
highlighting uses a second cached texture, rebuilt only when the row set
changes.

## Configuration

The plugin reads a TOML file shared by all ultrabolic implementations:

1. `~/.config/hypr/ultrabolic.toml` (WM-local override, replaces the shared file)
2. `$XDG_CONFIG_HOME/ultrabolic/config.toml` (default `~/.config/ultrabolic/config.toml`)

Precedence, highest first:

1. native Hyprland values explicitly set in the Hyprland config
   (`plugin.ultrabolic.*`, for example with `hl.config`)
2. `~/.config/hypr/ultrabolic.toml` (WM-local; replaces the shared file)
3. `$XDG_CONFIG_HOME/ultrabolic/config.toml` (shared)
4. built-in defaults

No config file is created automatically. Copy the example from
`config/config.toml` if you want a file; leave it absent to use defaults and
native values.

```toml
[field]
band_left   = 0.0        # fractions of the monitor width; 0 disables a band
band_center = 0.6666667  # focus band
band_right  = 0.3333333
edge_scale  = 0.1111111  # 1/9, allowed range 0.02..1

[grid]
mode                = "highlight" # none | grid | highlight
color               = "#ffffff"
alpha               = 0.105
thickness           = 2.25
highlight_color     = "#ffb454"
highlight_alpha     = 0.55
highlight_thickness = 2.6

[layout]
tiled_scope = "full"     # full | focus (confine tiled windows to the band)

# Switch-to-widget is opt-in (requirements §12). Rules are ordered and the
# first match wins; patterns are case-insensitive regular expressions.
# [widgets]
# enabled = true
# edge_threshold = 24     # logical px from the usable edge
# detach_fraction = 0.05  # fraction of the stash band: pull a widget this far to restore the window
# push_fraction = 0.01    # fraction of the monitor width: push a window this far past the clamp
# dwell_ms = 150          # hold the edge + minimum scale + push state this long
# Widgets render at 1:1, may grow on hover, and rise to the front while hovered.
#
# [[widgets.rules]]
# match_app_id    = "foot"
# match_title     = ""
# match_process   = ""
# widget          = "python3 /path/to/widgets/terminal/terminal_widget.py"
# width           = 320
# height          = 200
```

Reload without restarting Hyprland:

```bash
hyprctl ultrabolic reload
hyprctl ultrabolic config   # show active values and the config file in use
```

The active file is watched (mtime/size, checked at most every 500 ms from the
render loop). Edits apply without `hyprctl ultrabolic reload`; the command is
still useful to force a reload. A malformed file keeps the last good values.

## Known open interaction bugs

See `ports/hyprland/TODO.md` (“Hyprland open bugs”). Current open items are
real-app popup placement and the fullscreen popup-z-order caveat; the
first-pixel/release drag bug is fixed and documented in
`docs/development/debugging-interaction-bugs.md`.

The shared edge-case checklist is `docs/design/interaction-edge-cases.md`.

## Captures

Full-screen and region captures include what the user sees: the grid and the
field-scaled windows. Window/toplevel captures are pristine: the transform is
suppressed for the whole render, so the client comes back at its full buffer
resolution, with no grid and no scaling. A window capture is never the scaled
screen box.

- Popups and layer surfaces are not scaled. Top-level popups are translated to the
drawn parent anchor; nested popups inherit that translation. Layer surfaces are
not moved.
- Text resolution cannot exceed the client's 1x buffer; the transformer's source
  canvas is capped at the window's real pixel box.
- Touch and DnD coordinate hooks are installed but not yet verified end-to-end.
- The interactive footprint follows the drawn box for normal hits, but an active
  implicit grab spans the pointer until release.
