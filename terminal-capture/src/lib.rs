//! Capture recent output from a terminal session.
//!
//! A pty has one output reader, the terminal emulator's master. Opening the
//! slave from another process reads input, not output, so an existing
//! terminal cannot be observed without cooperation. The relay
//! (`ultrabolic-pty.sh`) runs the shell on an inner pty and logs the bytes the
//! terminal would have read. [`log_path`] finds that log from the terminal
//! PID; [`recent_output`] parses its tail with libghostty-vt.
//!
//! If the system has no libghostty-vt headers and library, the crate builds
//! and returns no text.

use std::collections::{HashMap, HashSet, VecDeque};
use std::fs;
use std::io::{Read, Seek, SeekFrom};
use std::path::{Path, PathBuf};

mod api;

const TAIL_BYTES: u64 = 256 * 1024;
pub(crate) const DEFAULT_COLS: u16 = 80;
pub(crate) const DEFAULT_ROWS: u16 = 24;

#[cfg(has_ghostty_vt)]
mod sys {
    use std::ffi::c_void;

    extern "C" {
        pub fn uvt_new(cols: u16, rows: u16) -> *mut c_void;
        pub fn uvt_free(terminal: *mut c_void);
        pub fn uvt_write(terminal: *mut c_void, data: *const u8, len: usize);
        pub fn uvt_recent(terminal: *mut c_void, max_rows: usize, out_len: *mut usize) -> *mut u8;
        pub fn uvt_free_text(text: *mut u8, len: usize);
    }
}

/// A headless terminal that parses VT output.
pub struct Terminal {
    #[cfg(has_ghostty_vt)]
    raw: *mut std::ffi::c_void,
}

impl Terminal {
    /// Whether this build can parse terminal streams.
    pub fn available() -> bool {
        cfg!(has_ghostty_vt)
    }

    /// Create a terminal with the grid size of the terminal that produced the
    /// stream. The size matters: cursor addressing and wrapping are replayed
    /// at that width.
    pub fn new(cols: u16, rows: u16) -> Option<Self> {
        #[cfg(has_ghostty_vt)]
        {
            let raw = unsafe { sys::uvt_new(cols, rows) };
            if raw.is_null() {
                None
            } else {
                Some(Self { raw })
            }
        }
        #[cfg(not(has_ghostty_vt))]
        {
            let _ = (cols, rows);
            None
        }
    }

    /// Feed raw terminal output, including escape sequences.
    pub fn write(&mut self, data: &[u8]) {
        #[cfg(has_ghostty_vt)]
        unsafe {
            sys::uvt_write(self.raw, data.as_ptr(), data.len());
        }
        #[cfg(not(has_ghostty_vt))]
        let _ = data;
    }

    /// Return the last `max_lines` non-empty lines from the last `max_rows`
    /// rows of the screen and scrollback.
    ///
    /// Trailing whitespace, blank rows, and `script(1)`'s header and footer are
    /// removed.
    pub fn recent_lines(&self, max_lines: usize, max_rows: usize) -> Vec<String> {
        #[cfg(has_ghostty_vt)]
        {
            let mut len = 0usize;
            let ptr = unsafe { sys::uvt_recent(self.raw, max_rows, &mut len) };
            if ptr.is_null() {
                return Vec::new();
            }
            let bytes = unsafe { std::slice::from_raw_parts(ptr, len) }.to_vec();
            unsafe { sys::uvt_free_text(ptr, len) };
            let text = String::from_utf8_lossy(&bytes);
            clean_lines(&text, max_lines)
        }
        #[cfg(not(has_ghostty_vt))]
        {
            let _ = (max_lines, max_rows);
            Vec::new()
        }
    }
}

#[cfg(has_ghostty_vt)]
impl Drop for Terminal {
    fn drop(&mut self) {
        unsafe { sys::uvt_free(self.raw) };
    }
}

/// The log a widget should watch for a terminal: an explicit path, or the
/// relay log for the terminal PID.
pub fn log_path(explicit: Option<&Path>, pid: Option<i32>) -> Option<PathBuf> {
    if let Some(path) = explicit {
        return Some(path.to_path_buf());
    }
    let pid = pid?;
    let candidates = relay_candidates(pid);
    choose_candidate(&candidates, title_hint().as_deref()).map(|(_, _, path)| path)
}

