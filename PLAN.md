# Plan for the next agent

Handoff for the ultrabolic Hyprland plugin. Read this before touching
`plugin/src/main.cpp`; several approaches have already been tried and rejected,
and the reasons matter more than the code.

## What this is

A desktop layout where windows shrink as they leave a focus band in the middle
of the screen, stay live and interactive, and park in side "stashes" at a
fraction of their size.

The scale field is settled and validated:

```
u       distance outside the focus band, 0 at the horizon, 1 at the screen edge
p(u)    4u² − 5u³ + 2u⁴        (p(0)=0, p(½)=½, p(1)=1, p′(0)=0, p′(1)=1)
s(u)    edgeScale ^ p(u)        edgeScale = 1/9 by default
```

Anchors: `s(0)=1`, `s(0.5)=1/3`, `s(1)=1/9`. The horizon ease is what makes the
shrink start gently at the focus boundary and still be falling at full
exponential rate at the bezel. `prototype/scale-field.html` is the reference
implementation of the whole interaction, including the drag highlighting.

## Repo layout

```
prototype/scale-field.html   reference behaviour, open in a browser
reference/                   talk frame + forum images, with notes
docs/hyprland-input-spike.md why a plugin can drive input at all
plugin/                      the Hyprland plugin
```

## Environment

Arch, Hyprland 0.57.2 (`extra/hyprland`, headers in `/usr/include/hyprland`),
`hyprpm` installed. The user's daily compositor is Umbriel, but Hyprland is
started as a **VT session** (`start-hyprland` from a TTY) — see dead ends.

The user's config is Lua (`~/.config/hypr/hyprland.lua`), which changes how
dispatchers work. See dead ends.

## Building and loading — read this or waste an hour

```bash
plugin/dev-run.sh          # build, load, print state
hyprctl ultrabolic         # field parameters for the focused window
hyprctl ultrabolic 0x…     # …for a specific window
hyprctl ultrabolic on|off  # enable/disable scaling (currently a no-op)
```

`dev-run.sh` copies each build to `/tmp/ultrabolic-<timestamp>.so` before
loading. **Do not load `build/ultrabolic.so` directly**: `dlclose` does not
unmap a C++ plugin with static TLS, so reloading the same path silently keeps
running the previous build. If something "doesn't take effect", check
`/proc/$(pgrep -x Hyprland)/maps | grep ultrabolic` for `(deleted)`.

Debug log: `/tmp/ultrabolic-debug.log` (append-only, cleared by `dev-run.sh`'s
caller if desired). It records init, hook installation, and every command.

## Current state of the plugin

Working:

- loads, registers a hyprctl command, draws the field overlay
- overlay: uniform white grid, 2px lines, square cells
- `RENDER_POST_WALLPAPER` stage

Not working / disabled:

- **scaling is disabled.** `hkRenderWindow` currently early-outs. See "dead ends:
  box swap".
- no drag highlighting
- the overlay is built from ~1800 `CRectPassElement`s per frame

`plugin/src/main.cpp` is ~250 lines. `dbg()` and the address-verified hook
installation are worth keeping.

## Work item 1 — overlay as a texture, not rects

The rect approach is at its limit: the pass API has no line primitive, so curved
rows are staircases of axis-aligned tiles, and ~1800 pass elements per frame is
not a real overlay.

Target:

1. On monitor size/scale change, create a Cairo image surface at monitor device
   resolution.
2. Draw the grid with real strokes: `cairo_set_line_width`, `cairo_line_to` per
   sample (16px steps are fine now that they are true lines), and a horizontal
   gradient for the field wash if desired.
3. Upload once:

   ```cpp
   SP<Render::ITexture> tex = /* renderer texture factory */;
   tex->allocate({w, h}, DRM_FORMAT_ARGB8888);
   tex->update(DRM_FORMAT_ARGB8888, data, stride, damageRegion);
   ```

   (`/usr/include/hyprland/src/render/Texture.hpp` — `ITexture::allocate` and
   `ITexture::update`. Confirm how to create the texture: look for the factory
   used by `Renderer`/`g_pHyprRenderer`; this was not verified.)
4. Each frame, emit one `CTexPassElement` with `.tex`, `.box` covering the
   monitor. Cache the texture; only rebuild on resize or config change.

Grid geometry to reproduce (from the prototype, already correct in
`drawField`):

- verticals at every logical `CELL = 100` crossing, i.e. `x` where
  `∫dx/s(x)` is a multiple of `CELL`; cached per width in `buildVLines()`
