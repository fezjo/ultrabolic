# music-core

Provider-agnostic MPRIS now-playing backend for Ultrabolic. It is pure data plus
D-Bus: **no GTK, Cairo, Pango or any other UI dependency**.

The model is generic on purpose. Spotify is not special: Firefox, Chromium, VLC,
mpv, Rhythmbox and any other MPRIS v2 player produce the same shape. A future
GTK4 or Pango frontend renders the data; this crate never draws and never opens
a window.

## Layout

```
crates/music-core/
  Cargo.toml
  README.md
  src/lib.rs            public API, provider keys, time formatting, artwork key
  src/model.rs          ProviderInfo, Track, PlaybackStatus, Capabilities,
                        PlayerState, NowPlaying (all serde)
  src/mpris.rs          MprisSource: discovery, properties, metadata, controls
  src/selection.rs      override/playing/Spotify/bus-name selection policy
  src/bin/music-dump.rs CLI for inspection and one-shot actions
```

## Dependency choice

- **zbus 6** (`zbus = { version = "6", default-features = false, features =
  ["default-rt", "proxy"] }`). zbus 6 no longer ships a blocking API, so the
  crate uses **`pollster`** as a tiny bridge over the async API. zbus's
  default async-io runtime owns the socket thread, which makes `pollster`
  sufficient; no Tokio runtime is pulled in and frontends do not own a runtime.
- `serde` + `serde_json` for the `--dump` model. Nothing else. No image, HTTP or
  GUI crates.
- All D-Bus calls are bounded by an 800 ms method timeout on the connection, so
  a hung player cannot block a frontend tick indefinitely.

zbus 4 still had a blocking API, but it is old and would be a second D-Bus stack
in the workspace. Using the current zbus keeps discovery and controls on the
same maintained library.

## Model

```rust
ProviderInfo { bus_name, identity, desktop_entry, key }
Track { title, artists: Vec<String>, album, art_url, duration, id }
PlaybackStatus { Playing, Paused, Stopped, Unknown }
Capabilities { play, pause, next, previous, control, seek }
PlayerState { provider, status, track, position, capabilities }
NowPlaying::Available(PlayerState)
NowPlaying::Unavailable { reason, provider }
```

- MPRIS microseconds are converted to `f64` seconds in the public model.
- `position` is `None` when the player cannot report it, and is clamped to the
  track duration when one exists.
- `Track::artists_display()` joins artists for single-line labels.
- `PlayerState::progress()` returns a clamped `0.0..=1.0` fraction or `None`.
- `format_time(Option<f64>)` / `format_seconds(f64)` render `m:ss` or `h:mm:ss`
  and `--:--` for unknown values. Frontends should use these instead of
  reimplementing duration formatting.
- `artwork_cache_key(url)` is a deterministic 64-bit FNV-1a name for a cache
  entry. The frontend still owns downloading, validation and file extensions.
- `NowPlaying` serializes as `{"available": {...}}` or
  `{"unavailable": {"reason": "...", "provider": null}}`.

## Source API

```rust
use music_core::{MprisSource, MusicSource};

let mut source = MprisSource::new();
let snapshot = source.snapshot();          // never panics on missing players
let _ = source.previous();                 // Result<(), MusicError>
let _ = source.play_pause();
let _ = source.next();
```

Every call rediscovers players, so a player that exits, restarts or changes its
bus owner is handled by the next `snapshot()`. Controls return
`MusicError::UnsupportedAction` when the player's capability flags say the
action is not available, and a D-Bus error if the player disappears mid-call.
`snapshot()` maps all failures to `NowPlaying::Unavailable`, so frontends never
need an error dialog for "Spotify is not running" or "no session bus".

## Selection policy

1. `MprisSource::with_player_override(...)` / `set_player_override(...)`
   (CLI `--player`, environment `MUSIC_PLAYER`). Matches an exact bus name, a
   bus-name suffix (`spotify`), the normalized provider key, or the published
   identity. An override that matches nothing reports a clear reason instead of
   silently selecting another player.
2. A `Playing` player. If several are playing, Spotify wins only as a
   tie-breaker.
3. Spotify if it exists but is paused/stopped.
4. The first player sorted by bus name.

None of the rules require Spotify to exist.

## MPRIS mapping

- Bus names: `org.mpris.MediaPlayer2.*`, object path
  `/org/mpris/MediaPlayer2`.