/// Recent terminal output and the exit status of the last command when the
/// shell reports it with OSC 133.
pub struct Capture {
    pub lines: Vec<String>,
    pub progress_lines: Vec<String>,
    pub exit_code: Option<i32>,
    pub command: Option<String>,
    pub completed: bool,
    pub foreground_pid: Option<i32>,
    /// The foreground program name when a terminal API reports it.
    pub process: Option<String>,
    /// The foreground command line when a terminal API reports it.
    pub command_line: Option<String>,
    /// The foreground working directory when a terminal API reports it.
    pub cwd: Option<PathBuf>,
    /// The terminal or pane tty when a terminal API reports it.
    pub tty: Option<PathBuf>,
    pub log: Option<PathBuf>,
}

/// Read the last output for `pid`, or from an explicit log.
///
/// Selection order is explicit log, relay log, terminal API, then no output.
/// The API is never queried when a relay log is present.
pub fn capture(explicit: Option<&Path>, pid: Option<i32>) -> Option<Capture> {
    if let Some(path) = explicit {
        return capture_path(path);
    }
    let pid = pid?;
    if let Some(located) = locate_relay(pid) {
        return capture_from(&located);
    }
    api::capture(pid, title_hint())
}

/// Read the last output from an explicit log path.
pub fn capture_path(path: &Path) -> Option<Capture> {
    let (cols, rows) = size_for_path(path).unwrap_or((DEFAULT_COLS, DEFAULT_ROWS));
    let located = Located {
        path: path.to_path_buf(),
        cols,
        rows,
        relay: None,
    };
    capture_from(&located)
}

/// Read the last lines of the terminal log for `pid`, or of an explicit log.
pub fn recent_output(explicit: Option<&Path>, pid: Option<i32>) -> Vec<String> {
    capture(explicit, pid)
        .map(|capture| capture.lines)
        .unwrap_or_default()
}

/// Read the last lines from an explicit log path, using default dimensions.
pub fn recent_output_path(path: &Path) -> Vec<String> {
    capture_path(path)
        .map(|capture| capture.lines)
        .unwrap_or_default()
}

struct Located {
    path: PathBuf,
    cols: u16,
    rows: u16,
    relay: Option<i32>,
}

fn locate_relay(pid: i32) -> Option<Located> {
    let candidates = relay_candidates(pid);
    let (relay, pts, path) = choose_candidate(&candidates, title_hint().as_deref())?;
    let (cols, rows) = terminal_size(pts).unwrap_or((DEFAULT_COLS, DEFAULT_ROWS));
    Some(Located {
        path,
        cols,
        rows,
        relay: Some(relay),
    })
}

fn capture_from(located: &Located) -> Option<Capture> {
    let raw = read_tail(&located.path, TAIL_BYTES)?;
    Some(build_capture(
        &raw,
        located.cols,
        located.rows,
        CaptureMeta {
            foreground_pid: located.relay.and_then(relay_foreground),
            log: Some(located.path.clone()),
            ..CaptureMeta::default()
        },
    ))
}

#[derive(Default)]
pub(crate) struct CaptureMeta {
    pub foreground_pid: Option<i32>,
    pub process: Option<String>,
    pub command_line: Option<String>,
    pub cwd: Option<PathBuf>,
    pub tty: Option<PathBuf>,
    pub log: Option<PathBuf>,
}

