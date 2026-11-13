# Rust terminal widget comparison

Scope: **terminal widget only**. The Rust tree now also contains `music-core`,
a provider-agnostic MPRIS backend, but it has no frontend yet; Spotify is still
rendered by the Python widget. There is no four-way Spotify comparison.

Both Rust frontends share:

- `widget-core` — `/proc`, job state, git, progress, CLI — 963 lines
- `widget-design` — colours, metrics, symbols, palettes — 327 lines
- `widget-theme` — light/dark detection and live switching — 116 lines
- shared total: **1,406 lines**

## Code size

| Frontend | Frontend lines | Shared + frontend |
| --- | ---: | ---: |
| `terminal-gtk` | 2,091 | 3,497 |
| `terminal-pango` | 1,458 | 2,864 |

Shipping one frontend is therefore about **2.9k–3.5k lines**, not 4.9k. Both
frontends together are ~5.0k. Pango is smaller because it owns one drawing
function; GTK4 is larger because it builds widget trees and generated CSS.

## Binary and memory

Release builds use thin LTO, one codegen unit, `panic = "abort"` and stripping.
The binaries are **2.15 MB** (GTK) and **2.11 MB** (Pango) and link
GTK4/Pango/Cairo dynamically.

Both frontends force the Cairo GSK renderer unless the user set
`GSK_RENDERER`. The card is a handful of rounded rectangles and one text block,
so a GPU context is pure startup cost; the software renderer also drops the
GL/llvmpipe allocations.

| | GTK4 | Pango | Python |
| --- | ---: | ---: | ---: |
| RSS, placeholder | 45.0–45.3 MB | 44.7–44.9 MB | — |
| RSS, demo job card | 50.6–50.9 MB | 50.9–51.1 MB | 99.1–99.4 MB |

Both Rust frontends are now roughly **48 MB leaner** than the Python widget.

## Startup latency

Private headless Umbriel. Each sample is the wall time from sending the
compositor's `spawn` action to the compositor listing a window with app id
`org.ultrabolic.TerminalWidget` in the `windows` IPC reply. The benchmark polls
the IPC socket directly, so no CLI subprocess is in the sample. "Warm" means
the widget binary and its linked libraries are in the page cache; "cold" means
the widget binary and its linked libraries were evicted with
`posix_fadvise(DONTNEED)` while the compositor itself stays warm. Medians from
10 interleaved runs of each variant in one session, so load drift affects both
sides equally.

| Case | Before | After | Change |
| --- | ---: | ---: | ---: |
| GTK placeholder, warm | 134.2 ms | 89.3 ms | −44.9 ms (−33%) |
| GTK demo job card, warm | 166.8 ms | 118.5 ms | −48.3 ms (−29%) |
| Pango placeholder, warm | 130.8 ms | 88.4 ms | −42.4 ms (−32%) |
| Pango demo job card, warm | 353.5 ms | 210.4 ms | −143.1 ms (−40%) |
| GTK placeholder, cold | 225.2 ms | 174.4 ms | −50.8 ms |
| GTK demo job card, cold | 256.1 ms | 201.0 ms | −55.1 ms |
| Pango placeholder, cold | 220.7 ms | 171.1 ms | −49.6 ms |
| Pango demo job card, cold | 444.4 ms | 295.5 ms | −148.9 ms |

A quieter standalone batch (12 warm runs, no interleaving) puts the final GTK
widget at **79.9 ms** placeholder (68.3–131.0) and **100.3 ms** demo
(90.4–104.5). The demo is now under the 150 ms target even on a loaded machine.

The Python demo card is unchanged at 313–326 ms, but that figure comes from the
earlier CLI-poll harness and is not directly comparable to the direct-IPC
numbers above; the polling difference is tens of milliseconds in the Rust
figures' favour.

### Where the 177–188 ms baseline went

The original measurements were `spawn` → window in IPC with a CLI poll between
samples, which added subprocess latency. The direct poll used above puts the
original GTK placeholder at ~134 ms warm and the demo at ~167 ms. The
optimizations that moved the needle:

