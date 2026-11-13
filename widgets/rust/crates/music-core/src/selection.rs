//! Deterministic provider selection.
//!
//! The policy is intentionally small and testable without a D-Bus connection:
//!
//! 1. an explicit `--player` / `MUSIC_PLAYER` override,
//! 2. a playing player (Spotify wins only when several are playing),
//! 3. Spotify when it is paused or stopped,
//! 4. the first player sorted by bus name.
//!
//! Spotify is a tie-breaker, never a requirement: every rule falls through to
//! whichever other players exist.

use std::fmt;

use crate::model::PlaybackStatus;
use crate::provider_key_for;

/// A player discovered on the bus, before its full state is needed.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Candidate {
    pub bus_name: String,
    pub identity: String,
    pub key: String,
    pub status: PlaybackStatus,
}

impl Candidate {
    pub fn new(
        bus_name: impl Into<String>,
        identity: impl Into<String>,
        status: PlaybackStatus,
    ) -> Self {
        let bus_name = bus_name.into();
        let identity = identity.into();
        let key = provider_key_for(&bus_name, &identity);
        Self {
            bus_name,
            identity,
            key,
            status,
        }
    }
}

/// An explicit player override that matched nothing.
#[derive(Debug, Clone, PartialEq, Eq)]
pub enum SelectionError {
    NoMatch { query: String },
}

impl fmt::Display for SelectionError {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Self::NoMatch { query } => write!(f, "no MPRIS player matches '{query}'"),
        }
    }
}

impl std::error::Error for SelectionError {}

/// Select one provider from `candidates`.
///
/// `None` means there were no candidates and no override. An override that
/// matches nothing returns [`SelectionError::NoMatch`] instead of silently
/// falling back, because the caller asked for a specific player.
pub fn select_provider<'a>(
    candidates: &'a [Candidate],
    override_query: Option<&str>,
) -> Result<Option<&'a Candidate>, SelectionError> {
    let mut sorted: Vec<&Candidate> = candidates.iter().collect();
    sorted.sort_by(|left, right| left.bus_name.cmp(&right.bus_name));

    if let Some(query) = override_query
        .map(str::trim)
        .filter(|value| !value.is_empty())
    {
        let matched = sorted
            .iter()
            .copied()
            .find(|candidate| candidate_matches(candidate, query));
        return match matched {
            Some(candidate) => Ok(Some(candidate)),
            None => Err(SelectionError::NoMatch {
                query: query.to_string(),
            }),
        };
    }

    // A playing player beats everything; Spotify only breaks ties.
    if let Some(candidate) = sorted
        .iter()
        .copied()
        .find(|candidate| candidate.status.is_playing() && candidate.key == "spotify")
    {
        return Ok(Some(candidate));
    }
    if let Some(candidate) = sorted
        .iter()
        .copied()
        .find(|candidate| candidate.status.is_playing())
    {
        return Ok(Some(candidate));
    }

    // Prefer Spotify when nothing is playing, then fall back to bus-name order.
    if let Some(candidate) = sorted
        .iter()
        .copied()
        .find(|candidate| candidate.key == "spotify")
    {
        return Ok(Some(candidate));
    }

    Ok(sorted.first().copied())
}

/// Select within an explicit provider query, preferring `preferred_bus` when
/// it is one of the matches. A card launched with an override never moves to a
/// different provider, even when that provider is the one currently playing.
pub fn select_for_override<'a>(
    candidates: &'a [Candidate],
    query: &str,
    preferred_bus: Option<&str>,
) -> Result<Option<&'a Candidate>, SelectionError> {
    let mut matched: Vec<&Candidate> = candidates
        .iter()
        .filter(|candidate| candidate_matches(candidate, query))
        .collect();
    matched.sort_by(|left, right| left.bus_name.cmp(&right.bus_name));
    if let Some(preferred) = preferred_bus {
        if let Some(candidate) = matched
            .iter()
            .copied()
            .find(|candidate| candidate.bus_name == preferred)
        {
            return Ok(Some(candidate));
        }
    }
    match matched.first().copied() {
        Some(candidate) => Ok(Some(candidate)),
        None => Err(SelectionError::NoMatch {
            query: query.to_string(),
        }),
    }
}

fn candidate_matches(candidate: &Candidate, query: &str) -> bool {
    if candidate.bus_name == query {
        return true;
    }

    let query_lower = query.to_ascii_lowercase();
    if candidate.bus_name.to_ascii_lowercase() == query_lower {
        return true;
    }

    let suffix = candidate
        .bus_name
        .strip_prefix(crate::MPRIS_PREFIX)
        .unwrap_or(&candidate.bus_name);
    if suffix.eq_ignore_ascii_case(query) {
        return true;
    }

    if candidate.key.eq_ignore_ascii_case(query) {
        return true;
    }

    candidate.identity.eq_ignore_ascii_case(query)
}