pub(crate) fn build_capture(raw: &[u8], cols: u16, rows: u16, meta: CaptureMeta) -> Capture {
    let prepared = prepare_log_tail(raw);
    let (bytes, exit_code, command, completed) = match last_command(raw) {
        Some(output) => (
            &raw[output.start..output.end],
            output.exit_code,
            output.command,
            output.completed,
        ),
        None => (prepared.as_slice(), None, None, false),
    };
    let (lines, progress_lines) = match Terminal::new(cols, rows) {
        Some(mut terminal) => {
            terminal.write(bytes);
            (
                terminal.recent_lines(3, 200),
                terminal.recent_lines(200, 400),
            )
        }
        None => (Vec::new(), Vec::new()),
    };
    Capture {
        lines,
        progress_lines,
        exit_code,
        command,
        completed,
        foreground_pid: meta.foreground_pid,
        process: meta.process,
        command_line: meta.command_line,
        cwd: meta.cwd,
        tty: meta.tty,
        log: meta.log,
    }
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
enum MarkerKind {
    PromptStart,
    InputStart,
    OutputStart,
    CommandEnd,
    Other,
}

#[derive(Debug, Clone, Copy)]
struct Marker {
    kind: MarkerKind,
    start: usize,
    end: usize,
    exit_code: Option<i32>,
}

#[derive(Debug, Clone)]
struct CommandOutput {
    start: usize,
    end: usize,
    exit_code: Option<i32>,
    command: Option<String>,
    completed: bool,
}

struct Osc<'a> {
    start: usize,
    content: &'a [u8],
    end: usize,
}

fn osc_sequences(bytes: &[u8]) -> Vec<Osc<'_>> {
    let mut sequences = Vec::new();
    let mut index = 0;
    while index < bytes.len() {
        let content_start =
            if bytes[index] == 0x1b && index + 1 < bytes.len() && bytes[index + 1] == b']' {
                index + 2
            } else if bytes[index] == 0x9d {
                index + 1
            } else {
                index += 1;
                continue;
            };

        let mut end = content_start;
        let terminator = loop {
            if end >= bytes.len() {
                break 0;
            }
            if bytes[end] == 0x07 || bytes[end] == 0x9c {
                break 1;
            }
            if bytes[end] == 0x1b && end + 1 < bytes.len() && bytes[end + 1] == b'\\' {
                break 2;
            }
            end += 1;
        };
        if terminator == 0 {
            break;
        }
        sequences.push(Osc {
            start: index,
            content: &bytes[content_start..end],
            end: end + terminator,
        });
        index = end + terminator;
    }
    sequences
}

fn osc_markers(bytes: &[u8]) -> Vec<Marker> {
    let mut markers = Vec::new();
    for osc in osc_sequences(bytes) {
        let Some(payload) = osc.content.strip_prefix(b"133;") else {
            continue;
        };
        let kind = match payload.first() {
            Some(b'A') => MarkerKind::PromptStart,
            Some(b'B') => MarkerKind::InputStart,
            Some(b'C') => MarkerKind::OutputStart,
            Some(b'D') => MarkerKind::CommandEnd,
            _ => MarkerKind::Other,
        };
        let exit_code = if kind == MarkerKind::CommandEnd {
            payload
                .split(|byte| *byte == b';')
                .nth(1)
                .and_then(|value| std::str::from_utf8(value).ok())
                .and_then(|value| value.parse().ok())
        } else {
            None
        };
        markers.push(Marker {
            kind,
            start: osc.start,
            end: osc.end,
            exit_code,
        });
    }
    markers
}

fn osc_titles(bytes: &[u8]) -> Vec<String> {
    let mut titles = Vec::new();
    for osc in osc_sequences(bytes) {
        let Some(title) = osc
            .content
            .strip_prefix(b"0;")
            .or_else(|| osc.content.strip_prefix(b"2;"))
        else {
            continue;
        };
        let title = String::from_utf8_lossy(title).trim().to_string();
        if !title.is_empty() {
            titles.push(title);
        }
    }
    titles
}

