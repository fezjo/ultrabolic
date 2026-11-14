# Terminal capture TODO

Current state: Rust relay with a 1 MiB ring log, relay-log discovery by
terminal PID and compositor window title, libghostty-vt parsing, OSC 133
output/status, opt-in bash/zsh markers for the relay path, regex progress, and
API fallbacks for kitty, WezTerm, and tmux when no relay is present.

## Relay

- [x] Replace `script` with a Rust relay. It caps the log at 1 MiB, forwards
      `SIGWINCH` and termination signals, propagates the child's exit status,
      and writes no `Script started`/`Script done` lines.
- [x] Keep the relay usable as the terminal command; the per-terminal launch
      examples are in the README.
- [ ] Remove the old `script` relay detection from `relay_candidates`,
      `is_relay`, and `unwrap_relay` once no session relies on it.

## Window identity

- [x] Pass the compositor window title (`ULTRABOLIC_WIDGET_TITLE`) and select
      the relay log whose OSC 0/2 title matches. The selected relay also
      supplies the foreground process, so one terminal process with several
      windows is no longer a first-match guess.
- [ ] Titles can be absent, identical, or truncated; add a stronger window
      identifier or terminal-specific mapping. The API paths still fall back
      to the focused/active window, then the first candidate.
- [ ] A tmux client inside the relay is still reported as the foreground
      process. The API tmux path uses the pane PID, command, cwd, and tty, but
      the relay path still sees the multiplexer.
- [x] Terminal-specific fallbacks: kitty `@ ls`, WezTerm `cli list-clients`,
      tmux clients.
- [x] Cache API results for 500 ms per terminal PID, title, and source.

## Existing sessions

- [x] tmux `capture-pane -p -t <pane> -S -200`, plus pane PID, command, cwd,
      tty, and size.
- [x] kitty `get-text --extent=screen`, with socket discovery and window
      selection.
- [x] WezTerm `cli get-text`; plain text keeps line feeds normalized.
- [ ] zellij `action dump-screen` and screen `hardcopy`, if they can be mapped
      to the compositor window cleanly.
- [ ] Ghostty `write_scrollback_file` (needs key injection or a protocol).
- [ ] VTE/AT-SPI text for GNOME Terminal, Tilix, Xfce Terminal, and similar.

## Shell integration

- [x] Consume OSC 133 A/B/C/D: keep only command output and read the exit code.
- [x] A command-end marker closes a command only after an output-start marker,
      so an empty prompt does not produce a false completed command.
- [x] Emit OSC 133 for the relay path. Opt-in bash and zsh hooks live in
      `shell-integration/`; fish 4.0+ emits the output/exit markers, and 4.3+
      also emits the prompt-end marker. The scripts do not edit rc files and do
      not detect or disable another integration.
- [ ] Expose the captured last command and exit status on the shell card after
      it exits; the parser already returns them.
- [ ] Show the last command's output on the shell card; it is only on the job
      card while the command runs.
- [ ] Use OSC 9;4 progress when a program reports it.

## Progress

- [ ] Program-aware progress for cargo, tqdm, wget, dd, pacman, ninja, uv,
      cmake, docker, and scp.
- [ ] Docker: one overall pull state, not the last layer.
- [ ] uv: spinner/phase text rather than a percentage.

## Output

- [ ] Render or preserve ANSI colors instead of plain text only.
- [ ] Handle full-screen/alternate-screen programs without showing UI fragments.
- [x] Bound the relay log at 1 MiB; the parser reads the last 256 KiB.

## Verification

- [x] Relay integration test for exit status and the log cap.
- [x] Parser and window/pane-selection unit tests for kitty, WezTerm, and tmux.
- [x] Regression test that a relay log prevents an API fallback.
- [ ] Matrix test: ghostty, kitty, foot, alacritty, WezTerm, Konsole, GNOME
      Terminal, xterm.
- [x] Shells: bash and zsh emit OSC 133; fish 4.0+ emits it natively.
- [x] Relay capture reports the last command and exit status with bash.
- [ ] Programs: cargo, python tqdm, wget, dd, pacman, ninja, uv, cmake, docker,
      scp.
- [ ] Single-window, multi-window, tab, and server-mode terminals.
- [ ] Resize, suspend/resume, `sudo`, and exit-status cases.
