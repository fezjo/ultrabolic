//! MPRIS v2 implementation of [`MusicSource`].
//!
//! Discovery and selection run on every call. There is no signal subscription
//! and no long-lived per-player state: a player that exits, restarts or changes
//! its bus owner is simply absent (or different) in the next name list. This
//! keeps the backend safe for a 1 Hz frontend tick and for one-shot CLI use.

use std::collections::HashMap;
use std::time::{Duration, Instant};

use zbus::connection::Builder;
use zbus::fdo::{DBusProxy, PropertiesProxy};
use zbus::names::{BusName, InterfaceName};
use zbus::proxy::CacheProperties;
use zbus::{Array, Connection, ObjectPath, OwnedVariant, Proxy, Signature, Variant};

use crate::model::{Capabilities, NowPlaying, PlaybackStatus, PlayerState, ProviderInfo, Track};
use crate::selection::{select_for_override, select_provider, Candidate, SelectionError};
use crate::stream_volume;
use crate::{MusicError, MusicSource, MPRIS_PATH, MPRIS_PREFIX};

const PLAYER_IFACE: &str = "org.mpris.MediaPlayer2.Player";
const ROOT_IFACE: &str = "org.mpris.MediaPlayer2";
const METHOD_TIMEOUT: Duration = Duration::from_millis(800);

/// Blocking MPRIS source that works with any MPRIS v2 player.
///
/// The public methods are synchronous. Internally each D-Bus call is polled to
/// completion with `pollster`; zbus's default async-io runtime drives the socket
/// on its own thread, so callers never need a runtime.
#[derive(Default)]
pub struct MprisSource {
    player_override: Option<String>,
    target_pid: Option<u32>,
    connection: Option<Connection>,
    stream_pid: Option<u32>,
    stream_index: Option<u32>,
    stream_value: Option<f64>,
    stream_checked: Option<Instant>,
}

impl MprisSource {
    /// Create a source with the default selection policy.
    pub fn new() -> Self {
        Self::default()
    }

    /// Create a source with an explicit player override. The value may be a bus
    /// name, a bus-name suffix (for example `spotify`) or an identity.
    pub fn with_player_override(player: impl Into<String>) -> Self {
        Self {
            player_override: Some(player.into()),
            target_pid: None,
            connection: None,
            stream_pid: None,
            stream_index: None,
            stream_value: None,
            stream_checked: None,
        }
    }

    /// Bind selection to the MPRIS player owned by this process. This keeps a
    /// widget launched for one application from following another player.
    pub fn set_target_pid(&mut self, pid: Option<u32>) {
        self.target_pid = pid;
    }

    /// Replace the explicit override. Empty strings are treated as no override.
    pub fn set_player_override(&mut self, player: Option<String>) {
        self.player_override = player
            .map(|value| value.trim().to_string())
            .filter(|value| !value.is_empty());
    }

    pub fn player_override(&self) -> Option<&str> {
        self.player_override.as_deref()
    }

    /// Cached PipeWire stream volume for players whose MPRIS property lies.
    /// The index is refreshed at most every ten seconds, not on every poll.
    fn stream_volume(&mut self, pid: Option<u32>) -> Option<f64> {
        let pid = pid?;
        let stale = self
            .stream_checked
            .map(|at| at.elapsed() >= Duration::from_secs(10))
            .unwrap_or(true);
        if self.stream_pid != Some(pid) || stale {
            self.stream_pid = Some(pid);
            self.stream_checked = Some(Instant::now());
            match stream_volume::find(pid) {
                Some(stream) => {
                    self.stream_index = Some(stream.index);
                    self.stream_value = Some(stream.volume);
                }
                None => {
                    self.stream_index = None;
                    self.stream_value = None;
                }
            }
        }
        self.stream_value
    }

    fn set_stream_volume(&mut self, pid: Option<u32>, volume: f64) -> Result<(), MusicError> {
        let pid = pid.ok_or(MusicError::UnsupportedAction {
            action: "set-volume",
        })?;
        let index = if self.stream_pid == Some(pid) {
            self.stream_index
        } else {
            None
        }
        .or_else(|| stream_volume::find(pid).map(|stream| stream.index))
        .ok_or(MusicError::UnsupportedAction {
            action: "set-volume",
        })?;
        self.stream_pid = Some(pid);
        match stream_volume::write(index, volume) {
            Ok(()) => {
                self.stream_index = Some(index);
                self.stream_value = Some(volume);
                self.stream_checked = Some(Instant::now());
                Ok(())
            }
            // Amberol creates a new stream per playback session, so the cached
            // index can be gone. Look the process up again and retry once.
            Err(error) => {
                let Some(fresh) = stream_volume::find(pid) else {
                    self.stream_index = None;
                    self.stream_value = None;
                    self.stream_checked = Some(Instant::now());
                    return Err(error);
                };
                stream_volume::write(fresh.index, volume)?;
                self.stream_index = Some(fresh.index);
                self.stream_value = Some(volume);
                self.stream_checked = Some(Instant::now());
                Ok(())
            }
        }
    }

