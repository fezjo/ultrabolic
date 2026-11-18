//! `music-dump` — inspect and control any MPRIS player without a GUI.
//!
//! ```text
//! music-dump --dump
//! music-dump --player spotify --dump
//! music-dump --dump --action play-pause
//! music-dump --dump --action next
//! ```

use std::process::ExitCode;

use music_core::{MprisSource, MusicSource, NowPlaying};

const USAGE: &str = "\
Usage: music-dump [--dump] [--player NAME] [--action ACTION]

Read the current MPRIS player and print its state. Works with any MPRIS v2
player (Spotify, Firefox, Chromium, VLC, mpv, Rhythmbox, ...).

Options:
  --dump             print the NowPlaying model as JSON
  --player NAME      select a bus name, bus suffix (spotify), or identity;
                     falls back to the MUSIC_PLAYER environment variable
  --action ACTION    play-pause, next, or previous; runs before the snapshot
  -h, --help         show this help
  -V, --version      show the version

Exit status: 0 for a valid snapshot, 1 when an action fails, 2 for bad usage.
";

fn main() -> ExitCode {
    match run() {
        Ok(code) => code,
        Err(message) => {
            eprintln!("music-dump: {message}");
            ExitCode::from(2)
        }
    }
}

fn run() -> Result<ExitCode, String> {
    let options = Options::parse(std::env::args().skip(1))?;
    let mut source = MprisSource::new();
    source.set_player_override(options.player);

    let mut exit_code = 0u8;
    if let Some(action) = options.action {
        if let Err(error) = perform(&mut source, action) {
            eprintln!("music-dump: {} failed: {error}", action.name());
            exit_code = 1;
        }
    }

    let snapshot = source.snapshot();
    if options.dump {
        let json = serde_json::to_string_pretty(&snapshot)
            .map_err(|error| format!("cannot serialize snapshot: {error}"))?;
        println!("{json}");
    } else {
        print_human(&snapshot);
    }

    Ok(ExitCode::from(exit_code))
}

fn perform(source: &mut MprisSource, action: Action) -> Result<(), music_core::MusicError> {
    match action {
        Action::PlayPause => source.play_pause(),
        Action::Next => source.next(),
        Action::Previous => source.previous(),
    }
}

fn print_human(snapshot: &NowPlaying) {
    match snapshot {
        NowPlaying::Available(state) => {
            println!(
                "provider: {} ({}) [{}]",
                state.provider.key, state.provider.identity, state.provider.bus_name
            );
            println!("status: {}", state.status.as_str());
            if state.track.title.is_empty() {
                println!("track: (no metadata)");
            } else {
                println!("track: {}", state.track.title);
            }
            let artists = state.track.artists_display();
            if !artists.is_empty() {
                println!("artists: {artists}");
            }
            if let Some(album) = &state.track.album {
                println!("album: {album}");
            }
            let position = music_core::format_time(state.position);
            let duration = music_core::format_time(state.track.duration);
            println!("time: {position} / {duration}");
            match state.volume {
                Some(volume) => println!("volume: {:.0}%", volume * 100.0),
                None => println!("volume: unavailable"),
            }
            if let Some(art_url) = &state.track.art_url {
                println!("art: {art_url}");
            }
            println!(
                "capabilities: play={} pause={} next={} previous={} seek={}",
                state.capabilities.play,
                state.capabilities.pause,
                state.capabilities.next,
                state.capabilities.previous,
                state.capabilities.seek
            );
        }
        NowPlaying::Unavailable { reason, provider } => {
            if let Some(provider) = provider {
                println!(
                    "provider: {} ({}) [{}]",
                    provider.key, provider.identity, provider.bus_name
                );
            }
            println!("unavailable: {reason}");
        }
    }
}

struct Options {
    dump: bool,
    player: Option<String>,
    action: Option<Action>,
}