- rows at `y = H/2 + k·CELL·s(x)` for `k ∈ [-50, 50]` — the range must reach
  `H/2 / (CELL·s_min)` so the edge is covered
- cells are square by construction because both use `CELL·s(x)`
- uniform weight: 2px, white at ~0.06 alpha; no major/minor

## Work item 2 — drag highlighting

Port `drawRowHighlights` from the prototype:

- while a window is being dragged, compute `kc = round((cy − H/2) / (CELL·s))`
  and `span = round(h / (2·CELL))`, then highlight rows `kc ± span`
- needs a drag signal: `window.updateState` with `WINDOW_UPDATE_MOUSE`, or hook
  the move path. Not yet investigated.
- draw the highlighted rows brighter in the same texture pass, or as a second
  small texture regenerated on drag

## Work item 3 — scaling via IWindowTransformer

`renderWindow` sets `TRANSFORMEDWINDOW = pWindow->effects().hasActiveTransformers()`.
When true it collects the window's entire pass — surface *and* decorations —
into a `CRenderPass` and emits one `CTransformedWindowPassElement` whose
`.transformedBox` comes from the transformer's `transformedExtents(currentBox)`.

Implement `Render::IWindowTransformer` (`/usr/include/hyprland/src/render/transformer/Transformer.hpp`):

- `active()` — true when the window is floating and `s < 1`
- `transformedExtents(currentBox)` — the field-scaled, centre-anchored box
- `priority()` — follow the existing transformers
- likely a no-op `transform()`, but confirm: it returns a `SWindowTransformBuffer`
  and some transformers render to an offscreen buffer. If the default path
  requires it, look at `Render::CMotionBlurTransformer` as the smallest example.

Register via `pWindow->effects().transformers()` (`CWindowTransformerList` —
check whether it exposes an add method; `WindowEffectsController::transformers()`
returns `const UP<CWindowTransformerList>&`).

Then the pointer side is already written: `hkSetPointerFocus` divides
surface-local coordinates by `s` after subtracting the drawn offset. Once the
geometry is genuinely scaled by a transformer, revisit whether the offset term
is still correct — with a transformer the real geometry is untouched, so the
offset is the transform's, not ours.

## Dead ends — do not repeat

- **`hyprctl dispatch <plugin-dispatcher>` does not work.** With a Lua config,
  0.57 turns `dispatch X` into `hl.dispatch(X)`, which only accepts Lua
  dispatcher objects. Plugins must use `registerHyprCtlCommand` (done).
- **Nested Hyprland under Umbriel crashes.** Umbriel advertises
  `wl_compositor` v5; aquamarine binds v6 and the connection is killed with
  `CBackend::create() failed!`. Do not nest; use the VT session. (niri does not
  help: smithay's default `CompositorState::new` also offers v5.)
- **Swapping the window's size/position around `renderWindow` does not scale.**
  `CSurfacePassElement` draws the surface 1:1 and *clips* to the box; the
  decorations are separate passes and keep their real size. Result: full-size
  border, content clipped into the corner, stale pixels. This is why scaling is
  disabled.
- **Writing the window's geometry** (`sizeAnimation()->setValueAndWarp`) makes
  Hyprland send a configure: clients reflow instead of scaling. Text stays the
  same size and the window just shows less.
- **Mirroring row indices** in the highlight (`±k`) draws six curves for three
  rows; rows are signed and distinct.

## Verification recipe

There is no test suite. Verify by driving a live session:

```bash
export HYPRLAND_INSTANCE_SIGNATURE=$(for d in /run/user/1000/hypr/*/; do
  hyprctl --instance "$(basename $d)" version >/dev/null 2>&1 && basename "$d"; done | head -1)

hyprctl clients -j | jq -r '.[] | select(.floating) | "\(.address) \(.at) \(.size)"'
hyprctl ultrabolic <address>
hyprctl dispatch 'hl.dsp.window.move({x=1400, y=300})'   # Lua dispatch syntax
```

Compare the plugin's reported `field=` against the expected `9^-p(u)`. At
1920 wide with a 2/3 focus band, the horizon is x=1280 and the expected scales
at the edges of the stash are: 0.8 → 1395, 0.6 → 1468, 0.4 → 1558, 0.2 → 1733.

Sanity check after every load: `hyprctl version` must still answer. A crash
here means the user's session is gone.

## Style notes

The user is direct and has been burned by guesses. Verify against the headers in
`/usr/include/hyprland/src` rather than from memory; the plugin API changed
substantially in 0.57 (views, event bus, Lua config). When a hypothesis can be
checked with `hyprctl` output, check it before writing code.
