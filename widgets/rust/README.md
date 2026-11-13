# Rust terminal widget

Two frontends over one data model:

```
crates/widget-core/     data only: /proc, job state, git, progress, CLI
crates/widget-design/   semantic colours, relative metrics, symbols, theme palettes
crates/widget-theme/    GTK/Gsettings light/dark detection and live switching
crates/terminal-gtk/    GTK4 widget frontend
crates/terminal-pango/  Cairo + Pango custom-drawn frontend
crates/music-core/      provider-agnostic MPRIS now-playing backend (no UI)
```

There are no window sizes or font sizes in `widget-core`. The frontends derive
every size from the logical size the compositor actually allocates; the compact
and hover-expanded cards are the same component at different sizes.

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
cargo run --manifest-path widgets/rust/Cargo.toml -p terminal-pango -- --demo running --dump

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

The same options work with `-p terminal-pango`. GTK4 is the current default;
Pango remains available as the alternative renderer.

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

## Theme

The frontends follow the desktop light/dark preference live:

- `GtkSettings` (`gtk-theme-name`, `gtk-application-prefer-dark-theme`)
- `org.gnome.desktop.interface color-scheme`
- a slow poll as a fallback for desktops that do not emit a change

For testing or standalone use, override it:

```bash
WIDGET_THEME=light cargo run --manifest-path widgets/rust/Cargo.toml -p terminal-pango -- --demo running
WIDGET_THEME=dark  cargo run --manifest-path widgets/rust/Cargo.toml -p terminal-pango -- --demo running
```

`WIDGET_THEME` is static for the process; without it, the card changes as the
system theme changes.

## Startup

Both frontends use a plain `GtkWindow` with `gtk::init()` and a `glib::MainLoop`
instead of `GtkApplication`, and default to the Cairo GSK renderer. The app id
is kept by setting the program name before GTK starts:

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
  path-stack idea as the shell card); the band shows the editor name and the
  background logo is the editor mark
- hover shows the command, full path, branch and started time (GTK)
- an editor with no file argument keeps the normal job card

The editor file is the first non-option argument of the process's command line,
with `file:line[:column]` and `code --goto` handled, and it is resolved against
the editor's working directory. Detection lives in `widget-core`
(`EditorKind`, `EditorView`, `editor_view`) and the rendering is shared with the
job card.

```bash
cargo run --manifest-path widgets/rust/Cargo.toml -p terminal-gtk -- --demo editor
```

## Hover transition

GTK animates the surface between compact and expanded over 150 ms and fades the
detail block in over 140 ms on hover, out over 110 ms on leave. A pointer that
merely lands on a newly created card does not expand it; the card requires
actual movement after a short grace period, and it stays invisible until the
compositor has applied the slot size.

## Music backend

`music-core` is a GTK-free MPRIS backend. It works with any
`org.mpris.MediaPlayer2.*` player, not just Spotify:

```bash
cargo run --manifest-path widgets/rust/Cargo.toml -p music-core --bin music-dump -- --dump
cargo run --manifest-path widgets/rust/Cargo.toml -p music-core --bin music-dump -- --player spotify --dump
cargo run --manifest-path widgets/rust/Cargo.toml -p music-core --bin music-dump -- --dump --action play-pause
```

It exposes `NowPlaying` / `PlayerState` and a `MusicSource` trait; the frontend
owns artwork download and rendering. There is no Rust music frontend yet, so
Spotify is still the Python widget.

## Status

Both frontends are complete. **GTK4 is the current default** because it starts
faster and uses less memory for the full job card. Pango remains in the tree as
the smaller custom-drawing alternative; do not delete it.