fn last_command(bytes: &[u8]) -> Option<CommandOutput> {
    let markers = osc_markers(bytes);
    if markers.is_empty() {
        return None;
    }

    if let Some(input_index) = markers
        .iter()
        .rposition(|marker| marker.kind == MarkerKind::InputStart)
    {
        let after = &markers[input_index + 1..];
        if let Some(offset) = after
            .iter()
            .position(|marker| marker.kind == MarkerKind::CommandEnd)
        {
            let end_index = input_index + 1 + offset;
            let has_output_start = markers[input_index + 1..end_index]
                .iter()
                .any(|marker| marker.kind == MarkerKind::OutputStart);
            if has_output_start {
                return Some(command_output(
                    bytes,
                    &markers,
                    input_index,
                    Some(end_index),
                ));
            }
        } else if first_line_end(bytes, markers[input_index].end).is_some() {
            return Some(command_output(bytes, &markers, input_index, None));
        }
        // The prompt is back and the user is typing: keep the previous
        // completed command visible instead of the new input line.
        let before = &markers[..input_index];
        for previous_end in (0..before.len())
            .rev()
            .filter(|index| before[*index].kind == MarkerKind::CommandEnd)
        {
            let Some(previous_input) = before[..previous_end]
                .iter()
                .rposition(|marker| marker.kind == MarkerKind::InputStart)
            else {
                continue;
            };
            let has_output_start = markers[previous_input + 1..previous_end]
                .iter()
                .any(|marker| marker.kind == MarkerKind::OutputStart);
            if has_output_start {
                return Some(command_output(
                    bytes,
                    &markers,
                    previous_input,
                    Some(previous_end),
                ));
            }
        }
        return None;
    }

    let output_index = markers
        .iter()
        .rposition(|marker| marker.kind == MarkerKind::OutputStart)?;
    let output = markers[output_index];
    let end_index = markers[output_index + 1..]
        .iter()
        .position(|marker| marker.kind == MarkerKind::CommandEnd)
        .map(|offset| output_index + 1 + offset);
    let end = end_index
        .map(|index| markers[index].start)
        .unwrap_or(bytes.len());
    let exit_code = end_index.and_then(|index| markers[index].exit_code);
    Some(CommandOutput {
        start: output.end,
        end,
        exit_code,
        command: None,
        completed: end_index.is_some(),
    })
}

fn command_output(
    bytes: &[u8],
    markers: &[Marker],
    input_index: usize,
    end_index: Option<usize>,
) -> CommandOutput {
    let input = markers[input_index];
    let limit = end_index.unwrap_or(markers.len());
    let output_marker = markers[input_index + 1..limit]
        .iter()
        .find(|marker| marker.kind == MarkerKind::OutputStart);
    let end = end_index
        .map(|index| markers[index].start)
        .unwrap_or(bytes.len());
    let exit_code = end_index.and_then(|index| markers[index].exit_code);
    let first_line = first_line_end(bytes, input.end);
    let output_start = output_marker
        .map(|marker| marker.end)
        .or(first_line)
        .unwrap_or(input.end);
    let command_end = output_marker
        .map(|marker| marker.start)
        .or_else(|| first_line.map(|end| end.saturating_sub(1)))
        .unwrap_or(output_start);
    let command = (command_end > input.end)
        .then(|| plain_text(&bytes[input.end..command_end]))
        .filter(|text| !text.is_empty());
    CommandOutput {
        start: output_start,
        end,
        exit_code,
        command,
        completed: end_index.is_some(),
    }
}

fn plain_text(bytes: &[u8]) -> String {
    let mut out = Vec::with_capacity(bytes.len());
    let mut index = 0;
    while index < bytes.len() {
        match bytes[index] {
            0x1b => {
                index += 1;
                if index >= bytes.len() {
                    break;
                }
                match bytes[index] {
                    b'[' => {
                        index += 1;
                        while index < bytes.len() {
                            let byte = bytes[index];
                            index += 1;
                            if (0x40..=0x7e).contains(&byte) {
                                break;
                            }
                        }
                    }
                    b']' => {
                        index += 1;
                        while index < bytes.len() {
                            if bytes[index] == 0x07 {
                                index += 1;
                                break;
                            }
                            if bytes[index] == 0x1b
                                && index + 1 < bytes.len()
                                && bytes[index + 1] == b'\\'
                            {
                                index += 2;
                                break;
                            }
                            index += 1;
                        }
                    }
                    _ => index += 1,
                }
            }
            byte if byte < 0x20 || byte == 0x7f => index += 1,
            byte => {
                out.push(byte);
                index += 1;
            }
        }
    }
    String::from_utf8_lossy(&out).trim().to_string()
}

