# Rust terminal widget

A GTK4 frontend over one data model:

```
crates/widget-core/     data only: /proc, job state, git, progress, CLI
crates/widget-design/   semantic colours, relative metrics, symbols, theme palettes
crates/widget-gtk/      shared GTK helpers: slot-authoritative clip, width clamp, text fit
crates/widget-theme/    GTK/Gsettings light/dark detection and live switching
crates/terminal-gtk/    GTK4 widget frontend
crates/music-core/      provider-agnostic MPRIS now-playing backend (no UI)
crates/music-gtk/       GTK4 now-playing frontend over music-core
```

There are no window sizes or font sizes in `widget-core`. The frontend derives
every size from the logical size the compositor actually allocates. The
terminal card reuses one component at compact and hover-expanded sizes; the
music card keeps a fixed size.

## Build and test

```bash
cargo build --release --manifest-path widgets/rust/Cargo.toml --bins
cargo test --manifest-path widgets/rust/Cargo.toml
cargo fmt --manifest-path widgets/rust/Cargo.toml --all
```

Or from the repository root:

```bash
mise run widgets:build:release
mise run widgets:test
mise run widgets:check
```

## Run

```bash
# show the data model without opening a window
cargo run --manifest-path widgets/rust/Cargo.toml -p terminal-gtk -- --demo running --dump

# compact job card (GTK4 is the current default)
cargo run --manifest-path widgets/rust/Cargo.toml -p terminal-gtk -- --demo running

# follow a terminal process (the compositor sets ULTRABOLIC_WIDGET_PID; this is the explicit form)
cargo run --manifest-path widgets/rust/Cargo.toml -p terminal-gtk -- --pid 12345

# follow a wrapped job state file
cargo run --manifest-path widgets/rust/Cargo.toml -p terminal-gtk -- \
  --state "$XDG_RUNTIME_DIR/ultrabolic/jobs/build.json"

# scan the last output lines for 83% or 120/163
cargo run --manifest-path widgets/rust/Cargo.toml -p terminal-gtk -- --log /tmp/job.log
```

`--pid` is optional when launched by the compositor: `ULTRABOLIC_WIDGET_PID` is
used as the default. `ULTRABOLIC_JOB_STATE` and `ULTRABOLIC_WIDGET_LOG` work the
same way. The binaries have no ultrabolic imports and run as normal Wayland
clients on other compositors.

Hover expands the card and reveals the command, path, branch + started, and the
recent output lines. The expansion is relative to the current card size, not a
fixed pixel size.

Example ultrabolic rule while testing the Rust binary:

```toml
[[widgets.rules]]
match_app_id = "^(com\\.mitchellh\\.ghostty|kitty|foot|alacritty|org\\.wezfurlong\\.wezterm|xterm)$"
widget       = "/home/fezjo/src/ultrabolic/widgets/rust/target/release/terminal-gtk"
width        = 480
height       = 300
```

The compositor still owns placement and the edge pin. When the card expands on
hover, the compositor should re-pin on the client's new size so the larger card
does not run off the stash edge; the widget itself only requests the size.

## Terminal output

The cards show recent terminal output when the terminal runs under
[the relay](../../terminal-capture/README.md), or when an existing kitty,
WezTerm, or tmux session exposes its text through its own API:

```sh
cargo build --release --manifest-path terminal-capture/Cargo.toml --bin ultrabolic-pty
terminal-capture/target/release/ultrabolic-pty          # interactive shell
terminal-capture/target/release/ultrabolic-pty cargo build
```

The relay is terminal-independent; set it as the command of foot, kitty,
alacritty, ghostty, WezTerm, Konsole, GNOME Terminal, or xterm. The card finds
the relay log from `ULTRABOLIC_WIDGET_PID` and the outer pty; the compositor's
`ULTRABOLIC_WIDGET_TITLE` selects the matching log when several windows share
the terminal PID. `--log` and `ULTRABOLIC_WIDGET_LOG` override that discovery.
The relay always wins when it is present.

Existing kitty, WezTerm, and tmux sessions are read without the relay. kitty
needs remote control enabled and a listening socket; WezTerm uses its CLI; tmux
uses the active pane of the client found in the terminal's process tree. The
compositor title selects the kitty or WezTerm window first, then the
focused/active window, then the first candidate. tmux follows the terminal's
pane tty or the tmux client. API results are cached for 500 ms. Missing or
identical titles can still select the wrong window when one terminal process
hosts several.

With OSC 133 shell integration the parser keeps only the last command's output;
without it, it shows the last screen lines. Parsing uses the system
`libghostty-vt`; when the headers and library are absent, the card builds and
omits output. Ghostty, foot, alacritty, xterm, Konsole, GNOME Terminal, and
similar terminals remain relay-only. See
[terminal-capture/TODO.md](../../terminal-capture/TODO.md) for the remaining
coverage.