    fn connection(&mut self) -> Result<Connection, MusicError> {
        if let Some(connection) = &self.connection {
            if !connection.is_closed() {
                return Ok(connection.clone());
            }
            // The bus went away (or the daemon restarted); start over.
            self.connection = None;
        }
        let connection = block_on(Builder::session().method_timeout(METHOD_TIMEOUT).build())
            .map_err(|error| MusicError::Unavailable(format!("no D-Bus session bus: {error}")))?;
        self.connection = Some(connection.clone());
        Ok(connection)
    }

    /// Discover, read and select a player. Selection is done on the subset that
    /// responded, so a crashed player cannot starve a healthy one.
    fn resolve(&mut self) -> Result<ResolvedPlayer, MusicError> {
        let connection = self.connection()?;
        let names = list_player_names(&connection)?;
        if names.is_empty() {
            return Err(MusicError::Unavailable(
                "no MPRIS media players found on the session bus".into(),
            ));
        }

        let players: Vec<CandidateData> = names
            .iter()
            .filter_map(|name| read_candidate(&connection, name))
            .collect();
        if players.is_empty() {
            return Err(MusicError::Unavailable(format!(
                "{} MPRIS player(s) found but none responded",
                names.len()
            )));
        }

        let candidates: Vec<Candidate> = players
            .iter()
            .map(|player| player.candidate.clone())
            .collect();
        let target_bus_name = self.target_pid.and_then(|pid| {
            let bus = block_on(DBusProxy::new(&connection)).ok()?;
            players.iter().find_map(|player| {
                let name = BusName::try_from(player.candidate.bus_name.as_str()).ok()?;
                let owner = block_on(bus.get_connection_unix_process_id(name)).ok()?;
                (owner == pid).then(|| player.candidate.bus_name.clone())
            })
        });
        let selected_bus_name = if let Some(query) = self.player_override.clone() {
            match select_for_override(&candidates, &query, target_bus_name.as_deref()) {
                Ok(Some(candidate)) => candidate.bus_name.clone(),
                Ok(None) => {
                    return Err(MusicError::Unavailable(
                        "no MPRIS player could be selected".into(),
                    ));
                }
                Err(SelectionError::NoMatch { query }) => {
                    return Err(MusicError::Unavailable(format!(
                        "no MPRIS player matches '{query}'"
                    )));
                }
            }
        } else if self.target_pid.is_some() {
            // A card bound to one process must not follow another player when
            // that process has no MPRIS name (restart, proxy, crash).
            target_bus_name.ok_or_else(|| {
                MusicError::Unavailable(
                    "the player owned by the target process is not on the bus".into(),
                )
            })?
        } else {
            match select_provider(&candidates, None) {
                Ok(Some(candidate)) => candidate.bus_name.clone(),
                Ok(None) => {
                    return Err(MusicError::Unavailable(
                        "no MPRIS player could be selected".into(),
                    ));
                }
                Err(SelectionError::NoMatch { query }) => {
                    return Err(MusicError::Unavailable(format!(
                        "no MPRIS player matches '{query}'"
                    )));
                }
            }
        };

        let selected = players
            .into_iter()
            .find(|player| player.candidate.bus_name == selected_bus_name)
            .ok_or_else(|| {
                MusicError::Unavailable(format!(
                    "MPRIS player '{selected_bus_name}' disappeared during selection"
                ))
            })?;

        let owner_pid = BusName::try_from(selected.candidate.bus_name.as_str())
            .ok()
            .and_then(|name| {
                let bus = block_on(DBusProxy::new(&connection)).ok()?;
                block_on(bus.get_connection_unix_process_id(name)).ok()
            });
        Ok(ResolvedPlayer {
            bus_name: selected.candidate.bus_name,
            owner_pid,
            state: PlayerState {
                provider: selected.provider,
                status: selected.status,
                track: selected.track,
                position: selected.position,
                volume: selected.volume,
                capabilities: selected.capabilities,
            },
        })
    }