fn first_line_end(bytes: &[u8], start: usize) -> Option<usize> {
    bytes[start..]
        .iter()
        .position(|byte| *byte == b'\n')
        .map(|offset| start + offset + 1)
}

/// Prepare a log tail for the parser.
///
/// A relay log is already terminal output: it contains carriage returns and
/// escape sequences, and must be fed unchanged. A plain text log has only
/// line feeds, which a terminal treats as "move down" without returning to
/// column zero. Insert the carriage return for those logs; otherwise every
/// line would start where the previous one ended.
pub fn prepare_log_tail(bytes: &[u8]) -> Vec<u8> {
    if bytes.iter().any(|byte| *byte == b'\r' || *byte == 0x1b) {
        return bytes.to_vec();
    }
    let mut out = Vec::with_capacity(bytes.len() + bytes.len() / 16);
    for &byte in bytes {
        if byte == b'\n' {
            out.push(b'\r');
        }
        out.push(byte);
    }
    out
}

fn read_tail(path: &Path, limit: u64) -> Option<Vec<u8>> {
    let mut file = fs::File::open(path).ok()?;
    let len = file.metadata().ok()?.len();
    let start = len.saturating_sub(limit);
    file.seek(SeekFrom::Start(start)).ok()?;
    let mut bytes = Vec::new();
    file.read_to_end(&mut bytes).ok()?;
    if start > 0 {
        let offset = bytes.iter().position(|byte| *byte == b'\n')?;
        bytes.drain(..=offset);
    }
    Some(bytes)
}

fn clean_lines(text: &str, max_lines: usize) -> Vec<String> {
    let mut lines: Vec<String> = text
        .split('\n')
        .map(|line| line.trim_end_matches('\r').trim_end().to_string())
        .filter(|line| !line.is_empty())
        .filter(|line| {
            !line.starts_with("Script started on ") && !line.starts_with("Script done on ")
        })
        .collect();
    if lines.len() > max_lines {
        lines.drain(..lines.len() - max_lines);
    }
    lines
}

fn relay_candidates(pid: i32) -> Vec<(i32, u32, PathBuf)> {
    let children = children_map();
    let mut queue = VecDeque::from([pid]);
    let mut seen = HashSet::new();
    seen.insert(pid);
    let mut candidates = Vec::new();
    while let Some(candidate) = queue.pop_front() {
        if is_relay(candidate) {
            if let Some(pts) = tty_pts(candidate) {
                if let Some(path) = relay_log_for_pts(pts) {
                    candidates.push((candidate, pts, path));
                }
            }
        }
        for child in children.get(&candidate).into_iter().flatten() {
            if seen.insert(*child) {
                queue.push_back(*child);
            }
        }
    }
    candidates
}

fn choose_candidate(
    candidates: &[(i32, u32, PathBuf)],
    hint: Option<&str>,
) -> Option<(i32, u32, PathBuf)> {
    if let Some(hint) = hint {
        for (relay, pts, path) in candidates {
            if log_titles(path).iter().any(|title| title == hint) {
                return Some((*relay, *pts, path.clone()));
            }
        }
    }
    candidates.first().cloned()
}

fn runtime_dir() -> PathBuf {
    std::env::var_os("XDG_RUNTIME_DIR")
        .map(PathBuf::from)
        .filter(|path| !path.as_os_str().is_empty() && path.is_absolute())
        .unwrap_or_else(std::env::temp_dir)
}

fn relay_log_for_pts(pts: u32) -> Option<PathBuf> {
    let dir = runtime_dir().join("ultrabolic").join("pty");
    let path = dir.join(format!("{pts}.log"));
    path.is_file().then_some(path)
}

fn title_hint() -> Option<String> {
    std::env::var("ULTRABOLIC_WIDGET_TITLE")
        .ok()
        .map(|title| title.trim().to_string())
        .filter(|title| !title.is_empty())
}

fn log_titles(path: &Path) -> Vec<String> {
    read_tail(path, TAIL_BYTES)
        .map(|bytes| osc_titles(&bytes))
        .unwrap_or_default()
}

