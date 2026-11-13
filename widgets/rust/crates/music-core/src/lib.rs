//! Provider-agnostic music backend for the Ultrabolic now-playing widget.
//!
//! This crate contains **no UI code**: no GTK, no Cairo, no Pango. It reads MPRIS
//! over D-Bus and returns plain Rust data that a GTK4 frontend
//! can render. The public API is synchronous; every D-Bus call is bounded by a
//! short timeout so a frontend can call [`MusicSource::snapshot`] from its own
//! tick without owning an async runtime.
//!
//! ```no_run
//! use music_core::{MprisSource, MusicSource};
//!
//! let mut source = MprisSource::new();
//! match source.snapshot() {
//!     music_core::NowPlaying::Available(state) => {
//!         println!("{} — {}", state.track.title, state.track.artists_display());
//!     }
//!     music_core::NowPlaying::Unavailable { reason, .. } => println!("{reason}"),
//! }
//! ```

pub mod model;
pub mod mpris;
pub mod selection;
pub mod stream_volume;

pub use model::{Capabilities, NowPlaying, PlaybackStatus, PlayerState, ProviderInfo, Track};
pub use mpris::MprisSource;
pub use selection::{select_provider, Candidate, SelectionError};

use std::fmt;

/// Well-known prefix for MPRIS player bus names.
pub const MPRIS_PREFIX: &str = "org.mpris.MediaPlayer2.";
/// Every MPRIS player exposes its interfaces at this object path.
pub const MPRIS_PATH: &str = "/org/mpris/MediaPlayer2";

/// A backend operation failure.
///
/// Snapshot failures are not errors: [`MusicSource::snapshot`] turns them into
/// [`NowPlaying::Unavailable`] so a frontend never needs an error dialog.
#[derive(Debug, Clone, PartialEq, Eq)]
pub enum MusicError {
    /// No usable player or no reachable session bus. The string is suitable for
    /// display and logging.
    Unavailable(String),
    /// The selected player advertises that it cannot perform this action.
    UnsupportedAction { action: &'static str },
    /// A D-Bus transport or protocol failure.
    Dbus(String),
}

impl fmt::Display for MusicError {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Self::Unavailable(reason) => f.write_str(reason),
            Self::UnsupportedAction { action } => {
                write!(f, "player does not support {action}")
            }
            Self::Dbus(message) => write!(f, "D-Bus error: {message}"),
        }
    }
}

impl std::error::Error for MusicError {}

/// A synchronous source of now-playing data.
///
/// Implementations may cache a bus connection internally. Player discovery and
/// selection happen on every call, so a player that exits or changes owner is
/// picked up by the next snapshot without any signal subscription.
pub trait MusicSource: Send {
    /// Read the current state and select a provider if one is available.
    fn snapshot(&mut self) -> NowPlaying;
    /// Ask the selected player to go to the previous track.
    fn previous(&mut self) -> Result<(), MusicError>;
    /// Toggle play/pause on the selected player.
    fn play_pause(&mut self) -> Result<(), MusicError>;
    /// Ask the selected player to go to the next track.
    fn next(&mut self) -> Result<(), MusicError>;
    /// Seek the selected player to `position` seconds.
    fn seek(&mut self, position: f64) -> Result<(), MusicError>;
    /// Set the selected player's volume in `0.0..=1.0`.
    fn set_volume(&mut self, volume: f64) -> Result<(), MusicError>;
}

/// Normalize a provider key from an MPRIS bus name.
///
/// The MPRIS prefix is stripped, the first name segment is lowercased, and only
/// ASCII alphanumerics plus `_` and `-` are kept. Instance suffixes are dropped,
/// so `org.mpris.MediaPlayer2.firefox.instance42` becomes `firefox`. Names that
/// do not yield any usable characters become `unknown`.
pub fn provider_key(bus_name: &str) -> String {
    let trimmed = bus_name.trim();
    let suffix = trimmed
        .get(..MPRIS_PREFIX.len())
        .filter(|prefix| prefix.eq_ignore_ascii_case(MPRIS_PREFIX))
        .map(|_| &trimmed[MPRIS_PREFIX.len()..])
        .unwrap_or(trimmed);

    let first_segment = suffix.split(['.', ':']).next().unwrap_or_default();
    normalize_key(first_segment)
}

/// Provider key that uses the published identity when the bus name starts with
/// a reverse-DNS namespace (`io.bassi.Amberol`) instead of a player name.
pub fn provider_key_for(bus_name: &str, identity: &str) -> String {
    let key = provider_key(bus_name);
    if key.len() > 2 && !matches!(key.as_str(), "com" | "org" | "net" | "io" | "app" | "dev") {
        return key;
    }
    let identity_key = normalize_key(identity);
    if identity_key.is_empty() {
        key
    } else {
        identity_key
    }
}

