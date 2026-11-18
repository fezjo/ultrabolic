//! Volume control for players whose MPRIS `Volume` property is a no-op.
//!
//! Amberol publishes `Volume = 1.0`, accepts `Set Volume`, and keeps reporting
//! `1.0`. The audio it plays is a normal PipeWire stream, so the stream volume
//! is the value the user actually hears. `pactl` is used because it needs no
//! long-lived connection. The lookup runs when the player is selected and is
//! refreshed at most every ten seconds; writes run when the volume changes.

use std::process::Command;

use crate::MusicError;

#[derive(Debug, Clone, Copy, PartialEq)]
pub struct StreamVolume {
    pub index: u32,
    pub volume: f64,
}

/// Find the sink input of the stream owned by `pid` and read its volume.
pub fn find(pid: u32) -> Option<StreamVolume> {
    let output = Command::new("pactl")
        .args(["list", "sink-inputs"])
        .output()
        .ok()?;
    if !output.status.success() {
        return None;
    }
    parse_stream(&String::from_utf8_lossy(&output.stdout), pid)
}

fn parse_stream(text: &str, pid: u32) -> Option<StreamVolume> {
    let mut index = 0;
    let mut volume = None;
    for line in text.lines() {
        let line = line.trim();
        if let Some(rest) = line.strip_prefix("Sink Input #") {
            index = rest.trim().parse::<u32>().ok()?;
            volume = None;
        } else if let Some(rest) = line.strip_prefix("Volume:") {
            volume = parse_percent(rest);
        } else if let Some(rest) = line.strip_prefix("application.process.id = ") {
            if rest.trim_matches('"') == pid.to_string() {
                return volume.map(|volume| StreamVolume { index, volume });
            }
        }
    }
    None
}

fn parse_percent(text: &str) -> Option<f64> {
    let percent = text.split('%').next()?;
    let value = percent.rsplit(char::is_whitespace).next()?;
    let value = value.parse::<f64>().ok()?;
    Some((value / 100.0).clamp(0.0, 1.0))
}

pub fn write(index: u32, volume: f64) -> Result<(), MusicError> {
    let percent = (volume.clamp(0.0, 1.0) * 100.0).round();
    let status = Command::new("pactl")
        .args([
            "set-sink-input-volume",
            &index.to_string(),
            &format!("{percent:.0}%"),
        ])
        .status()
        .map_err(|error| MusicError::Dbus(format!("pactl: {error}")))?;
    if status.success() {
        Ok(())
    } else {
        Err(MusicError::Dbus(format!(
            "pactl could not set the volume of stream {index}"
        )))
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    const LIST: &str = "\
Sink Input #71
\tVolume: front-left: 65536 / 100% / 0.00 dB,   front-right: 65536 / 100% / 0.00 dB
\tProperties:
\t\tapplication.name = \"Spotify\"
\t\tapplication.process.id = \"976944\"

Sink Input #114
\tVolume: mono: 32768 /  50% / -18.06 dB
\tProperties:
\t\tapplication.name = \"Amberol\"
\t\tapplication.process.id = \"1040166\"
";

    #[test]
    fn finds_the_stream_and_its_volume_by_process_id() {
        assert_eq!(
            parse_stream(LIST, 1040166),
            Some(StreamVolume {
                index: 114,
                volume: 0.5
            })
        );
        assert_eq!(
            parse_stream(LIST, 976944),
            Some(StreamVolume {
                index: 71,
                volume: 1.0
            })
        );
        assert_eq!(parse_stream(LIST, 1), None);
    }

    #[test]
    fn reads_the_first_channel_percentage() {
        let text = "front-left: 32768 /  50% / -18.06 dB,   front-right: 16384 /  25% / -18.06 dB";
        assert_eq!(parse_percent(text), Some(0.5));
    }
}