    fn perform(&mut self, action: Action) -> Result<(), MusicError> {
        let resolved = self.resolve()?;
        let state = &resolved.state;
        let supported = match action {
            Action::PlayPause => state.capabilities.can_play_pause(state.status),
            Action::Next => state.capabilities.next,
            Action::Previous => state.capabilities.previous,
        };
        if !supported {
            return Err(MusicError::UnsupportedAction {
                action: action.name(),
            });
        }

        // `CanControl` is often missing or wrong in the wild, so trust the
        // action-specific flags above rather than blocking every call on it.
        let connection = self.connection()?;
        let player = block_on(
            zbus::proxy::Builder::<Proxy>::new(&connection)
                .destination(resolved.bus_name.as_str())
                .path(MPRIS_PATH)
                .interface(PLAYER_IFACE)
                .cache_properties(CacheProperties::No)
                .build(),
        )
        .map_err(|error| MusicError::Dbus(error.to_string()))?;

        block_on(player.call_method(action.method(), &()))
            .map_err(|error| MusicError::Dbus(error.to_string()))?;
        Ok(())
    }
}

impl MusicSource for MprisSource {
    fn snapshot(&mut self) -> NowPlaying {
        match self.resolve() {
            Ok(resolved) => {
                let mut state = resolved.state;
                if player_needs_stream_volume(&state.provider) {
                    state.volume = self.stream_volume(resolved.owner_pid);
                }
                NowPlaying::Available(state)
            }
            Err(error) => NowPlaying::unavailable(error.to_string()),
        }
    }

    fn previous(&mut self) -> Result<(), MusicError> {
        self.perform(Action::Previous)
    }

    fn play_pause(&mut self) -> Result<(), MusicError> {
        self.perform(Action::PlayPause)
    }

    fn next(&mut self) -> Result<(), MusicError> {
        self.perform(Action::Next)
    }

    fn set_volume(&mut self, volume: f64) -> Result<(), MusicError> {
        let resolved = self.resolve()?;
        let volume = volume.clamp(0.0, 1.0);
        if !volume.is_finite() {
            return Err(MusicError::Dbus("player reported an invalid volume".into()));
        }
        if player_needs_stream_volume(&resolved.state.provider) {
            return self.set_stream_volume(resolved.owner_pid, volume);
        }
        if resolved.state.volume.is_none() {
            return Err(MusicError::UnsupportedAction {
                action: "set-volume",
            });
        }
        let connection = self.connection()?;
        let properties = block_on(
            PropertiesProxy::builder(&connection)
                .destination(resolved.bus_name.as_str())
                .path(MPRIS_PATH)
                .cache_properties(CacheProperties::No)
                .build(),
        )
        .map_err(|error| MusicError::Dbus(error.to_string()))?;

        let value = Variant::from(volume);
        block_on(properties.set(interface_name(PLAYER_IFACE), "Volume", &value))
            .map_err(|error| MusicError::Dbus(error.to_string()))
    }

    fn seek(&mut self, position: f64) -> Result<(), MusicError> {
        let resolved = self.resolve()?;
        let state = &resolved.state;
        if !state.capabilities.seek {
            return Err(MusicError::UnsupportedAction { action: "seek" });
        }

        let target = match state.track.duration {
            Some(duration) if duration.is_finite() && duration > 0.0 => {
                position.clamp(0.0, duration)
            }
            _ => position.max(0.0),
        };
        let target_micros = (target * 1_000_000.0).round() as i64;
        let connection = self.connection()?;
        let player = block_on(
            zbus::proxy::Builder::<Proxy>::new(&connection)
                .destination(resolved.bus_name.as_str())
                .path(MPRIS_PATH)
                .interface(PLAYER_IFACE)
                .cache_properties(CacheProperties::No)
                .build(),
        )
        .map_err(|error| MusicError::Dbus(error.to_string()))?;

        // `SetPosition` is exact and preserves the track id. Some players omit
        // or misformat `mpris:trackid`, so fall back to a relative `Seek`.
        if let Some(path) = state
            .track
            .id
            .as_deref()
            .and_then(|id| ObjectPath::try_from(id).ok())
        {
            if block_on(player.call_method("SetPosition", &(path, target_micros))).is_ok() {
                return Ok(());
            }
        }

        let Some(current) = state.position else {
            return Err(MusicError::UnsupportedAction { action: "seek" });
        };
        let offset = ((target - current) * 1_000_000.0).round() as i64;
        block_on(player.call_method("Seek", &(offset,)))
            .map(|_| ())
            .map_err(|error| MusicError::Dbus(error.to_string()))
    }
}

