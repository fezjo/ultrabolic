//! Provider-agnostic data model for a now-playing widget.
//!
//! The model deliberately contains no player-specific fields. Everything a
//! frontend needs to draw a card comes from [`PlayerState`]; a frontend must not
//! have to know whether the data came from Spotify, Firefox, VLC or mpv.

use serde::{Deserialize, Serialize};

/// Identity of the MPRIS provider that produced a snapshot.
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct ProviderInfo {
    /// Well-known MPRIS bus name, for example `org.mpris.MediaPlayer2.spotify`.
    pub bus_name: String,
    /// Human-readable name published by the player. Falls back to [`key`](Self::key).
    pub identity: String,
    /// Desktop entry advertised by the player, when it publishes one.
    pub desktop_entry: Option<String>,
    /// Normalized provider key, for example `spotify`, `firefox` or `vlc`.
    pub key: String,
}

impl ProviderInfo {
    /// Build provider information from a bus name and optional root-interface
    /// properties. The key is derived from `bus_name`; a blank identity falls
    /// back to the key so frontends always have something to render.
    pub fn new(
        bus_name: impl Into<String>,
        identity: Option<String>,
        desktop_entry: Option<String>,
    ) -> Self {
        let bus_name = bus_name.into();
        let raw_key = crate::provider_key(&bus_name);
        let identity = identity
            .map(|value| value.trim().to_string())
            .filter(|value| !value.is_empty())
            .unwrap_or_else(|| raw_key.clone());
        let key = crate::provider_key_for(&bus_name, &identity);
        let desktop_entry = desktop_entry
            .map(|value| value.trim().to_string())
            .filter(|value| !value.is_empty());
        Self {
            bus_name,
            identity,
            desktop_entry,
            key,
        }
    }
}

/// The current track.
///
/// MPRIS sends microseconds on the wire; the public model always uses seconds.
#[derive(Debug, Clone, Default, PartialEq, Serialize, Deserialize)]
#[serde(default)]
pub struct Track {
    pub title: String,
    /// All credited artists, in the order the player reported them.
    pub artists: Vec<String>,
    pub album: Option<String>,
    /// Artwork URL exactly as published by the player. The backend never
    /// downloads it; that is the frontend/artwork cache's job.
    pub art_url: Option<String>,
    /// Track length in seconds, when the player reported one.
    pub duration: Option<f64>,
    /// `mpris:trackid`, useful for change detection but not for display.
    pub id: Option<String>,
}

impl Track {
    /// Artists joined for single-line display, for example `"A, B"`.
    pub fn artists_display(&self) -> String {
        self.artists.join(", ")
    }
}

/// MPRIS `PlaybackStatus`, including an explicit unknown state for players
/// that omit or misspell the property.
#[derive(Debug, Clone, Copy, Default, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "lowercase")]
pub enum PlaybackStatus {
    Playing,
    Paused,
    Stopped,
    #[default]
    Unknown,
}

impl PlaybackStatus {
    /// Parse an MPRIS `PlaybackStatus` string case-insensitively.
    pub fn parse(value: &str) -> Self {
        if value.eq_ignore_ascii_case("playing") {
            Self::Playing
        } else if value.eq_ignore_ascii_case("paused") {
            Self::Paused
        } else if value.eq_ignore_ascii_case("stopped") {
            Self::Stopped
        } else {
            Self::Unknown
        }
    }

    pub fn as_str(self) -> &'static str {
        match self {
            Self::Playing => "playing",
            Self::Paused => "paused",
            Self::Stopped => "stopped",
            Self::Unknown => "unknown",
        }
    }

    pub fn is_playing(self) -> bool {
        self == Self::Playing
    }
}

/// What the selected player allows, read from the MPRIS capability properties.
///
/// Frontends should disable controls they cannot use instead of calling the
/// backend and handling an error.
#[derive(Debug, Clone, Copy, Default, PartialEq, Eq, Serialize, Deserialize)]
#[serde(default)]
pub struct Capabilities {
    pub play: bool,
    pub pause: bool,
    pub next: bool,
    pub previous: bool,
    pub control: bool,
    pub seek: bool,
}

impl Capabilities {
    /// Whether a `PlayPause` call makes sense in the current state.
    ///
    /// Some players report only the direction that applies to the current
    /// state, so a paused player needs `CanPlay` and a playing player needs
    /// `CanPause`. A stopped player may accept either.
    pub fn can_play_pause(&self, status: PlaybackStatus) -> bool {
        match status {
            PlaybackStatus::Playing => self.pause,
            PlaybackStatus::Paused => self.play,
            PlaybackStatus::Stopped | PlaybackStatus::Unknown => self.play || self.pause,
        }
    }
}

/// Everything needed to render one frame of a now-playing card.
#[derive(Debug, Clone, PartialEq, Serialize, Deserialize)]
pub struct PlayerState {
    pub provider: ProviderInfo,
    pub status: PlaybackStatus,
    pub track: Track,
    /// Position in seconds, when known. Clamped to the track duration.
    pub position: Option<f64>,
    /// Player volume in `0.0..=1.0`, when the player reports it.
    #[serde(default)]
    pub volume: Option<f64>,
    pub capabilities: Capabilities,
}

