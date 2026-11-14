# terminal-capture

Read recent output from a terminal session.

A pty has one output reader: the terminal emulator's master. Another process
cannot mirror that queue. Opening the slave (`/proc/<pid>/fd/1`) reads typed
input, not output, and opening the master requires privileges and steals output
from the emulator.

The relay runs the shell on an inner pty and logs the bytes the terminal would
have read. The terminal emulator sees a normal pty, so this is independent of
the terminal program.

## Layout

```
src/lib.rs             log discovery and libghostty-vt parsing
src/api.rs             kitty, WezTerm, and tmux text sources
src/shim.c             small C wrapper around libghostty-vt
src/bin/ultrabolic-pty.rs  pty relay
src/bin/terminal-capture.rs print the shell integration snippets
shell-integration/     optional bash and zsh OSC 133 hooks
build.rs               links libghostty-vt when it is installed
```

## Relay

```sh
cargo build --release --manifest-path terminal-capture/Cargo.toml --bin ultrabolic-pty
terminal-capture/target/release/ultrabolic-pty          # login shell
terminal-capture/target/release/ultrabolic-pty cargo build
```

With no arguments the relay runs the login shell from `$SHELL`. With arguments
it executes them directly; there is no shell parsing or quoting.

The relay writes the outer pty number to
`$XDG_RUNTIME_DIR/ultrabolic/pty/<pts>.log`, capped at 1 MiB. An empty or
non-absolute `XDG_RUNTIME_DIR` falls back to the system temp directory. It sets
the outer pty raw, forwards `SIGWINCH` and termination signals, and exits with
the child's status.

When the compositor passes `ULTRABOLIC_WIDGET_TITLE`, the capture selects the
relay log whose OSC 0/2 title matches. Without a match it uses the first relay.
This distinguishes windows when one terminal process hosts several. The
Hyprland and KDE widget rules set the variable; any other compositor must do
the same for multi-window selection.

Any terminal can use the relay as its command, for example:

```sh
foot terminal-capture/target/release/ultrabolic-pty
alacritty -e terminal-capture/target/release/ultrabolic-pty
kitty terminal-capture/target/release/ultrabolic-pty
xterm -e terminal-capture/target/release/ultrabolic-pty
```

Ghostty, Konsole, GNOME Terminal, and WezTerm set the same command in their
profile or config.

## Shell integration

The parser understands OSC 133. The relay path needs the shell to emit the
prompt, input, output, and command-end markers so it can scope command output
and report the exit status. Bash and zsh are opt-in:

```sh
# source only the file for your shell
source /path/to/terminal-capture/shell-integration/osc133.bash
source /path/to/terminal-capture/shell-integration/osc133.zsh
```

`terminal-capture --print-osc133 bash|zsh` prints the same file. Source it once
from the shell's interactive startup file, after the prompt/theme setup. Do not
source it in a shell that already emits OSC 133, such as one running kitty,
Ghostty, WezTerm, or VTE shell integration (GNOME Terminal, Tilix, Xfce
Terminal); the scripts do not try to detect or disable another integration.
The scripts never edit rc files. Bash 4.4 or newer is required. Fish 4.0 and
newer emit the output and exit markers themselves, so there is no fish script;
fish 4.3 and newer also emit the prompt-end marker used for the command text.

The shell integration scripts are MIT-licensed; the rest of the crate remains
GPL-3.0-or-later.

## Existing sessions

Terminals that already run without the relay are read through their own APIs:

- kitty remote control: `kitty @ ls` and
  `kitty @ get-text --extent=screen`. The address comes from `--listen-on`, from
  the kitty process's listening socket, or from `KITTY_LISTEN_ON` in its child
  processes. Remote control must be enabled.
- WezTerm: `wezterm cli list`, `list-clients`, and `get-text`. The widget does
  not need to inherit `WEZTERM_UNIX_SOCKET`; it reads it from WezTerm child
  processes when available and otherwise uses the CLI default socket.
- tmux: the client is found among the terminal PID's descendants, then
  `display-message -c <client-tty>` and
  `capture-pane -p -t <pane-id> -S -200` read the active pane. The pane PID,
  current command, current path, tty, width, and height come from tmux, so the
  card does not report the multiplexer as the foreground process. The socket
  comes from the client's `-S`/`-L` arguments or the default tmux socket.

Selection order is explicit `--log`/`ULTRABOLIC_WIDGET_LOG`, relay log,
terminal API, then no output. The API is never queried when a relay log is
selected. For kitty and WezTerm the compositor title
(`ULTRABOLIC_WIDGET_TITLE`) selects the window or pane first; otherwise the
focused/active one is used, then the first candidate. tmux follows the client
tty when a kitty or WezTerm window identifies it, then the client in the
terminal's process tree. Identical or missing titles and multiple windows
sharing one process can still select the wrong window, because the compositor
only supplies a title. API command results are cached for 500 ms per terminal
PID, title, and source.

Ghostty, foot, alacritty, xterm, Konsole, GNOME Terminal, and similar terminals
have no supported read API here; they remain relay-only. zellij and screen are
also not read by this crate.

## Library

`terminal_capture::log_path(explicit, pid)` returns the explicit log or the
relay log for a terminal PID. `terminal_capture::recent_output(explicit, pid)`
reads the last 256 KiB, replays it through libghostty-vt at the terminal's
current size, and returns the last three non-empty lines. `capture` also returns
the last command text, its exit code, whether it completed, the selected log,
the foreground PID, and API-provided process, command line, cwd, and tty fields.

When the shell emits OSC 133, the parser reads only the last command's output
and ignores the prompt and command echo. A command-end marker closes a command
only when the shell also emitted the output-start marker, so an empty prompt can
emit `D` without producing a false completed command. Without markers the
parser falls back to the last screen lines. API text uses the same parser:
plain text gets line-feed normalization, ANSI text is fed unchanged, and OSC 133
status is reported only when the API text actually contains the markers. The
`Terminal` type parses arbitrary VT bytes directly.

The widget core depends on this crate for terminal output; it contains no pty,
relay, or VT parsing code.

## Build

```sh
cargo test --manifest-path terminal-capture/Cargo.toml
```

The shell integration tests run interactive bash and zsh in a pty, check the
markers, and check that a bash shell under the relay reports the command and
exit status.

libghostty-vt is optional at build time. When `/usr/include/ghostty/vt.h` and
`/usr/lib/libghostty-vt.so` are present, the crate links them; otherwise it
builds and returns no output. On Arch, the `ghostty` package provides both.

See [TODO.md](TODO.md) for coverage and the remaining work.