## Theme

The card follows the desktop light/dark preference live:

- `GtkSettings` (`gtk-theme-name`, `gtk-application-prefer-dark-theme`)
- `org.gnome.desktop.interface color-scheme`
- a slow poll as a fallback for desktops that do not emit a change

For testing or standalone use, override it:

```bash
WIDGET_THEME=light cargo run --manifest-path widgets/rust/Cargo.toml -p terminal-gtk -- --demo running
WIDGET_THEME=dark  cargo run --manifest-path widgets/rust/Cargo.toml -p terminal-gtk -- --demo running
```

`WIDGET_THEME` is static for the process; without it, the card changes as the
system theme changes.

## Startup

The terminal card uses a plain `GtkWindow` with `gtk::init()` and a
`glib::MainLoop` instead of `GtkApplication`, and defaults to the Cairo GSK
renderer. The music card uses GTK's default renderer. The app id is kept by
setting the program name before GTK starts:

```rust
glib::set_prgname(Some("org.ultrabolic.TerminalWidget"));
```

This skips session-bus registration and the GL/Vulkan first-frame wait. Set
`GSK_RENDERER` explicitly to override the renderer. The GTK card also keeps its
hover type metrics until a collapse has reached the compact size, so unhover is
one relayout instead of two.

Measured warm startup in private headless Umbriel is now about **89 ms** for the
GTK placeholder and **119 ms** for the demo job card, with a compositor/GTK
floor near 78 ms. See `COMPARISON.md` for the full before/after table, cold
runs, and the methodology.

## Program marks

The job card paints a faint program mark behind the process name:

- known programs use their Nerd Font logo: Python, Rust/Cargo, Vim/Neovim,
  Node/npm/bun/deno, Go, Java/Maven/Gradle/Kotlin/Scala, Git/GitHub, Docker,
  Make/CMake, C/C++, Ruby, PHP, Lua, Nix, tmux, SSH, Bash/Zsh/Fish,
  Emacs/Nano/VS Code, Postgres/MySQL/Redis/SQLite, Elm/Elixir/Erlang/Haskell/
  Clojure/Dart/Flutter/Swift/Zig/Nim/OCaml/Perl/Julia/Crystal/TypeScript/Vue/
  Svelte/React, Godot and Blender
- any other program gets its initial as a monogram
- a job with no process name keeps the status mark (dot, check, cross)

`widget-design` owns the table (`program_glyph`), and `program_key` normalises
`python3.12`, `cargo-nextest` and `php8.2` to one key. Add a rule there to
cover another program. Marks use `NERD_FONT` (`FiraCode Nerd Font Mono`); the
frontends check the installed families once and fall back to monograms when no
Nerd Font is present, so a missing font never paints boxes. Helix has no Nerd
Font logo and uses its `H` monogram.

## Job cards

The running process name is the headline, with its working directory above it
(the same path stack as the shell and editor cards). The directory uses a middle
`head…tail` split over up to two lines and keeps its compact height budget when
the card expands; the headline takes the remaining header height. The job
wrapper publishes its working directory, so the path stays on the card after
the command exits.

## Editor cards

When the foreground process is a known editor, the card shows the file instead
of the running job:

- editors: Vim, Neovim, Helix, Emacs, Nano, VS Code/Codium, Micro
- the file name is the headline, with the file's directory above it (the same
  path-stack idea as the shell card); the directory uses a middle `head…tail`
  split over up to two lines, and the file name keeps the remaining header
  height; the band shows the editor name and the background logo is the editor
  mark
- names and the timer use suffix ellipsis; paths, branches, detail values and
  output use middle ellipsis so their start and end stay visible
- hover shows the command, full path, branch and started time (GTK)
- an editor with no file argument shows `untitled` and still uses the editor
  card (Vim/Neovim/Helix opened on an empty buffer)

The editor file is the first non-option argument of the process's command line,
with `file:line[:column]` and `code --goto` handled, and it is resolved against
the editor's working directory. Detection lives in `widget-core`
(`EditorKind`, `EditorView`, `editor_view`) and the rendering is shared with the
job card.

```bash
cargo run --manifest-path widgets/rust/Cargo.toml -p terminal-gtk -- --demo editor
```

## Card requirements

### Hover

- Only job and editor cards expand. Shell and placeholder cards are fixed.
- The header keeps its compact height. Hover grows the card to 1.5x the
  compact width, re-fits the headline at the wider width, and gives the extra
  height to the details band below it. The tray height is measured from the
  details it actually renders, so the header never grows into empty space.