/// If `pid` is a relay, return the foreground job on its inner pty.
///
/// A relay such as `script` owns the outer pty and runs the real shell on an
/// inner one. The card describes the shell's foreground job, not the relay.
pub fn unwrap_relay(mut pid: i32) -> i32 {
    for _ in 0..4 {
        if !is_relay(pid) {
            break;
        }
        let Some(inner) = relay_foreground(pid) else {
            break;
        };
        if inner == pid {
            break;
        }
        pid = inner;
    }
    pid
}

fn is_relay(pid: i32) -> bool {
    let comm = read_comm(pid);
    let command = read_cmdline(pid);
    comm == "script" || command.contains("ultrabolic-pty") || command.contains("ultrabolic/pty/")
}

fn relay_foreground(relay: i32) -> Option<i32> {
    let children = children_map();
    let mut queue = VecDeque::from([relay]);
    let mut seen = HashSet::new();
    seen.insert(relay);
    while let Some(parent) = queue.pop_front() {
        for child in children.get(&parent).into_iter().flatten() {
            if !seen.insert(*child) {
                continue;
            }
            if tty_pts(*child).is_none() {
                queue.push_back(*child);
                continue;
            }
            if let Some(tpgid) = tpgid(*child) {
                if tpgid > 0 && Path::new(&format!("/proc/{tpgid}")).exists() {
                    return Some(tpgid);
                }
            }
            return Some(*child);
        }
    }
    None
}

pub(crate) fn tpgid(pid: i32) -> Option<i32> {
    let text = fs::read_to_string(format!("/proc/{pid}/stat")).ok()?;
    let (_, rest) = text.rsplit_once(')')?;
    rest.split_whitespace().nth(5)?.parse().ok()
}

/// The pty number behind a process's standard descriptors.
pub fn tty_pts(pid: i32) -> Option<u32> {
    for fd in [0, 1, 2] {
        let Ok(path) = fs::read_link(format!("/proc/{pid}/fd/{fd}")) else {
            continue;
        };
        let text = path.to_string_lossy();
        let Some(number) = text.strip_prefix("/dev/pts/") else {
            continue;
        };
        if let Ok(pts) = number.parse() {
            return Some(pts);
        }
    }
    None
}

fn size_for_path(path: &Path) -> Option<(u16, u16)> {
    let pts = path.file_stem()?.to_str()?.parse().ok()?;
    terminal_size(pts)
}

fn terminal_size(pts: u32) -> Option<(u16, u16)> {
    let path = std::ffi::CString::new(format!("/dev/pts/{pts}")).ok()?;
    let fd = unsafe {
        libc::open(
            path.as_ptr(),
            libc::O_RDONLY | libc::O_NOCTTY | libc::O_CLOEXEC,
        )
    };
    if fd < 0 {
        return None;
    }
    let mut size: libc::winsize = unsafe { std::mem::zeroed() };
    let ok = unsafe { libc::ioctl(fd, libc::TIOCGWINSZ, &mut size) } == 0;
    unsafe { libc::close(fd) };
    (ok && size.ws_col > 0 && size.ws_row > 0).then_some((size.ws_col, size.ws_row))
}

pub(crate) fn children_map() -> HashMap<i32, Vec<i32>> {
    let mut children: HashMap<i32, Vec<i32>> = HashMap::new();
    let Ok(entries) = fs::read_dir("/proc") else {
        return children;
    };
    for entry in entries.flatten() {
        let Ok(pid) = entry.file_name().to_string_lossy().parse::<i32>() else {
            continue;
        };
        let Some(parent) = parent_pid(pid) else {
            continue;
        };
        children.entry(parent).or_default().push(pid);
    }
    children
}

pub(crate) fn parent_pid(pid: i32) -> Option<i32> {
    let text = fs::read_to_string(format!("/proc/{pid}/stat")).ok()?;
    let (_, rest) = text.rsplit_once(')')?;
    rest.split_whitespace().nth(1)?.parse().ok()
}

pub(crate) fn read_comm(pid: i32) -> String {
    fs::read_to_string(format!("/proc/{pid}/comm"))
        .map(|text| text.trim().to_string())
        .unwrap_or_default()
}