fn player_needs_stream_volume(provider: &ProviderInfo) -> bool {
    // Amberol accepts Set Volume and keeps reporting 1.0; its audio stream is
    // the only value that takes effect.
    provider.key == "amberol"
}

struct ResolvedPlayer {
    bus_name: String,
    owner_pid: Option<u32>,
    state: PlayerState,
}

struct CandidateData {
    candidate: Candidate,
    provider: ProviderInfo,
    status: PlaybackStatus,
    track: Track,
    position: Option<f64>,
    volume: Option<f64>,
    capabilities: Capabilities,
}

#[derive(Debug, Clone, Copy)]
enum Action {
    PlayPause,
    Next,
    Previous,
}

impl Action {
    fn name(self) -> &'static str {
        match self {
            Self::PlayPause => "play-pause",
            Self::Next => "next",
            Self::Previous => "previous",
        }
    }

    fn method(self) -> &'static str {
        match self {
            Self::PlayPause => "PlayPause",
            Self::Next => "Next",
            Self::Previous => "Previous",
        }
    }
}

fn block_on<F: std::future::Future>(future: F) -> F::Output {
    pollster::block_on(future)
}

fn interface_name(name: &'static str) -> InterfaceName<'static> {
    name.try_into()
        .expect("static MPRIS interface name is valid")
}

fn list_player_names(connection: &Connection) -> Result<Vec<String>, MusicError> {
    let bus = block_on(DBusProxy::new(connection))
        .map_err(|error| MusicError::Dbus(error.to_string()))?;
    let names = block_on(bus.list_names()).map_err(|error| MusicError::Dbus(error.to_string()))?;

    let mut players: Vec<String> = names
        .iter()
        .map(|name| name.as_str().to_string())
        .filter(|name| name.starts_with(MPRIS_PREFIX))
        .collect();
    players.sort();
    players.dedup();
    Ok(players)
}

fn read_candidate(connection: &Connection, bus_name: &str) -> Option<CandidateData> {
    let properties = block_on(
        PropertiesProxy::builder(connection)
            .destination(bus_name)
            .path(MPRIS_PATH)
            .cache_properties(CacheProperties::No)
            .build(),
    )
    .ok()?;

    let player: HashMap<String, OwnedVariant> =
        block_on(properties.get_all(interface_name(PLAYER_IFACE))).ok()?;
    let root: HashMap<String, OwnedVariant> =
        block_on(properties.get_all(interface_name(ROOT_IFACE))).unwrap_or_default();

    let identity =
        string_property(&root, "Identity").unwrap_or_else(|| fallback_identity(bus_name));
    let desktop_entry = string_property(&root, "DesktopEntry");
    let provider = ProviderInfo::new(bus_name.to_string(), Some(identity.clone()), desktop_entry);

    let status = string_property(&player, "PlaybackStatus")
        .as_deref()
        .map(PlaybackStatus::parse)
        .unwrap_or(PlaybackStatus::Unknown);
    let metadata = metadata_map(&player);
    let track = track_from_metadata(&metadata);

    let position_micros = player
        .get("Position")
        .and_then(number_from_variant)
        .or_else(|| {
            block_on(properties.get(interface_name(PLAYER_IFACE), "Position"))
                .ok()
                .and_then(|value| number_from_variant(&value))
        });
    let position = position_micros.and_then(|micros| position_seconds(micros, track.duration));
    let volume = player
        .get("Volume")
        .and_then(number_from_variant)
        .or_else(|| {
            block_on(properties.get(interface_name(PLAYER_IFACE), "Volume"))
                .ok()
                .and_then(|value| number_from_variant(&value))
        })
        .map(|volume| volume.clamp(0.0, 1.0))
        .filter(|volume| volume.is_finite());

    let capabilities = capabilities_from(&player);

    Some(CandidateData {
        candidate: Candidate::new(bus_name.to_string(), identity, status),
        provider,
        status,
        track,
        position,
        volume,
        capabilities,
    })
}

fn fallback_identity(bus_name: &str) -> String {
    let suffix = bus_name.strip_prefix(MPRIS_PREFIX).unwrap_or(bus_name);
    if suffix.is_empty() {
        "unknown".to_string()
    } else {
        suffix.to_string()
    }
}

fn capabilities_from(properties: &HashMap<String, OwnedVariant>) -> Capabilities {
    Capabilities {
        play: bool_property(properties, "CanPlay"),
        pause: bool_property(properties, "CanPause"),
        next: bool_property(properties, "CanGoNext"),
        previous: bool_property(properties, "CanGoPrevious"),
        control: bool_property(properties, "CanControl"),
        seek: bool_property(properties, "CanSeek"),
    }
}

fn metadata_map(properties: &HashMap<String, OwnedVariant>) -> HashMap<String, OwnedVariant> {
    properties
        .get("Metadata")
        .and_then(|raw| raw.try_clone().ok())
        .and_then(|raw| HashMap::try_from(Variant::from(raw)).ok())
        .unwrap_or_default()
}

fn track_from_metadata(metadata: &HashMap<String, OwnedVariant>) -> Track {
    Track {
        title: metadata_string(metadata, "xesam:title").unwrap_or_default(),
        artists: metadata_string_list(metadata, "xesam:artist"),
        album: metadata_string(metadata, "xesam:album"),
        art_url: metadata_string(metadata, "mpris:artUrl"),
        duration: metadata
            .get("mpris:length")
            .and_then(number_from_variant)
            .and_then(micros_to_seconds),
        id: metadata_string(metadata, "mpris:trackid"),
    }
}

fn metadata_string(metadata: &HashMap<String, OwnedVariant>, key: &str) -> Option<String> {
    metadata
        .get(key)
        .and_then(string_from_variant)
        .map(|value| value.trim().to_string())
        .filter(|value| !value.is_empty())
}

fn metadata_string_list(metadata: &HashMap<String, OwnedVariant>, key: &str) -> Vec<String> {
    let Some(value) = metadata.get(key) else {
        return Vec::new();
    };

    if let Ok(array) = Array::try_from(&**value) {
        return array
            .inner()
            .iter()
            .filter_map(string_from_plain_variant)
            .map(|value| value.trim().to_string())
            .filter(|value| !value.is_empty())
            .collect();
    }

    // A few players publish a single string where the spec asks for an array.
    string_from_variant(value)
        .map(|value| value.trim().to_string())
        .filter(|value| !value.is_empty())
        .into_iter()
        .collect()
}

fn string_property(properties: &HashMap<String, OwnedVariant>, key: &str) -> Option<String> {
    properties
        .get(key)
        .and_then(string_from_variant)
        .map(|value| value.trim().to_string())
        .filter(|value| !value.is_empty())
}

fn bool_property(properties: &HashMap<String, OwnedVariant>, key: &str) -> bool {
    properties
        .get(key)
        .and_then(|value| bool::try_from(value).ok())
        .unwrap_or(false)
}

/// Extract text from a metadata value. `mpris:trackid` is an object path, so
/// that conversion is tried too; malformed values are ignored, never fatal.
fn string_from_variant(value: &OwnedVariant) -> Option<String> {
    // `OwnedVariant` derefs to `Variant`, so the plain-value helper can be
    // reused for the owned form.
    string_from_plain_variant(value)
}

fn string_from_plain_variant(value: &Variant<'_>) -> Option<String> {
    if let Ok(text) = String::try_from(value) {
        return Some(text);
    }
    if let Ok(path) = ObjectPath::try_from(value) {
        return Some(path.to_string());
    }
    if let Ok(signature) = Signature::try_from(value) {
        return Some(signature.to_string());
    }
    None
}

fn number_from_variant(value: &OwnedVariant) -> Option<f64> {
    if let Ok(number) = i64::try_from(value) {
        return Some(number as f64);
    }
    if let Ok(number) = u64::try_from(value) {
        return Some(number as f64);
    }
    if let Ok(number) = f64::try_from(value) {
        return Some(number);
    }
    None
}

fn micros_to_seconds(micros: f64) -> Option<f64> {
    let seconds = micros / 1_000_000.0;
    (seconds.is_finite() && seconds > 0.0).then_some(seconds)
}

fn position_seconds(micros: f64, duration: Option<f64>) -> Option<f64> {
    if !micros.is_finite() {
        return None;
    }
    let mut seconds = (micros / 1_000_000.0).max(0.0);
    if let Some(duration) = duration {
        if duration.is_finite() && duration > 0.0 {
            seconds = seconds.min(duration);
        }
    }
    Some(seconds)
}

#[cfg(test)]
mod tests {
    use super::*;

    fn owned(value: Variant<'static>) -> OwnedVariant {
        OwnedVariant::try_from(value).unwrap()
    }

    fn text(value: &'static str) -> OwnedVariant {
        owned(Variant::from(value))
    }

    fn texts(values: &[&'static str]) -> OwnedVariant {
        let mut array = Array::new(&Signature::Str);
        for value in values {
            array.append(Variant::from(*value)).unwrap();
        }
        owned(Variant::Array(array))
    }

    fn object_path(value: &'static str) -> OwnedVariant {
        owned(Variant::ObjectPath(ObjectPath::try_from(value).unwrap()))
    }

    fn metadata(entries: Vec<(&'static str, OwnedVariant)>) -> HashMap<String, OwnedVariant> {
        entries
            .into_iter()
            .map(|(key, value)| (key.to_string(), value))
            .collect()
    }

    #[test]
    fn extracts_strings_arrays_and_microsecond_duration() {
        let raw = metadata(vec![
            ("xesam:title", text("  Midnight Circuit  ")),
            ("xesam:artist", texts(&[" The Placeholders ", "", "Guest"])),
            ("xesam:album", text("Demo Signals")),
            ("mpris:artUrl", text("https://example.com/art.png")),
            ("mpris:length", owned(Variant::from(214_500_000_i64))),
            (
                "mpris:trackid",
                object_path("/org/mpris/MediaPlayer2/Track/42"),
            ),
        ]);

        let track = track_from_metadata(&raw);
        assert_eq!(track.title, "Midnight Circuit");
        assert_eq!(track.artists, vec!["The Placeholders", "Guest"]);
        assert_eq!(track.album.as_deref(), Some("Demo Signals"));
        assert_eq!(
            track.art_url.as_deref(),
            Some("https://example.com/art.png")
        );
        assert_eq!(track.duration, Some(214.5));
        assert_eq!(
            track.id.as_deref(),
            Some("/org/mpris/MediaPlayer2/Track/42")
        );
    }

    #[test]
    fn accepts_single_string_artist_and_ignores_bad_length() {
        let raw = metadata(vec![
            ("xesam:artist", text("Solo Artist")),
            ("mpris:length", owned(Variant::from(-1_i64))),
        ]);

        let track = track_from_metadata(&raw);
        assert_eq!(track.artists, vec!["Solo Artist"]);
        assert_eq!(track.duration, None);
        assert_eq!(track.title, "");
        assert_eq!(track.album, None);
    }

    #[test]
    fn missing_and_empty_metadata_is_safe() {
        let raw = metadata(vec![
            ("xesam:title", text("   ")),
            ("xesam:album", text("")),
            ("mpris:artUrl", text("")),
        ]);

        let track = track_from_metadata(&raw);
        assert_eq!(track, Track::default());

        let empty = HashMap::new();
        assert_eq!(track_from_metadata(&empty), Track::default());
    }

    #[test]
    fn duration_and_position_conversion_is_clamped() {
        assert_eq!(micros_to_seconds(1_500_000.0), Some(1.5));
        assert_eq!(micros_to_seconds(0.0), None);
        assert_eq!(micros_to_seconds(-1.0), None);
        assert_eq!(micros_to_seconds(f64::NAN), None);

        assert_eq!(position_seconds(2_000_000.0, Some(1.0)), Some(1.0));
        assert_eq!(position_seconds(-5.0, Some(10.0)), Some(0.0));
        assert_eq!(position_seconds(5_000_000.0, None), Some(5.0));
        assert_eq!(position_seconds(f64::INFINITY, None), None);
    }

    #[test]
    fn capability_properties_default_to_false() {
        let raw = metadata(vec![
            ("CanPlay", owned(Variant::from(true))),
            ("CanGoNext", owned(Variant::from(true))),
        ]);
        let capabilities = capabilities_from(&raw);
        assert!(capabilities.play);
        assert!(capabilities.next);
        assert!(!capabilities.pause);
        assert!(!capabilities.previous);
        assert!(!capabilities.control);
        assert!(!capabilities.seek);
    }

    #[test]
    fn fallback_identity_strips_prefix() {
        assert_eq!(fallback_identity("org.mpris.MediaPlayer2.vlc"), "vlc");
        assert_eq!(fallback_identity("org.mpris.MediaPlayer2."), "unknown");
    }
}
