# Widgets

The Python programs below are the reference implementation. The distributable
terminal widget is ported to Rust in [`rust/`](rust/README.md), with a shared
data/design core and a GTK4 frontend. It paints a per-program mark (Nerd Font
logo, then a monogram) behind the running command. A provider-agnostic MPRIS backend (`music-core`) and its GTK4 frontend
(`music-gtk`) live alongside them; the Python Spotify card remains the reference
implementation. The Rust binaries are standalone Wayland clients and do not
import ultrabolic.

---

# Proof-of-concept Python widgets

Two standalone GTK4 programs that a compositor can place in a stash slot in
place of a matched window. They do not talk to the compositor: each one reads
its own data source and is launched, hidden, moved, or killed by the
compositor. This directory contains no compositor code.

```
terminal/terminal_widget.py   job-status card
terminal/job-wrapper.sh       shell wrapper that publishes job state
terminal/test_state.py        display-free parser tests
spotify/spotify_widget.py     MPRIS now-playing card
spotify/assets/               original PNG icons and placeholder art
```

Both cards use a 320x200 default size, dark CSS styling, ellipsized Pango
labels, no title bar, and `Gio.ApplicationFlags.NON_UNIQUE`, so a compositor can
run several instances (one per slot). After the first frame the minimum size
relaxes to 220x140 (job card) or 260x170 (Spotify), so a rule can shrink the
slot. `Escape` closes a card when it is run standalone.

## Packages

Arch Linux:

```bash
sudo pacman -S python-gobject gtk4 python-dbus python-cairo
```

- `python-gobject` supplies `gi` and the GTK4 bindings.
- `gtk4` supplies GTK, GDK, and the PNG loader used for album art.
- `python-dbus` supplies the MPRIS client.
- `python-cairo` is used only to generate the Spotify demo artwork. Without it,
  `--demo` falls back to the bundled placeholder and still runs.

`playerctl`, API keys, Spotify credentials, and extra Python packages are not
needed. The Spotify desktop client must expose MPRIS on the session bus; the
Linux client does this by default. The widget never plays audio itself.

## Terminal job widget

Run it against a state file:

```bash
python3 widgets/terminal/terminal_widget.py \
  --state "$XDG_RUNTIME_DIR/ultrabolic/jobs/build.json"
```

`ULTRABOLIC_JOB_STATE` is the fallback when `--state` is absent:

```bash
ULTRABOLIC_JOB_STATE="$XDG_RUNTIME_DIR/ultrabolic/jobs/build.json" \
  python3 widgets/terminal/terminal_widget.py
```

Without either, the card shows a neutral idle state. When the compositor
launches the widget, it passes the replaced client's PID in
`ULTRABOLIC_WIDGET_PID`; the widget then shows that terminal's real foreground
process (name, command, and elapsed time) without needing a wrapper. `--pid`
selects a PID explicitly.

```bash
# Show what is running in a terminal by its client PID
python3 widgets/terminal/terminal_widget.py --pid 12345
```

### Wrapper

`job-wrapper.sh <id-or-name> <command...>` writes the state file, runs the
command with the terminal and standard streams attached, and writes the final
state when the command exits.

```bash
# State goes to $XDG_RUNTIME_DIR/ultrabolic/jobs/build.json
widgets/terminal/job-wrapper.sh build cargo build --release

# Example: open a terminal whose work is wrapped
kitty -e widgets/terminal/job-wrapper.sh build cargo build --release

# Explicit output path (a file, or a directory ending in /)
ULTRABOLIC_JOB_STATE=/tmp/build-job.json \
  widgets/terminal/job-wrapper.sh build make -j8

# A long-lived shell
alacritty -e widgets/terminal/job-wrapper.sh shell-$RANDOM "$SHELL"
```

Run the wrapper from the repository root or use an absolute path. The script is
POSIX `sh`. It creates the runtime directory if needed, uses GNU
`date +%s.%N` when available (whole seconds otherwise), and replaces the state
file atomically (write `*.tmp.$$` then `mv`).

The wrapper runs the command as a child in the wrapper's process group and
waits, rather than `exec`-ing it, so it can publish the child PID and the final
state. POSIX would otherwise point an asynchronous command's stdin at
`/dev/null`; the wrapper restores the inherited stdin explicitly, so an
interactive command keeps the terminal. stdout, stderr, the terminal, and the
wrapper's exit status are preserved.

### State protocol

Schema:

```json
{
  "id": "build",
  "command": "cargo build --release",
  "pid": 12345,
  "state": "running",
  "started": 1794500000.125,
  "finished": null,
  "exit_code": null,
  "duration": null,
  "cwd": "/home/me/src/project"
}
```

| Field | Type | Meaning |
| --- | --- | --- |
| `id` | string | Job name supplied to the wrapper (the original spelling). |
| `command` | string | Command string as the wrapper saw it (`$*`; original quoting is not preserved). |
| `pid` | integer | PID of the command process, published once it is known. |
| `state` | string | `"running"` or `"exited"`. |
| `started` | number | Unix epoch seconds at wrapper start. |
| `finished` | number or null | Unix epoch seconds when the command exited. |
| `exit_code` | integer or null | Exit status. A signal is recorded as `128 + signal` (for example 143 for SIGTERM). |
| `duration` | number or null | `finished - started`, in seconds. Frozen by the widget after exit. |
| `cwd` | string | Wrapper working directory at start, so a finished job still shows its path. |

The file name is the job id with `/` replaced by `_`; the `id` field keeps the
original value. Readers must tolerate missing, partial, and malformed files; the
widget treats all three as an unknown/idle state and keeps polling.

### Checking without a job