fn normalize_key(value: &str) -> String {
    let mut key = String::new();
    for character in value.chars() {
        if character.is_ascii_alphanumeric() {
            key.push(character.to_ascii_lowercase());
        } else if matches!(character, '_' | '-') && !key.is_empty() {
            key.push(character);
        }
    }
    while key.ends_with(['_', '-']) {
        key.pop();
    }
    if key.is_empty() {
        "unknown".to_string()
    } else {
        key
    }
}

/// Deterministic cache key for an artwork URL.
///
/// Frontends own artwork downloads; this helper only names the cache entry. It
/// uses 64-bit FNV-1a over the URL bytes, which is stable across processes and
/// Rust versions, unlike [`std::collections::hash_map::DefaultHasher`]. It is
/// not a cryptographic hash and not collision-proof: frontends should treat a
/// cache hit as a hint and may still verify the image. The returned value has no
/// file extension because the URL extension is not authoritative for the data.
pub fn artwork_cache_key(url: &str) -> String {
    let mut hash: u64 = 0xcbf2_9ce4_8422_2325;
    for byte in url.as_bytes() {
        hash ^= u64::from(*byte);
        hash = hash.wrapping_mul(0x0000_0100_0000_01b3);
    }
    format!("art-{hash:016x}")
}

/// Format seconds for a time label.
///
/// Returns `--:--` for missing or non-finite values, `m:ss` below an hour and
/// `h:mm:ss` from an hour upward. Negative finite values render as `0:00`.
pub fn format_time(seconds: Option<f64>) -> String {
    seconds
        .map(format_seconds)
        .unwrap_or_else(|| "--:--".into())
}

/// Format a single duration in seconds; see [`format_time`].
pub fn format_seconds(seconds: f64) -> String {
    if !seconds.is_finite() {
        return "--:--".into();
    }
    let total = seconds.max(0.0).trunc() as u64;
    let hours = total / 3600;
    let minutes = (total % 3600) / 60;
    let secs = total % 60;
    if hours > 0 {
        format!("{hours}:{minutes:02}:{secs:02}")
    } else {
        format!("{minutes}:{secs:02}")
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn provider_keys_are_normalized_from_bus_names() {
        assert_eq!(provider_key("org.mpris.MediaPlayer2.spotify"), "spotify");
        assert_eq!(provider_key("org.mpris.MediaPlayer2.vlc"), "vlc");
        assert_eq!(provider_key("org.mpris.MediaPlayer2.mpv"), "mpv");
        assert_eq!(
            provider_key("org.mpris.MediaPlayer2.firefox.instance_1_42"),
            "firefox"
        );
        assert_eq!(
            provider_key("org.mpris.MediaPlayer2.chromium.instance1234"),
            "chromium"
        );
        assert_eq!(provider_key("org.mpris.MediaPlayer2.VLC"), "vlc");
        assert_eq!(
            provider_key("  org.mpris.MediaPlayer2.rhythmbox  "),
            "rhythmbox"
        );
        assert_eq!(provider_key("org.mpris.MediaPlayer2."), "unknown");
        assert_eq!(provider_key(""), "unknown");
        assert_eq!(
            provider_key("org.mpris.MediaPlayer2.weird name!"),
            "weirdname"
        );
    }

    #[test]
    fn provider_keys_use_identity_for_reverse_dns_names() {
        assert_eq!(
            provider_key_for("org.mpris.MediaPlayer2.io.bassi.Amberol", "Amberol"),
            "amberol"
        );
        assert_eq!(
            provider_key_for("org.mpris.MediaPlayer2.spotify", "Spotify"),
            "spotify"
        );
    }

    #[test]
    fn durations_are_human_readable() {
        assert_eq!(format_time(None), "--:--");
        assert_eq!(format_time(Some(f64::NAN)), "--:--");
        assert_eq!(format_time(Some(f64::INFINITY)), "--:--");
        assert_eq!(format_time(Some(-5.0)), "0:00");
        assert_eq!(format_time(Some(0.0)), "0:00");
        assert_eq!(format_time(Some(59.9)), "0:59");
        assert_eq!(format_time(Some(60.0)), "1:00");
        assert_eq!(format_time(Some(214.0)), "3:34");
        assert_eq!(format_time(Some(3599.0)), "59:59");
        assert_eq!(format_time(Some(3600.0)), "1:00:00");
        assert_eq!(format_time(Some(3661.9)), "1:01:01");
        assert_eq!(format_time(Some(86_399.0)), "23:59:59");
        assert_eq!(format_time(Some(360_000.0)), "100:00:00");
    }

    #[test]
    fn artwork_cache_keys_are_deterministic() {
        let first = artwork_cache_key("https://example.com/art.png");
        let second = artwork_cache_key("https://example.com/art.png");
        let other = artwork_cache_key("https://example.com/other.png");

        assert_eq!(first, second);
        assert_ne!(first, other);
        assert!(first.starts_with("art-"));
        assert_eq!(first.len(), "art-".len() + 16);
        // Pin the hash so a future refactor cannot silently invalidate caches.
        assert_eq!(artwork_cache_key(""), "art-cbf29ce484222325");
    }
}