- The status, dot and timer keep their compact type size. Editor bands have
  no timer row, so they size to the status line like the shell band. The headline is
  re-fitted at the presented width, so a wider hover shows more of a long file
  name and directory and re-splits its ellipsis; its height budget still comes
  from the compact header.
- The surface animates to the hover size over 150 ms; the details fade in over
  140 ms and out over 110 ms. On leave the headline switches to the compact
  layout first, then the surface animates back once, without rebuilding the CSS
  or re-splitting the text for intermediate sizes.
- Repeated or interrupted hover must return to the same compact size. The
  compact base is never adopted from an animation frame; `settling` lasts until
  the presented size matches the base.
- A newly created card does not expand from the drag that created it. Hover is
  armed 1.2 s after map, then requires real pointer motion; the compositor's
  pin/scale motions are ignored.
- The card stays invisible until the compositor has applied its rule slot, then
  fades in.

### Ellipsis

- Process names, editor file names and the timer use suffix ellipsis.
- Directories, paths, branch names, detail values and output use middle
  ellipsis so both the start and the end stay visible.
- A detail value is split into a head, an ellipsis and a tail: the head starts
  the value, the tail ends it, and the result may wrap to at most three lines.
  This is a true middle truncation across lines, not Pango's last-line ellipsis.
- Output is shown as up to three single lines, newest last, each
  middle-ellipsized. Rows with empty values are hidden.

### Resizing

- The compositor slot is authoritative. No size in `widget-core` is a pixel
  value; metrics come from the slot with
  `unit = min(width / 480, height / 300)` clamped to 0.35–4.
- The window reports a zero content minimum through the `Clip` container, with
  a 96×110 logical minimum. After a collapse the minimum is restored so a later
  slot change can shrink the card.
- Text is fitted against the presented width, so hover re-splits long paths and
  wrapping. Header heights and the status/timer sizes come from the compact
  size, so the header does not scale with the card.
- Relative sizes and thresholds are used throughout; fixed pixel floors are
  limited to a few logical readability minimums.

### Lifetime

- One card per terminal: `$XDG_RUNTIME_DIR/ultrabolic/terminal-widget-<pid>.pid`
  holds the active card. A newer card takes over and the older card exits
  within about 4 s.
- A card checks its target terminal every 4 s and exits when the terminal is
  gone.
- The lock file is removed on window destroy. The card also exits when the
  compositor closes its window.

### Performance

- Idle cost is about **0.05% CPU** for a pinned 160×110 job card (measured
  release build). Stale cards from older builds were the cause of high totals;
  the lifetime rules above keep the count at one per terminal.
- Idle timers are one 2 s poll: jobs compare and update every poll; shell,
  editor and placeholder views every 6 s. There is no separate size watcher;
  presented-size changes are checked on the poll. Fade and size animations stop
  when they finish.
- The elapsed clock updates with the poll (every 2 s), not once per second.
- The CSS is rebuilt only when its string changes; the window title is set only
  when it changes.
- Release builds use thin LTO, one codegen unit, `panic = "abort"` and
  stripping. The terminal card uses the Cairo GSK renderer unless the user sets
  `GSK_RENDERER`; the music card uses GTK's default renderer. Binary, RSS and
  startup numbers are in `COMPARISON.md`.

### Data sources

Live `/proc` cards have the command and working directory, but no progress or
output: a terminal's foreground process writes to its PTY, and the widget
cannot read the terminal's scrollback. Progress and output require `--state`
(the job wrapper) or `--log`; `--demo` shows both without a session bus.

## Music widget

`music-core` is a GTK-free MPRIS backend and `music-gtk` renders it. Both work
with any `org.mpris.MediaPlayer2.*` player, not just Spotify:

```bash
# GTK4 now-playing card
cargo run --manifest-path widgets/rust/Cargo.toml -p music-gtk

# fake metadata and generated artwork, no session bus needed
cargo run --manifest-path widgets/rust/Cargo.toml -p music-gtk -- --demo

# choose a player and dump the model without opening a window
cargo run --manifest-path widgets/rust/Cargo.toml -p music-gtk -- --player spotify --dump
cargo run --manifest-path widgets/rust/Cargo.toml -p music-core --bin music-dump -- --dump
```

The card shows a provider mark, cover art, title, artist, album, state, position,
duration and previous / play-pause / next controls. Click or drag the seek bar
to move the player; the speaker button opens the volume popover.
Paused and stopped players dim the whole card. Artwork is downloaded and cached
by the frontend; `music-core` exposes only the URL and a stable cache key.

See [`crates/music-gtk/README.md`](crates/music-gtk/README.md) for the rule
example, artwork behaviour and limitations.

## Status

The GTK4 terminal frontend is complete and is the terminal widget. It shares
its GTK helpers through `widget-gtk`. The music widget has a GTK4 frontend
(`music-gtk`).
