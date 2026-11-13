# music-gtk

GTK4 now-playing card for any MPRIS v2 player. It is the Rust frontend over
[`music-core`](../music-core/README.md): the backend reads D-Bus and returns
plain data, this crate draws the card and owns album-art downloads.

The card follows the terminal widget's architecture: a plain `GtkWindow`, GTK's
default GSK renderer, CSS generated from the size the compositor actually
allocated, light/dark palette detection, and a fixed footer with all controls
visible.
It does not talk to the compositor; the compositor places it in the slot.

## Run

```bash
# real player (Spotify, Firefox, VLC, mpv, Rhythmbox, ...)
cargo run --manifest-path widgets/rust/Cargo.toml -p music-gtk

# fake metadata and generated artwork, no session bus needed
cargo run --manifest-path widgets/rust/Cargo.toml -p music-gtk -- --demo

# choose a player: bus name, suffix, or identity
cargo run --manifest-path widgets/rust/Cargo.toml -p music-gtk -- --player spotify

# print the selected state as JSON and exit without GTK
cargo run --manifest-path widgets/rust/Cargo.toml -p music-gtk -- --demo --dump
```

`MUSIC_PLAYER` is used when `--player` is absent. `Escape` closes a standalone
card.

Example compositor rule:

```toml
[[widgets.rules]]
match_app_id = "^(spotify|com\\.spotify\\.client)$"
widget       = "/home/me/src/ultrabolic/widgets/rust/target/release/music-gtk --player spotify"
width        = 200
height       = 150
```

The default size is 200x150. The card refuses to shrink below 180x140; artist and
album stay as separate lines. A title that does not fit scrolls in a single-line
marquee instead of shrinking. The footer keeps a fixed size: hover does not
expand the card, so the controls never move.

The light theme is a tinted card surface with a near-white band, not the
terminal's saturated accent surface. The full provider colour is reserved for
the play button and progress fill.

## What the card shows

- a faint provider logo in the top-right corner
- cover art, title, artist and album
- elapsed time, duration and a seek bar; click or drag the bar to seek
- previous / play-pause / next buttons, enabled from the MPRIS capability flags
- a speaker button in the footer that opens a popover with a slider, a mute
  button and a percentage, for players with a usable volume (Amberol uses its
  PipeWire stream; see below)
- paused and stopped players desaturate the whole card surface to a muted sage
  and dim the artwork instead of showing a status label

Amberol accepts `Set Volume` but keeps reporting `Volume = 1.0`. Its audio is a
normal PipeWire stream, so the card reads and sets that stream's volume through
`pactl` instead of the MPRIS property. If the stream cannot be found the volume
control stays hidden.

An absent player is a normal card state, not an error dialog: the card says
"Nothing playing" (or "MPRIS unavailable" without a session bus) and leaves the
controls disabled. With `--player` the card only ever shows that provider; the
target PID narrows the choice when two instances publish the same provider. A
card without `--player` but with `ULTRABOLIC_WIDGET_PID` binds to that process
and shows the unavailable state when its player is not on the bus, rather than
following another player.

## Artwork

- `file://` URLs are read in place.
- `http://` and `https://` URLs are downloaded once with an 8 s timeout and an
  8 MiB limit, then cached under
  `$XDG_CACHE_HOME/ultrabolic/widgets` (default `~/.cache/ultrabolic/widgets`)
  using `music_core::artwork_cache_key`. Downloads run on a worker thread and
  never block the GTK loop.
- Missing, failed or unsupported art gets a generated gradient with a vinyl
  record whose label uses the provider accent. The gradient seed is the track id
  (or provider + title), so a track change is visible without any network
  access.
- The cover area is fixed by the current slot metrics, so a late texture does
  not resize the card.

## Updates

MPRIS polling runs on a worker thread, not the GTK thread. The worker asks for a
snapshot every 500 ms; the UI drains results every 100 ms. A transient read
failure keeps the last good player state for 3 seconds, so a busy or restarting
player does not flash "unavailable". Position is extrapolated locally between
snapshots while a track is playing, then clamped to the snapshot's duration.

A long title scrolls continuously and loops; it does not wrap.
Artist and album stay on separate lines at the 200x150 default.

## Lifetime and performance

When the compositor launches the card it passes the replaced client's PID in
`ULTRABOLIC_WIDGET_PID`. The card writes
`$XDG_RUNTIME_DIR/ultrabolic/music-widget-<target>.pid`, so only the newest card
for that target survives. It checks the target every 2 seconds and exits when
the target process is gone; the lock file is removed on exit.

Idle CPU for a pinned 200x150 release card is about **0.5%** in private
headless Umbriel, including a title that overflows. The marquee only scrolls
while the pointer is over the card; at 30 fps that costs about 3.5% because
every step commits a new frame. The runner uses a 500 ms MPRIS poll, a 100 ms
UI drain, a 250 ms artwork poll, a 2 s lifetime check and a 100 ms
presented-size check.

## Build and test

```bash
cargo build --release --manifest-path widgets/rust/Cargo.toml -p music-gtk
cargo test --manifest-path widgets/rust/Cargo.toml -p music-gtk
```

From the repository root: `mise run widgets:music-gtk` or
`mise run widgets:build:release`.

Stop every running music card and remove stale target locks before retesting:

```bash
mise run widgets:music-stop
```
