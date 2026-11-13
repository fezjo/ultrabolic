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
