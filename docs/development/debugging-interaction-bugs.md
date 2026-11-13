# Debugging interaction bugs: reproduce first

This is a case study from the Hyprland port. It is written down because the same
failure mode will happen in KWin, Umbriel and any future port.

## The lesson

**A plausible fix without a reproduction is a guess.** Several “fixes” were made
for dragging bugs before the actual state was observed:

- rate-limiting the drag scale,
- ignoring the first few pixels of movement,
- repositioning on release,
- changing reservation handling on press,
- adding damage in several places.

Each of those masked one symptom and made the next one harder to see. The real
bug was a **sign error in one coordinate conversion**. It was found only after
logging the exact press and first-move state.

## The bug

On the first 1 px motion of a drag, the window jumped toward the screen centre,
regardless of the movement direction. Subsequent motions behaved normally.

The trace showed:

```
drag begin: box=(976,151,816,616) pos=(985,160) hotspot=(488.7,493.7) s=0.888
drag move 0: mouse=(1456.8,625.1) before=(984,159) pos=(985,160)
             a=-80.7 prev=0.888 target=0.886
```

`windowFieldBox()` returns the field box. Its top-left is already

```
box.pos = window position - top-left decoration extents
```

The drag code computed `offset = box.pos - position` and then did

```
window position = fieldTopLeft + offset
```

That adds the **negative extents** to a value that is already in field-box
coordinates, double-counting them. In this trace the window position was 9 px
inside the field box in each axis, so the first move wrote the window 18 px
away. In the right stash that direction is toward the screen centre. Once the
window had jumped there, the same constant error applied to every later motion,
so subsequent movement looked normal.

Correct conversion:

```cpp
// Add this to a field-box top-left to get the window position.
fieldOffset = windowPos - fieldBox.pos();

desiredPos = fieldTopLeft + fieldOffset;

// inverse, when clamping:
fieldTopLeft = clampedPos - fieldOffset;
```

## Why synthetic tests missed it

The tests checked the **final** drawn box after a drag and compared it to the
field scale at the final position. A constant position offset does not change
the size, so the test passed. They also used a limited number of large motions,
so a one-time constant jump vanished in the tolerance.

Tests must capture **during the gesture**, not only at the end:

- capture the first motion and the second motion separately;
- assert the first motion’s delta is proportional to the pointer delta;
- assert the drawn hotspot stays under the pointer at each step;
- compare the same drag with the field disabled.

Synthetic clients are still useful, but they do not replace a real toolkit for
menus, CSD geometry and positioner flips.

## Reproduction recipe

When an interaction bug is reported, do this before changing code:

1. **Make the gesture minimal and deterministic.** “Drag 1 px right”, not
   “move the window quickly”.
2. **Log the full state on both sides of the compositor call:**
   - pointer before/after,
   - window position before/after,
   - field box position/size,
   - stored hotspot,
   - previous scale and solved scale,
   - desired and clamped position,
   - which branch/root was selected.
3. **Print the invariants**, not just values. For a drag:
   - `fieldScale(centre) == solved scale`,
   - `drawnTopLeft + hotspot * scale == pointer`,
   - `windowPos == fieldTopLeft + fieldOffset`.
4. **Look for a constant offset** first. A one-frame jump that does not grow with
   further movement is usually a coordinate-space/sign error, not a solver or
   rate problem.
5. **Look for “only the first event is wrong”** next. That usually means the
   press-time state and the first-move state come from different geometry
   (Hyprland moving/floating the window, a stale override, or a different root).
6. **Remove the instrumentation once fixed**, and put the invariant into a
   regression test.

## Case study: the pointer is not the popup anchor

The `popup` live test opened a 120x80 menu at 25% of a scaled window and got
`x=971` where the drawn pointer was at `1012` — a constant 41 px offset. The
`popup-csd` test passed because it opened the menu at the window centre, where
the pointer and the popup's real anchor happen to coincide.

The plugin trace was enough to see the error:

```
popup: s=0.372 winpos=(850,200) field=(848,198,404,304)
       out=(97,150) real=(1012,350) centre=(1050,350) shift=(23.9,0)
```

`out` is the popup offset from the real (unscaled) parent surface, so the real
popup position is `850 + 97 = 947`, not `1012`. The correct shift is
`(947 - 1050) * (0.372 - 1) = 64.7`; the code used the captured mouse position
(`1012`) as the anchor and produced `23.9`, leaving the popup 41 px short.

The client's local anchor (`97`) came from the *mapped* pointer, so the real
popup is already at the unscaled position that should be transformed. The
anchor must be the popup's real position:

```
realAnchor = windowPos + floatingOffset - geometryOrigin + popupOffset
shift      = (realAnchor - fieldCentre) * (scale - 1)
```

Do not “fix” this by mapping the mouse anchor and applying the constraint offset
in drawn space; that keeps agreement at the centre and hides the error elsewhere.
The `popup`, `popup-nested` and `popup-csd` tests now cover the off-centre case.

## Coordinate invariants for this field

Let `E` be the field-box size, `s` the field scale, `B` the field-box top-left,
and `P` the window position (what the compositor writes).

- `B = P - decorationExtents` for top/left extents.
- `fieldOffset = P - B`.
- `drawnTopLeft = B + E * (1 - s) / 2`.
- `hotspot = (pointer - drawnTopLeft) / s`, in field-box coordinates.
- `a = E / 2 - hotspot` (signed offset of the grabbed point from the centre).
- Equilibrium: `centre = pointer + a * s`, and `s = fieldScale(centre)`.
- Final position: `P = pointer - hotspot * s - E * (1 - s) / 2 + fieldOffset`.

Write these as assertions in the port’s drag test, not as comments.

## Do not

- Do not add a rate limit to hide an incorrect first frame.
- Do not ignore the first N pixels to hide a wrong press state.
- Do not reposition on release to hide a bad move calculation.
- Do not change layout/reservation state on press to hide a tiled/floating
  classification bug.
- Do not accept “the test passes” if the test only measures the end state.