| Change | Measured effect |
| --- | ---: |
| `GSK_RENDERER=cairo` (forced default) | 35–70 ms |
| Plain `GtkWindow` + `gtk::init` + `MainLoop` instead of `GtkApplication` | 7–10 ms |
| Pango: same plain window + Cairo renderer | ~44 ms |
| Pango: estimate the band scale, then 6 bisections instead of 12 (14 → 8 full-card builds) | ~140 ms |
| GTK: estimate the fit from one unwrapped measurement, verified with a short search | 1–2 ms |
| GTK: reuse the status measurement when the status keeps its base size | <1 ms |
| Seed the theme watcher with the detected theme (no second render) | <1 ms |
| Thin LTO / strip (3.6 MB → 2.15 MB) | neutral warm, ~1–2 ms cold |

The plain window keeps the app id: `glib::set_prgname("org.ultrabolic.TerminalWidget")`
before `gtk::init()`, so the compositor rules and the live harness still match
on the same id. The live harness reports the window as focused.

### Floor

The same harness, same poll, 10 runs:

| Case | Median |
| --- | ---: |
| Minimal `wl_shm` test client (spawn + IPC registration) | 9.2 ms |
| Minimal C GTK4 window, Cairo renderer, no content | 77.8 ms |
| Final GTK placeholder | 89.3 ms |
| Final GTK demo job card | 118.5 ms |

So ~9 ms is the compositor's spawn and IPC path, and ~78 ms is GTK library
load plus the first GTK window. The widget itself adds about 11 ms for the
placeholder and 41 ms for the full demo card on top of the GTK floor. There is
no useful way to go below the GTK floor without replacing GTK.

### What did not help

- `GSK_RENDERER=ngl` was slower (216 ms demo).
- `GTK_A11Y=none`, `GTK_IM_MODULE=none` and `GTK_USE_PORTAL=0` (already set)
  were neutral in this environment.
- Deferring theme detection past `present()` saved under 1 ms and risks a
  wrong-theme first frame, so it was not kept.
- LTO and stripping did not change warm startup measurably; they are kept for
  the 42% smaller binary and the small cold-start gain.
- Reducing the fit search alone saved little on GTK because the first Pango
  layout (font/fontconfig initialisation) dominates; the same change is large
  in Pango because its search rebuilt the whole card 14 times.

## Look and interaction

Both frontends are verified in nested Umbriel:

- compact job card, light and dark
- hover-expanded job card, light and dark
- shell path stack for a real foot/fish terminal
- GTK hover: 480×300 → 643×570 → restored 480×300
- Pango hover: 480×300 → 643×570 → restored 480×300
- edge pin: compact right edge 1280 / 1280
- no-branch job: STARTED is left-aligned under COMMAND/PATH
- branch job: BRANCH and STARTED share the last row
- program mark: the Rust gear for `cargo`, the Python logo for `python3.12`,
  and a monogram for `helix`/`hx`; both frontends place it identically
- editor card: file name headline, directory above it, editor label in the
  band, editor mark and hover details (`--demo editor`)
- shell card at 128–160 px: the big path shrinks slightly to keep one line
  (`/ultrabolic` at 160 px) instead of ellipsizing or wrapping out an orphan;
  two lines are still used when one line would be unreadable. The client
  minimum is 96×110 px, so a rule height below 110 presents at 110.
- widget-rule slot size is accepted at launch instead of being overridden by a
  480×300 size request: a 160×80 rule presents at 160×110 and stays there after
  hover.

The GTK card treats hover as one transition: the detail block fades in over
140 ms; on leave it fades out over 110 ms at the expanded size, then the surface
shrinks in one step. The resize timer does not rebuild CSS for intermediate
sizes, a 420 ms fallback ends a stuck collapse, and the card only expands after
real pointer movement so the drag that creates it cannot trigger a hover. The
render trace for a leave is

```
643x570 hovered=true  fade=1.0
643x570 hovered=true  fade=0.4   (details fading out)
643x570 hovered=false fade=0.0   (shrink request)
480x300 hovered=false fade=0.0   (one compact relayout)
```

so there is no frame with compact metrics on the expanded surface, or hover
metrics on the compact surface.

Side-by-side screenshots are in `comparison/` and the comparison page is
`comparison.html`.

## Current recommendation

- **GTK4** for the shipping terminal widget: fastest measured startup, lowest
  RSS, full native widget behavior.
- **Pango** remains the smaller renderer and is much faster than before, but
  its first frame still lays out several complete card text sets for the band
  fit, so the demo card is ~90 ms slower than GTK warm. It remains buildable
  and usable; do not remove it.
- Spotify remains Python until a separate Rust port is started.
