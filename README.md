# ultrabolic

A desktop layout where windows shrink as they leave a focus band in the middle
of the screen, stay live and interactive, and park in the side "stashes" at a
fraction of their size.

Right now this repository holds a validated specification of the effect, not an
implementation:

```
prototype/scale-field.html   interactive scale field (open it in a browser)
reference/                   source images from the talk and the KDE thread
docs/                        findings from integration spikes
```

## The field

`u` is how far a point sits outside the focus band, normalised so `u = 0` at the
horizon (the focus boundary) and `u = 1` at the screen edge.

```
s(u) = edgeScale ^ p(u)
p(u) = 4u² − 5u³ + 2u⁴        (horizon ease; p(0)=0, p(½)=½, p(1)=1,
                                 p′(0)=0, p′(1)=1)
```

At the shipped defaults a focus band of 2/3 and an edge scale of 1/9 gives:

| u | 0 | 0.25 | 0.5 | 0.75 | 1 |
|---|---|---|---|---|---|
| s | 1.000 | 0.674 | 0.333 | 0.183 | 0.111 |

The horizon ease is the part that matters: the shrink starts gently at the focus
boundary and is still falling at full exponential rate when it reaches the
bezel. Setting the ease to 0 gives the plain log-linear falloff `s = (1/9)^u`.

## The prototype

`prototype/scale-field.html` is a single file, no build. Open it directly or
serve the folder. It draws the field, the warped grid, iso-scale contours, a
ruler, and three draggable proxy windows that shrink as you drag them out — so
the hit-mapping can be checked before any compositor exists.

Keys: `H` panel, `W` wallpaper, `P` export PNG, `F` fullscreen, `R` reset.
URL hash sets a state, e.g. `#mode=left&focus=67&place=0.9,0.6&drag=1`.

Grid geometry is deliberately one-dimensional: verticals are straight and evenly
placed by `A(x) = ∫dx/sh(x)`, and rows bend toward the vertical centre. Square
cells and straight verticals cannot both survive a vertical falloff, so there
isn't one.

## Reference

`reference/README.md` records what the demo in the talk actually does and what
the KDE thread argued, including the one substantive objection: shrinking a
whole window blurs text and shrinks hit targets. That is a tuning problem, and
the horizon-eased curve is the response to it.
