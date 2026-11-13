//! Deterministic fake player for `--demo`.
//!
//! The demo implements the same [`MusicSource`] trait as the MPRIS backend, so
//! the card and the action buttons exercise the real code path without a
//! session bus or a running player. Album art is deliberately absent: the
//! frontend paints its own generated artwork for a track without an art URL.

use std::time::Instant;

use music_core::{
    Capabilities, MusicError, MusicSource, NowPlaying, PlaybackStatus, PlayerState, ProviderInfo,
    Track,
};

struct DemoTrack {
    title: &'static str,
    artist: &'static str,
    album: &'static str,
    duration: f64,
}

const TRACKS: &[DemoTrack] = &[
    DemoTrack {
        title: "Midnight Circuit",
        artist: "The Placeholders",
        album: "Demo Signals",
        duration: 214.0,
    },
    DemoTrack {
        title: "Low Orbit",
        artist: "Signal Garden",
        album: "Stash Sessions",
        duration: 187.0,
    },
    DemoTrack {
        title: "Paper Satellites Over the Quiet Ocean",
        artist: "Neon Field",
        album: "Field Notes",
        duration: 242.0,
    },
];

pub struct DemoSource {
    index: usize,
    position: f64,
    playing: bool,
    volume: f64,
    last: Instant,
}

impl Default for DemoSource {
    fn default() -> Self {
        Self {
            index: 0,
            // Start a little way into the first track so the progress bar and
            // the elapsed time are immediately meaningful.
            position: 47.0,
            playing: true,
            volume: 0.72,
            last: Instant::now(),
        }
    }
}

impl DemoSource {
    pub fn new() -> Self {
        Self::default()
    }

    fn advance(&mut self) {
        let now = Instant::now();
        let delta = now.duration_since(self.last).as_secs_f64();
        self.last = now;
        if !self.playing || !delta.is_finite() || delta <= 0.0 {
            return;
        }
        self.position += delta;
        loop {
            let duration = TRACKS[self.index].duration;
            if self.position < duration {
                break;
            }
            self.position -= duration;
            self.index = (self.index + 1) % TRACKS.len();
        }
    }
}

impl MusicSource for DemoSource {
    fn snapshot(&mut self) -> NowPlaying {
        self.advance();
        let track = &TRACKS[self.index];
        NowPlaying::Available(PlayerState {
            provider: ProviderInfo::new(
                "org.mpris.MediaPlayer2.spotify",
                Some("Spotify demo".into()),
                Some("spotify".into()),
            ),
            status: if self.playing {
                PlaybackStatus::Playing
            } else {
                PlaybackStatus::Paused
            },
            track: Track {
                title: track.title.into(),
                artists: vec![track.artist.into()],
                album: Some(track.album.into()),
                art_url: None,
                duration: Some(track.duration),
                id: Some(format!("demo:{}", self.index)),
            },
            position: Some(self.position),
            volume: Some(self.volume),
            capabilities: Capabilities {
                play: true,
                pause: true,
                next: true,
                previous: true,
                control: true,
                seek: true,
            },
        })
    }

    fn previous(&mut self) -> Result<(), MusicError> {
        self.advance();
        if self.position > 3.0 {
            self.position = 0.0;
        } else {
            self.index = (self.index + TRACKS.len() - 1) % TRACKS.len();
            self.position = 0.0;
        }
        self.last = Instant::now();
        Ok(())
    }

    fn play_pause(&mut self) -> Result<(), MusicError> {
        self.advance();
        self.playing = !self.playing;
        self.last = Instant::now();
        Ok(())
    }

    fn next(&mut self) -> Result<(), MusicError> {
        self.advance();
        self.index = (self.index + 1) % TRACKS.len();
        self.position = 0.0;
        self.last = Instant::now();
        Ok(())
    }

    fn set_volume(&mut self, volume: f64) -> Result<(), MusicError> {
        self.volume = volume.clamp(0.0, 1.0);
        Ok(())
    }

    fn seek(&mut self, position: f64) -> Result<(), MusicError> {
        self.advance();
        self.position = position.clamp(0.0, TRACKS[self.index].duration);
        self.last = Instant::now();
        Ok(())
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn demo_reports_the_expected_track() {
        let mut source = DemoSource::new();
        let snapshot = source.snapshot();
        let state = snapshot.state().expect("demo player is available");
        assert_eq!(state.provider.key, "spotify");
        assert_eq!(state.track.title, "Midnight Circuit");
        assert_eq!(state.status, PlaybackStatus::Playing);
        assert!(state.track.duration.unwrap() > 0.0);
    }

    #[test]
    fn next_and_play_pause_change_the_snapshot() {
        let mut source = DemoSource::new();
        source.next().unwrap();
        let snapshot = source.snapshot();
        let state = snapshot.state().unwrap();
        assert_eq!(state.track.title, "Low Orbit");
        assert!(state.position.unwrap() < 0.1);

        source.play_pause().unwrap();
        let snapshot = source.snapshot();
        assert_eq!(snapshot.state().unwrap().status, PlaybackStatus::Paused);
    }

    #[test]
    fn volume_is_part_of_the_demo_state() {
        let mut source = DemoSource::new();
        assert_eq!(source.snapshot().state().unwrap().volume, Some(0.72));
        source.set_volume(0.31).unwrap();
        assert_eq!(source.snapshot().state().unwrap().volume, Some(0.31));
        source.set_volume(2.0).unwrap();
        assert_eq!(source.snapshot().state().unwrap().volume, Some(1.0));
    }

    #[test]
    fn seek_moves_and_clamps_the_demo_position() {
        let mut source = DemoSource::new();
        source.seek(120.0).unwrap();
        let position = source.snapshot().state().unwrap().position.unwrap();
        assert!((position - 120.0).abs() < 0.2);
        source.seek(10_000.0).unwrap();
        let position = source.snapshot().state().unwrap().position.unwrap();
        assert!(position <= TRACKS[0].duration + 0.2);
    }
}