- Reads `PlaybackStatus`, `Metadata`, `Position`, `CanControl`, `CanPlay`,
  `CanPause`, `CanGoNext`, `CanGoPrevious`, `CanSeek`; also reads `Identity` and
  `DesktopEntry` from the root interface when available.
- Metadata: `xesam:title`, `xesam:artist` (array or single string),
  `xesam:album`, `mpris:artUrl`, `mpris:length` (microseconds),
  `mpris:trackid`.
- Controls call `PlayPause`, `Next`, `Previous` on the Player interface after
  checking the relevant capability. `CanControl` is exposed but not used as a
  gate because players implement it inconsistently.

## CLI

```bash
cargo run --manifest-path widgets/rust/crates/music-core/Cargo.toml -- --dump
cargo run --manifest-path widgets/rust/crates/music-core/Cargo.toml -- --player spotify --dump
cargo run --manifest-path widgets/rust/crates/music-core/Cargo.toml -- --dump --action play-pause
cargo run --manifest-path widgets/rust/crates/music-core/Cargo.toml -- --dump --action next
```

`--dump` prints the JSON `NowPlaying` and exits 0 even when no player is
available (the snapshot itself is valid). `--action` runs before the snapshot;
an unsupported action or missing player prints an error to stderr and exits 1.
Bad usage exits 2. `MUSIC_PLAYER` is used when `--player` is absent.

Example (redacted):

```json
{
  "available": {
    "provider": {
      "bus_name": "org.mpris.MediaPlayer2.spotify",
      "identity": "Spotify",
      "desktop_entry": "spotify",
      "key": "spotify"
    },
    "status": "playing",
    "track": {
      "title": "Track title",
      "artists": ["Artist"],
      "album": "Album",
      "art_url": "https://i.scdn.co/image/...",
      "duration": 214.5,
      "id": "/com/spotify/track/..."
    },
    "position": 47.25,
    "capabilities": {
      "play": true, "pause": true, "next": true,
      "previous": true, "control": true, "seek": true
    }
  }
}
```

## Tests

Unit tests need no player and no session bus:

- metadata string/array extraction, whitespace trimming, bad duration handling;
- provider key normalization from bus names;
- selection policy (playing vs Spotify tie-break vs sorted fallback, overrides);
- duration/position formatting and clamping;
- `Unavailable` JSON shape and `PlayerState` round-trip.

```bash
cd widgets/rust/crates/music-core
cargo build
cargo test
cargo clippy --all-targets
cargo fmt -- --check
```

The crate has its own `[workspace]` table and its own `Cargo.lock` while it is
standalone, so the root workspace build is not affected. `target/` is ignored
locally.

## Integrating into the main workspace

After the terminal optimization work is merged:

1. Delete the `[workspace]` table from `crates/music-core/Cargo.toml` (a member
   must not be its own workspace root).
2. Add `"crates/music-core"` to the root `members` list.
3. Optionally move `serde`, `serde_json`, `pollster` and `zbus` into
   `[workspace.dependencies]` and use `serde.workspace = true` etc.
4. Delete the crate-local `Cargo.lock`; the root lockfile takes over.
5. Build the new frontend crate against `music-core`; do not add GTK to
   `music-core`.

## Limitations

- **Artwork**: only the URL is exposed. Downloading, caching and image format
  sniffing belong to the frontend; `artwork_cache_key` is just a stable naming
  helper.
- **Polling**: there is no `PropertiesChanged`/`NameOwnerChanged` subscription.
  A frontend polls `snapshot()` (the old Python widget used 1 Hz). This keeps the
  API synchronous and avoids a second event loop, at the cost of freshness and
  a few D-Bus calls per tick. Selection changes are picked up on the next call.
- **Position**: `GetAll` often omits it, so the backend falls back to an extra
  `Get` per snapshot. Some players only update position at coarse intervals.
- **Player quirks**: `playerctld` is treated like any other MPRIS player and can
  appear as the selected provider. Firefox/Chromium may leave a stale bus name
  briefly after the media tab closes; the next snapshot drops it when the name
  is gone. Missing or malformed metadata yields empty/`None` fields rather than
  an error.
- **Playback toggling**: capability flags are trusted because `CanControl` is
  unreliable; a player that advertises `CanPlay`/`CanPause` incorrectly can
  still reject the method call, which is returned as `MusicError::Dbus`.
- **zbus API**: zbus 6 merged the `zvariant` types into `zbus::wire`; compatibility
  aliases such as `zbus::zvariant::OwnedValue` are deprecated and not used here.
  This crate uses `OwnedVariant`/`Variant` directly.