impl PlayerState {
    /// Playback progress in `0.0..=1.0`, or `None` without a usable duration.
    pub fn progress(&self) -> Option<f64> {
        let duration = self.track.duration?;
        let position = self.position?;
        if !duration.is_finite() || duration <= 0.0 || !position.is_finite() {
            return None;
        }
        Some((position / duration).clamp(0.0, 1.0))
    }
}

/// Result of a snapshot: either a selected player or a renderable reason why
/// there is nothing to show.
///
/// The `Unavailable` variant is data, not an error. Frontends render it as an
/// idle card; no dialog or panic is involved.
#[derive(Debug, Clone, PartialEq, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum NowPlaying {
    Available(PlayerState),
    Unavailable {
        /// Human-readable, frontend-safe explanation.
        reason: String,
        /// Known provider, when one was identified but could not be read.
        provider: Option<ProviderInfo>,
    },
}

impl NowPlaying {
    pub fn unavailable(reason: impl Into<String>) -> Self {
        Self::Unavailable {
            reason: reason.into(),
            provider: None,
        }
    }

    pub fn is_available(&self) -> bool {
        matches!(self, Self::Available(_))
    }

    pub fn state(&self) -> Option<&PlayerState> {
        match self {
            Self::Available(state) => Some(state),
            Self::Unavailable { .. } => None,
        }
    }

    pub fn provider(&self) -> Option<&ProviderInfo> {
        match self {
            Self::Available(state) => Some(&state.provider),
            Self::Unavailable { provider, .. } => provider.as_ref(),
        }
    }

    pub fn reason(&self) -> Option<&str> {
        match self {
            Self::Available(_) => None,
            Self::Unavailable { reason, .. } => Some(reason),
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn provider_info_falls_back_to_key() {
        let provider = ProviderInfo::new("org.mpris.MediaPlayer2.spotify", None, None);
        assert_eq!(provider.key, "spotify");
        assert_eq!(provider.identity, "spotify");
        assert_eq!(provider.desktop_entry, None);

        let provider = ProviderInfo::new(
            "org.mpris.MediaPlayer2.vlc",
            Some("  VLC media player  ".into()),
            Some(" vlc ".into()),
        );
        assert_eq!(provider.identity, "VLC media player");
        assert_eq!(provider.desktop_entry.as_deref(), Some("vlc"));
    }

    #[test]
    fn playback_status_parses_case_insensitively() {
        assert_eq!(PlaybackStatus::parse("Playing"), PlaybackStatus::Playing);
        assert_eq!(PlaybackStatus::parse("PAUSED"), PlaybackStatus::Paused);
        assert_eq!(PlaybackStatus::parse("stopped"), PlaybackStatus::Stopped);
        assert_eq!(PlaybackStatus::parse("buffering"), PlaybackStatus::Unknown);
        assert_eq!(PlaybackStatus::default(), PlaybackStatus::Unknown);
    }

    #[test]
    fn capabilities_depend_on_status() {
        let caps = Capabilities {
            play: true,
            pause: false,
            ..Capabilities::default()
        };
        assert!(caps.can_play_pause(PlaybackStatus::Paused));
        assert!(caps.can_play_pause(PlaybackStatus::Stopped));
        assert!(!caps.can_play_pause(PlaybackStatus::Playing));
    }

    #[test]
    fn progress_is_clamped_and_requires_duration() {
        let mut state = PlayerState {
            provider: ProviderInfo::new("org.mpris.MediaPlayer2.vlc", None, None),
            status: PlaybackStatus::Playing,
            track: Track {
                duration: Some(200.0),
                ..Track::default()
            },
            position: Some(50.0),
            volume: None,
            capabilities: Capabilities::default(),
        };
        assert_eq!(state.progress(), Some(0.25));

        state.position = Some(500.0);
        assert_eq!(state.progress(), Some(1.0));

        state.position = None;
        assert_eq!(state.progress(), None);

        state.position = Some(10.0);
        state.track.duration = Some(0.0);
        assert_eq!(state.progress(), None);
    }

    #[test]
    fn unavailable_serialization_is_stable() {
        let value = serde_json::to_value(NowPlaying::Unavailable {
            reason: "no MPRIS media players found on the session bus".into(),
            provider: None,
        })
        .unwrap();

        assert_eq!(
            value,
            serde_json::json!({
                "unavailable": {
                    "reason": "no MPRIS media players found on the session bus",
                    "provider": null
                }
            })
        );
    }

    #[test]
    fn player_state_round_trips_through_json() {
        let state = PlayerState {
            provider: ProviderInfo::new(
                "org.mpris.MediaPlayer2.firefox.instance42",
                Some("Firefox".into()),
                Some("firefox".into()),
            ),
            status: PlaybackStatus::Paused,
            track: Track {
                title: "Song".into(),
                artists: vec!["Artist".into()],
                album: Some("Album".into()),
                art_url: Some("file:///tmp/art.png".into()),
                duration: Some(123.5),
                id: Some("/org/mpris/MediaPlayer2/Track/1".into()),
            },
            position: Some(12.0),
            volume: Some(0.64),
            capabilities: Capabilities {
                play: true,
                pause: true,
                next: true,
                previous: false,
                control: true,
                seek: false,
            },
        };
        let json = serde_json::to_string(&state).unwrap();
        let decoded: PlayerState = serde_json::from_str(&json).unwrap();
        assert_eq!(decoded, state);
        assert_eq!(decoded.provider.key, "firefox");
    }
}