```bash
# Temporary state file, live card
python3 widgets/terminal/terminal_widget.py --demo running
python3 widgets/terminal/terminal_widget.py --demo ok
python3 widgets/terminal/terminal_widget.py --demo fail

# Parsed state as JSON, no GUI
python3 widgets/terminal/terminal_widget.py --state /path/job.json --dump
```

`--dump` always exits 0 and reports `ok`, `error`, the normalized schema fields,
and a derived `display` object. Missing and malformed files produce
`"ok": false` and `"status": "unknown"`.

### Compositor rule example

The exact rule schema belongs to the compositor; an illustrative rule is:

```toml
[[widget_rules]]
match = { app_id = "kitty", title = "build" }
widget = "python3 /home/me/src/ultrabolic/widgets/terminal/terminal_widget.py --state /run/user/1000/ultrabolic/jobs/build.json"
width = 320
height = 200
restore = "drag-out"
```

The compositor hides the terminal window, launches the widget in the same slot,
and kills or dismisses the widget on restore. The terminal process is untouched,
so its scrollback is intact when it is shown again.

## Spotify widget

Requirements: a session D-Bus, and Spotify (or another MPRIS player) running.
The player is selected as `org.mpris.MediaPlayer2.spotify` if present, otherwise
the first name matching `org.mpris.MediaPlayer2.*` in sorted order.

```bash
python3 widgets/spotify/spotify_widget.py
python3 widgets/spotify/spotify_widget.py --demo          # fake metadata + generated art
python3 widgets/spotify/spotify_widget.py --dump          # current state as JSON, no GUI
```

The Rust GTK4 port is equivalent and works with any MPRIS player:

```bash
cargo run --manifest-path widgets/rust/Cargo.toml -p music-gtk
cargo run --manifest-path widgets/rust/Cargo.toml -p music-gtk -- --demo
cargo run --manifest-path widgets/rust/Cargo.toml -p music-gtk -- --dump
```

The card shows album art, title, artist, album, playing/paused state, position,
duration, and previous / play-pause / next buttons. The buttons call MPRIS
methods (`Previous`, `PlayPause`, `Next`) on the real player. Capability
properties disable buttons that the player does not support.

The Python card is the reference implementation. It follows
`PropertiesChanged` and polls at 1 Hz. The Rust `music-gtk` frontend is
provider-agnostic: it polls MPRIS on a worker thread every 500 ms, keeps the
last good state for 3 seconds during transient failures, and adds click/drag
seeking, a volume slider and a mute button. No API keys or Spotify Web API
calls are used. The only network requests are album-art downloads.

Album art:

- `file://` URLs are read directly.
- `http://` and `https://` URLs are downloaded once and cached under
  `$XDG_CACHE_HOME/ultrabolic/widgets` (default
  `~/.cache/ultrabolic/widgets`), keyed by the URL hash.
- Missing, unreadable, or unsupported art uses
  `spotify/assets/placeholder.png` in the Python card. The Rust card draws a
  generated cover instead. The art area is fixed by the slot metrics, so a late
  or failed download never resizes the slot.

When no MPRIS player is available, the Python card says "Spotify is not
running" and the Rust card says "Nothing playing"; if MPRIS itself is
unavailable it says "MPRIS unavailable". Both leave the controls disabled. No
modal dialogs or tracebacks are used for normal absence.

### Compositor rule example

```toml
[[widgets.rules]]
match_app_id = "^(spotify|com\\.spotify\\.client)$"
widget       = "/home/me/src/ultrabolic/widgets/rust/target/release/music-gtk --player spotify"
width        = 200
height       = 150
```

The Python card remains the reference implementation; the Rust `music-gtk` card
is the frontend used by the example rule.

## Known limits

- The widgets are ordinary Wayland clients. They cannot place themselves in a
  slot, raise themselves, or restore the original window; the compositor must do
  that. They map without requesting activation, so focus remains the
  compositor's decision.
- The Python Spotify card has no seeking or volume control. The Rust
  `music-gtk` card adds click/drag seeking and a volume popover.
- MPRIS position is polled once per second by the Python card and every 500 ms
  by `music-gtk`. Some players update `Position` irregularly while paused, so
  the displayed position can lag or jump.
- The terminal widget only knows what the wrapper publishes, or the foreground
  process it can see through the client PID. A terminal started without the
  wrapper shows the current foreground process, not job exit codes or history.
- If the wrapper is killed with `SIGKILL`, it cannot write the final state; the
  file can remain `"running"`. Normal signals are trapped and finalized.
- The wrapper publishes `"running"` immediately after spawning the child, so a
  very fast command can show a brief running state before the final write.
- The `command` field is a display string made from `$*`; shell quoting is lost.
- Album-art downloads are not retried until the track or art URL changes.
  `music-gtk` deletes an undecodable cache entry and retries it.
- Real Spotify was not available in the verification environment. The MPRIS
  client was exercised with a fake `org.mpris.MediaPlayer2.spotify` service, a
  real Firefox/Zen MPRIS player, and the generated demo. Player-specific
  quirks may still appear.
- The compositor side of the switch (hiding, placing, scaling, restoring,
  supervision) is not implemented here.

## Reference and license

`gustavogamarra95/spotify-widget` (MIT, copyright GustavoGamarra95) was reviewed
as a design reference. No code or assets from it were copied; this
implementation is a GTK4 + python-dbus rewrite, and the PNG icons/placeholder
in `spotify/assets/` were generated for this project. Its MIT licence is
compatible with reuse, but no reuse was necessary.

The widgets themselves are part of ultrabolic and are licensed under
GPL-3.0-or-later, like the rest of the repository; see the root `LICENSE`.
