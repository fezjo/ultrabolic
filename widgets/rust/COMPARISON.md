# GTK terminal widget benchmarks

The terminal widget is the GTK4 frontend in `crates/terminal-gtk` over the shared
`widget-core`, `widget-design` and `widget-theme` crates. The Python terminal
card remains the reference implementation. The music card is separate
(`music-gtk` over `music-core`).

## Binary and memory

Release builds use thin LTO, one codegen unit, `panic = "abort"` and stripping.
The terminal binary is about **2.2 MB** and links GTK4/Cairo dynamically. The
card forces the Cairo GSK renderer unless the user set `GSK_RENDERER`; the card
is a handful of rounded rectangles and text, so a GPU context is startup cost.

| | GTK | Python |
| --- | ---: | ---: |
| RSS, placeholder | 45.0–45.3 MB | — |
| RSS, demo job card | 50.6–50.9 MB | 99.1–99.4 MB |

The GTK card is roughly **48 MB leaner** than the Python widget.

## Startup latency

Private headless Umbriel. Each sample is the wall time from the compositor's
`spawn` action to the compositor listing a window with app id
`org.ultrabolic.TerminalWidget` in the `windows` IPC reply. The benchmark polls
the IPC socket directly, so no CLI subprocess is in the sample. "Warm" means the
binary and linked libraries are in the page cache; "cold" means they were
evicted with `posix_fadvise(DONTNEED)` while the compositor stays warm. Medians
from 10 interleaved runs.

| Case | Before | After | Change |
| --- | ---: | ---: | ---: |
| Placeholder, warm | 134.2 ms | 89.3 ms | −44.9 ms (−33%) |
| Demo job card, warm | 166.8 ms | 118.5 ms | −48.3 ms (−29%) |
| Placeholder, cold | 225.2 ms | 174.4 ms | −50.8 ms |
| Demo job card, cold | 256.1 ms | 201.0 ms | −55.1 ms |

A quieter standalone batch (12 warm runs) puts the final widget at **79.9 ms**
placeholder and **100.3 ms** demo, under the 150 ms target.

The Python demo card is 313–326 ms, measured with a CLI-polling harness, so the
absolute difference is tens of milliseconds larger than the direct-poll numbers
above.

### Where the baseline went

| Change | Measured effect |
| --- | ---: |
| `GSK_RENDERER=cairo` (forced default) | 35–70 ms |
| Plain `GtkWindow` + `gtk::init` + `MainLoop` instead of `GtkApplication` | 7–10 ms |
| Estimate the fit from one unwrapped measurement, verified with a short search | 1–2 ms |
| Reuse the status measurement when the status keeps its base size | <1 ms |
| Seed the theme watcher with the detected theme (no second render) | <1 ms |
| Thin LTO / strip | neutral warm, ~1–2 ms cold |

The plain window keeps the app id with
`glib::set_prgname("org.ultrabolic.TerminalWidget")` before `gtk::init()`, so
compositor rules and the live harness still match. The harness reports the
window as focused.

### Floor

| Case | Median |
| --- | ---: |
| Minimal `wl_shm` test client (spawn + IPC registration) | 9.2 ms |
| Minimal C GTK4 window, Cairo renderer, no content | 77.8 ms |
| Final GTK placeholder | 89.3 ms |
| Final GTK demo job card | 118.5 ms |

About 9 ms is the compositor's spawn/IPC path and ~78 ms is GTK library load
plus the first window. The widget adds ~11 ms for the placeholder and ~41 ms for
the demo on top of the GTK floor.

### What did not help

- `GSK_RENDERER=ngl` was slower (216 ms demo).
- `GTK_A11Y=none`, `GTK_IM_MODULE=none` and `GTK_USE_PORTAL=0` (already set)
  were neutral.
- Deferring theme detection saved under 1 ms and risks a wrong-theme first
  frame.
- LTO and stripping did not change warm startup measurably; they are kept for
  the smaller binary and cold-start gain.

## Look and interaction

Verified in nested Umbriel:

- compact job card, light and dark
- hover-expanded job card, light and dark
- shell path stack for a real foot/fish terminal
- hover: 480×300 → 720×516 → restored 480×300; width is 1.5×, the header
  keeps its compact height, its text re-fits to the wider card, and the tray is
  sized to its content
- editor card: file name headline, directory above it, editor label in the
  band, editor mark and hover details
- detail values split head…tail over up to three lines; output three
  middle-ellipsized lines; names and timer suffix ellipsis
- edge pin: compact right edge 1280 / 1280
- no-branch job: STARTED left-aligned under COMMAND/PATH
- program mark: the Rust gear for `cargo`, the Python logo for `python3.12`,
  and a monogram for `helix`/`hx`
- program marks at 160–480 px, including the shell path stack shrinking to one
  line instead of ellipsizing

Hover is one transition: the surface animates to the expanded slot over 150 ms
while the details fade in over 140 ms; on leave the surface animates back while
the details fade out over 110 ms. Repeated or interrupted hover returns to the
same compact size, a 420 ms fallback ends a stuck collapse, and the card only
expands after real pointer movement, so the drag that creates it cannot trigger
a hover.

Screenshots are in `comparison/`; the comparison page is `comparison.html`.

## Current recommendation

GTK4 is the terminal widget: fastest measured startup, lowest RSS, native widget
behavior, one-per-terminal lifetime and ~0.05% idle CPU at 160×110. The Python
terminal card remains the reference implementation. The music card has its own
GTK4 frontend (`music-gtk`) over `music-core`.