impl Options {
    fn parse(arguments: impl Iterator<Item = String>) -> Result<Self, String> {
        let mut options = Self {
            dump: false,
            player: None,
            action: None,
        };
        let mut arguments = arguments.peekable();

        while let Some(argument) = arguments.next() {
            match argument.as_str() {
                "--dump" => options.dump = true,
                "--player" => {
                    let value = arguments
                        .next()
                        .ok_or_else(|| "option `--player` requires a value".to_string())?;
                    options.player = Some(non_empty("--player", value)?);
                }
                "--action" => {
                    let value = arguments
                        .next()
                        .ok_or_else(|| "option `--action` requires a value".to_string())?;
                    options.action = Some(Action::parse(&value)?);
                }
                "-h" | "--help" => {
                    print!("{USAGE}");
                    std::process::exit(0);
                }
                "-V" | "--version" => {
                    println!("music-dump {}", env!("CARGO_PKG_VERSION"));
                    std::process::exit(0);
                }
                _ if argument.starts_with("--player=") => {
                    let value = argument["--player=".len()..].to_string();
                    options.player = Some(non_empty("--player", value)?);
                }
                _ if argument.starts_with("--action=") => {
                    let value = argument["--action=".len()..].to_string();
                    options.action = Some(Action::parse(&value)?);
                }
                _ => return Err(format!("unknown argument `{argument}`\n\n{USAGE}")),
            }
        }

        if options.player.is_none() {
            options.player = std::env::var("MUSIC_PLAYER")
                .ok()
                .map(|value| value.trim().to_string())
                .filter(|value| !value.is_empty());
        }

        Ok(options)
    }
}

fn non_empty(option: &str, value: String) -> Result<String, String> {
    let value = value.trim().to_string();
    if value.is_empty() {
        Err(format!("option `{option}` requires a non-empty value"))
    } else {
        Ok(value)
    }
}

#[derive(Debug, Clone, Copy)]
enum Action {
    PlayPause,
    Next,
    Previous,
}

impl Action {
    fn parse(value: &str) -> Result<Self, String> {
        match value.trim().to_ascii_lowercase().as_str() {
            "play-pause" | "play_pause" | "playpause" | "toggle" => Ok(Self::PlayPause),
            "next" | "skip" => Ok(Self::Next),
            "previous" | "prev" => Ok(Self::Previous),
            other => Err(format!(
                "unknown action `{other}` (expected play-pause, next, or previous)"
            )),
        }
    }

    fn name(self) -> &'static str {
        match self {
            Self::PlayPause => "play-pause",
            Self::Next => "next",
            Self::Previous => "previous",
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn parse(arguments: &[&str]) -> Result<Options, String> {
        Options::parse(arguments.iter().map(|value| value.to_string()))
    }

    #[test]
    fn parses_the_documented_forms() {
        let options = parse(&["--dump"]).unwrap();
        assert!(options.dump);
        assert!(options.player.is_none());
        assert!(options.action.is_none());

        let options = parse(&["--player", "spotify", "--dump"]).unwrap();
        assert_eq!(options.player.as_deref(), Some("spotify"));

        let options = parse(&["--dump", "--action", "play-pause"]).unwrap();
        assert_eq!(options.action.map(Action::name), Some("play-pause"));

        let options = parse(&["--player=firefox", "--action=next", "--dump"]).unwrap();
        assert_eq!(options.player.as_deref(), Some("firefox"));
        assert_eq!(options.action.map(Action::name), Some("next"));
    }

    #[test]
    fn rejects_bad_arguments() {
        assert!(parse(&["--player"]).is_err());
        assert!(parse(&["--player", "  "]).is_err());
        assert!(parse(&["--action", "dance"]).is_err());
        assert!(parse(&["--wat"]).is_err());
    }

    #[test]
    fn action_aliases_are_accepted() {
        assert_eq!(Action::parse("toggle").unwrap().name(), "play-pause");
        assert_eq!(Action::parse("play_pause").unwrap().name(), "play-pause");
        assert_eq!(Action::parse("prev").unwrap().name(), "previous");
    }
}
