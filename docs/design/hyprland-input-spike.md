# Spike: can a Hyprland plugin drive an interactive scale field?

Read against `hyprwm/Hyprland` at `main`. The question is narrow: can a plugin
take a pointer event, remap its coordinates into a shrunken window, and let the
event continue — or can it only swallow it?

**Verdict: possible, but not through the input event API. It needs
`createFunctionHook`, which is official and documented, but unstable.**

## What the supported event API allows

Input events go through `Event::bus()` (`src/event/EventBus.hpp`):

```cpp
struct {
    Cancellable<Vector2D>               move;
    Cancellable<IPointer::SButtonEvent> button;
    Cancellable<IPointer::SAxisEvent>   axis;
} mouse;
```

`Cancellable<T>` is `CSignalT<T, SCallbackInfo&>`, and `Vector2D` is passed **by
value** (`src/helpers/signal/Signal.hpp` re-exports Hyprutils' signal). A
listener receives a copy, so it can set `info.cancelled` and stop the event, but
it cannot change the position the compositor goes on to use.

`CInputManager::mouseMoveUnified` (`src/managers/input/InputManager.cpp:249`)
reads as a confirmation:

```cpp
Vector2D const mouseCoords = overridePos.value_or(getMouseCoordsInternal());
auto const MOUSECOORDSFLOORED = mouseCoords.floor();
...
Event::bus()->m_events.input.mouse.move.emit(MOUSECOORDSFLOORED, info);
if (info.cancelled)
    return;
```

The rest of the function hit-tests `mouseCoords`, which is a separate `const`
local. Rewriting the emitted value would still not change `mouseCoords`.

So: cancel, or nothing. Not rewrite.

## What the pointer transformer allows

`Pointer::mgr()->addTransformer()` (`src/pointer/PointerManager.hpp:81`,
`PointerTransformer.hpp`) registers

```cpp
using transform = std::function<Vector2D(Vector2D)>;
```

and `CPointerManager::position()` runs the list over the hardware position
(`PointerManager.cpp:154`). The visible cursor is drawn from the hardware
position, not `position()`, so this really is "logical pointer position differs
from where the cursor is".

Two limits:

- It is **global**, not per-surface: the transform sees an absolute position and
  is applied to every event.
- It cannot express the thing we need. Hit-testing finds a window by its box, then
  sets surface-local coordinates as `mouseCoords - boxPos`. For a shrunken window
  you want the box small (so the window takes less layout space) but the
  surface-local coordinate divided by the scale. One global position cannot be
  both inside the small box and offset from it by `1/s`.

## The actual blocker

Not input. It is that **no Wayland box geometry can represent "small box,
full-size surface"**. Either:

- the box is small, and surface-local coordinates need `/s` — input plumbing, or
- the box is full size, and the window reserves its full footprint on screen
  while only painting a smaller rect in it — dead space that steals clicks.

Every compositor hits this; it is why the feature is compositor work everywhere.

## The escape hatch

`PluginAPI.hpp:199` exposes

```cpp
APICALL CFunctionHook* createFunctionHook(HANDLE handle, const void* source, const void* destination);
```

with a documented warning that internal methods may be renamed. That is a
trampoline into any internal function, and it is what makes the small-box
variant viable: hook `CSeatManager::setPointerFocus` / `sendPointerMotion`
(`src/managers/SeatManager.cpp:347,420`) and divide the surface-local coordinate
by the window's scale before the original runs. One choke point covers motion,
buttons, axis, and drag, because buttons read the stored focus position rather
than recomputing it.

Rendering is separate: there is no scale in
`Render::SWindowRenderPresentation` (`src/render/WindowRenderPresentation.hpp`),
so scaled drawing has to be done by the plugin, via the `render.stage` events
(`RENDER_PRE_WINDOW` / `RENDER_POST_WINDOW`, `src/render/Renderer.cpp:702,920`).

## Risks

- `createFunctionHook` targets are internal symbols. A refactor renames
  `setPointerFocus` and the plugin stops loading — detectable, but a real
  maintenance cost.
- `registerCallbackDynamic` — the older named-hook API — is marked
  `[[deprecated]]` in favour of the event bus, which is *less* capable for input.
  The ecosystem is moving away from the mechanism this design needs.
- Popups, subsurfaces, tooltips and drag icons are separate surfaces and each
  needs the same transform. This is the bulk of the work in every path.

## Comparison with KWin

| | KWin | Hyprland |
|---|---|---|
| stable input API can rewrite coords | no | no |
| supported hook mechanism | effects can only grab/consume | `createFunctionHook`, documented |
| back door | `InputRedirection::installInputEventFilter` (`KWIN_EXPORT`, undocumented for effects) | same mechanism, i.e. the front door |
| render a window scaled | `WindowPaintData::setScale`, `thumbnailaside` proves it | manual via `render.stage` |

Hyprland's path is the same hack, but it does not depend on an internal symbol
the API docs never mention.