#[cfg(test)]
mod tests {
    use super::*;

    fn candidate(name: &str, identity: &str, status: PlaybackStatus) -> Candidate {
        Candidate::new(format!("org.mpris.MediaPlayer2.{name}"), identity, status)
    }

    #[test]
    fn playing_player_wins_over_paused_spotify() {
        let candidates = vec![
            candidate("spotify", "Spotify", PlaybackStatus::Paused),
            candidate("firefox", "Firefox", PlaybackStatus::Playing),
        ];
        let selected = select_provider(&candidates, None).unwrap().unwrap();
        assert_eq!(selected.key, "firefox");
    }

    #[test]
    fn spotify_breaks_ties_between_playing_players() {
        let candidates = vec![
            candidate("firefox", "Firefox", PlaybackStatus::Playing),
            candidate("spotify", "Spotify", PlaybackStatus::Playing),
            candidate("vlc", "VLC", PlaybackStatus::Playing),
        ];
        let selected = select_provider(&candidates, None).unwrap().unwrap();
        assert_eq!(selected.key, "spotify");
    }

    #[test]
    fn paused_spotify_wins_over_other_idle_players() {
        let candidates = vec![
            candidate("firefox", "Firefox", PlaybackStatus::Paused),
            candidate("spotify", "Spotify", PlaybackStatus::Stopped),
            candidate("vlc", "VLC", PlaybackStatus::Paused),
        ];
        let selected = select_provider(&candidates, None).unwrap().unwrap();
        assert_eq!(selected.key, "spotify");
    }

    #[test]
    fn otherwise_first_player_by_bus_name_wins() {
        let candidates = vec![
            candidate("vlc", "VLC", PlaybackStatus::Stopped),
            candidate("firefox", "Firefox", PlaybackStatus::Unknown),
            candidate("mpv", "mpv", PlaybackStatus::Paused),
        ];
        let selected = select_provider(&candidates, None).unwrap().unwrap();
        assert_eq!(selected.key, "firefox");
    }

    #[test]
    fn empty_list_selects_nothing() {
        assert!(select_provider(&[], None).unwrap().is_none());
    }

    #[test]
    fn override_matches_bus_name_suffix_key_or_identity() {
        let candidates = vec![
            candidate("vlc", "VLC media player", PlaybackStatus::Playing),
            candidate("firefox", "Firefox", PlaybackStatus::Paused),
        ];

        for query in [
            "org.mpris.MediaPlayer2.firefox",
            "firefox",
            "Firefox",
            "FIREFOX",
        ] {
            let selected = select_provider(&candidates, Some(query)).unwrap().unwrap();
            assert_eq!(selected.key, "firefox", "query {query}");
        }

        let selected = select_provider(&candidates, Some("VLC media player"))
            .unwrap()
            .unwrap();
        assert_eq!(selected.key, "vlc");
    }

    #[test]
    fn override_ignores_a_playing_other_provider() {
        let candidates = vec![
            candidate("spotify", "Spotify", PlaybackStatus::Paused),
            candidate("firefox", "Firefox", PlaybackStatus::Playing),
        ];
        let selected = select_for_override(&candidates, "spotify", None)
            .unwrap()
            .unwrap();
        assert_eq!(selected.key, "spotify");
    }

    #[test]
    fn target_bus_disambiguates_the_same_provider() {
        let candidates = vec![
            candidate("spotify", "Spotify", PlaybackStatus::Playing),
            Candidate::new(
                "org.mpris.MediaPlayer2.spotify.instance2",
                "Spotify",
                PlaybackStatus::Paused,
            ),
        ];
        let selected = select_for_override(
            &candidates,
            "spotify",
            Some("org.mpris.MediaPlayer2.spotify.instance2"),
        )
        .unwrap()
        .unwrap();
        assert_eq!(
            selected.bus_name,
            "org.mpris.MediaPlayer2.spotify.instance2"
        );
    }

    #[test]
    fn override_that_matches_nothing_is_reported() {
        let candidates = vec![candidate("vlc", "VLC", PlaybackStatus::Playing)];
        let error = select_provider(&candidates, Some("spotify")).unwrap_err();
        assert_eq!(
            error,
            SelectionError::NoMatch {
                query: "spotify".into()
            }
        );
        assert_eq!(error.to_string(), "no MPRIS player matches 'spotify'");
    }
}