pub(crate) fn read_cmdline(pid: i32) -> String {
    fs::read(format!("/proc/{pid}/cmdline"))
        .map(|bytes| {
            bytes
                .split(|byte| *byte == 0)
                .filter(|part| !part.is_empty())
                .map(|part| String::from_utf8_lossy(part).to_string())
                .collect::<Vec<_>>()
                .join(" ")
        })
        .unwrap_or_default()
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn plain_text_logs_get_carriage_returns() {
        assert_eq!(prepare_log_tail(b"a\nb\n"), b"a\r\nb\r\n");
        assert_eq!(prepare_log_tail(b"a\r\nb\n"), b"a\r\nb\n");
    }

    #[test]
    fn reads_titles_from_osc_zero_and_two() {
        let titles = osc_titles(b"\x1b]0;first\x07\x1b]2;second\x1b\\");
        assert_eq!(titles, ["first", "second"]);
    }

    #[test]
    fn title_hint_selects_the_matching_log() {
        let dir =
            std::env::temp_dir().join(format!("terminal-capture-title-{}", std::process::id()));
        fs::create_dir_all(&dir).unwrap();
        let first = dir.join("first.log");
        let second = dir.join("second.log");
        fs::write(&first, b"\x1b]0;first window\x07hello\r\n").unwrap();
        fs::write(&second, b"\x1b]0;second window\x07hello\r\n").unwrap();
        let candidates = vec![(1, 10, first), (2, 11, second)];
        assert_eq!(
            choose_candidate(&candidates, Some("second window"))
                .expect("match")
                .0,
            2
        );
        assert_eq!(
            choose_candidate(&candidates, Some("missing"))
                .expect("fallback")
                .0,
            1
        );
        assert_eq!(choose_candidate(&candidates, None).expect("first").0, 1);
        let _ = fs::remove_dir_all(dir);
    }

    #[test]
    fn drops_script_wrapper_and_blank_lines() {
        let text = "Script started on now\r\n\r\nhello  \r\nworld\r\nScript done on now\r\n";
        assert_eq!(clean_lines(text, 5), ["hello", "world"]);
        assert_eq!(clean_lines(text, 1), ["world"]);
    }

    #[cfg(has_ghostty_vt)]
    #[test]
    fn parses_styles_and_carriage_return_overwrites() {
        let mut terminal = Terminal::new(40, 6).expect("terminal");
        terminal.write(b"\x1b[31mred\x1b[0m\r\nsecond\r\nprogress 10%\rprogress 83%\r\n");
        assert_eq!(
            terminal.recent_lines(3, 100),
            ["red", "second", "progress 83%"]
        );
        assert_eq!(terminal.recent_lines(1, 100), ["progress 83%"]);
    }

    #[cfg(has_ghostty_vt)]
    #[test]
    fn parses_plain_line_feeds() {
        let mut terminal = Terminal::new(40, 6).expect("terminal");
        terminal.write(&prepare_log_tail(b"one\ntwo\nthree\n"));
        assert_eq!(terminal.recent_lines(2, 100), ["two", "three"]);
    }

    #[cfg(has_ghostty_vt)]
    #[test]
    fn api_text_without_markers_has_no_status() {
        let capture = build_capture(b"one\ntwo\n", 40, 6, CaptureMeta::default());
        assert_eq!(capture.lines, ["one", "two"]);
        assert_eq!(capture.exit_code, None);
        assert_eq!(capture.command, None);
        assert!(!capture.completed);
    }

    #[cfg(has_ghostty_vt)]
    #[test]
    fn reads_the_tail_of_a_relay_log() {
        let dir = std::env::temp_dir().join(format!("terminal-capture-{}", std::process::id()));
        fs::create_dir_all(&dir).unwrap();
        let log = dir.join("relay.log");
        fs::write(
            &log,
            "Script started on now\r\nhello\r\nworld\r\nScript done on now\r\n",
        )
        .unwrap();
        assert_eq!(recent_output_path(&log), ["hello", "world"]);
        let _ = fs::remove_dir_all(dir);
    }

    #[cfg(has_ghostty_vt)]
    fn capture_bytes(name: &str, bytes: &[u8]) -> Capture {
        let dir =
            std::env::temp_dir().join(format!("terminal-capture-{name}-{}", std::process::id()));
        fs::create_dir_all(&dir).unwrap();
        let log = dir.join("relay.log");
        fs::write(&log, bytes).unwrap();
        let capture = capture_path(&log).expect("capture");
        let _ = fs::remove_dir_all(dir);
        capture
    }

    #[cfg(has_ghostty_vt)]
    #[test]
    fn osc133_keeps_only_command_output() {
        let capture = capture_bytes(
            "osc133-b",
            b"\x1b]133;A\x07$ \x1b]133;B\x07printf hi\r\n\x1b]133;C\x07hi\r\nthere\r\n\x1b]133;D;3\x07\x1b]133;A\x07$ ",
        );
        assert_eq!(capture.lines, ["hi", "there"]);
        assert_eq!(capture.exit_code, Some(3));
        assert_eq!(capture.command.as_deref(), Some("printf hi"));
        assert!(capture.completed);
    }

    #[cfg(has_ghostty_vt)]
    #[test]
    fn osc133_prefers_the_output_start_marker() {
        let capture = capture_bytes(
            "osc133-c",
            b"\x1b]133;A\x07$ \x1b]133;B\x07printf hi\r\n\x1b]133;C\x07one\r\ntwo\r\n\x1b]133;D;0\x07",
        );
        assert_eq!(capture.lines, ["one", "two"]);
        assert_eq!(capture.exit_code, Some(0));
        assert_eq!(capture.command.as_deref(), Some("printf hi"));
        assert!(capture.completed);
    }

    #[cfg(has_ghostty_vt)]
    #[test]
    fn osc133_without_an_end_marker_is_a_running_command() {
        let capture = capture_bytes(
            "osc133-running",
            b"\x1b]133;A\x07$ \x1b]133;B\x07printf hi\r\npartial\r\n",
        );
        assert_eq!(capture.lines, ["partial"]);
        assert_eq!(capture.progress_lines, ["partial"]);
        assert_eq!(capture.exit_code, None);
        assert_eq!(capture.command.as_deref(), Some("printf hi"));
        assert!(!capture.completed);
    }

    #[cfg(has_ghostty_vt)]
    #[test]
    fn progress_ignores_previous_command_output() {
        let capture = capture_bytes(
            "osc133-stale-progress",
            b"\x1b]133;A\x07$ \x1b]133;B\x07printf '22%'\r\n\x1b]133;C\x0722%\r\n\x1b]133;D;0\x07\x1b]133;A\x07$ \x1b]133;B\x07sleep 30\r\n",
        );
        assert!(capture.progress_lines.is_empty());
        assert_eq!(capture.command.as_deref(), Some("sleep 30"));
        assert!(!capture.completed);
    }

    #[cfg(has_ghostty_vt)]
    #[test]
    fn osc133_ignores_a_command_end_without_output_start() {
        let capture = capture_bytes(
            "osc133-empty-command",
            b"\x1b]133;A\x07$ \x1b]133;B\x07echo old\r\n\x1b]133;C\x07old\r\n\x1b]133;D;0\x07\x1b]133;A\x07$ \x1b]133;B\x07\r\n\x1b]133;D;0\x07\x1b]133;A\x07$ ",
        );
        assert_eq!(capture.command.as_deref(), Some("echo old"));
        assert_eq!(capture.exit_code, Some(0));
        assert!(capture.completed);
        assert_eq!(capture.lines, ["old"]);
    }

    #[cfg(has_ghostty_vt)]
    #[test]
    fn osc133_typing_keeps_the_previous_command() {
        let capture = capture_bytes(
            "osc133-typing",
            b"\x1b]133;A\x07$ \x1b]133;B\x07false\r\n\x1b]133;C\x07\x1b]133;D;1\x07\x1b]133;A\x07$ \x1b]133;B\x07ec",
        );
        assert!(capture.lines.is_empty());
        assert_eq!(capture.exit_code, Some(1));
        assert_eq!(capture.command.as_deref(), Some("false"));
        assert!(capture.completed);
    }
}
