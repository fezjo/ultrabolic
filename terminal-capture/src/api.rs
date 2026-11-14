//! Read existing terminal sessions through kitty, WezTerm, and tmux APIs.

use crate::{
    build_capture, children_map, parent_pid, read_cmdline, read_comm, tpgid, Capture, CaptureMeta,
    DEFAULT_COLS, DEFAULT_ROWS,
};
use serde_json::Value;
use std::collections::{HashMap, HashSet, VecDeque};
use std::ffi::CString;
use std::fs;
use std::io::Read;
use std::os::unix::ffi::OsStrExt;
use std::os::unix::process::CommandExt;
use std::path::{Path, PathBuf};
use std::process::{Command, Output, Stdio};
use std::sync::{Mutex, OnceLock};
use std::time::{Duration, Instant};

const CACHE_TTL: Duration = Duration::from_millis(500);
const API_TIMEOUT: Duration = Duration::from_secs(1);
const API_TEXT_LIMIT: usize = 256 * 1024;
const TMUX_SCROLLBACK: &str = "-200";
const RELATED_LIMIT: usize = 512;

#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash)]
enum Source {
    Kitty,
    WezTerm,
    Tmux,
}

#[derive(Debug, Clone, PartialEq, Eq, Hash)]
struct CacheKey {
    pid: i32,
    title: Option<String>,
    source: Source,
}

#[derive(Clone)]
struct Cached {
    at: Instant,
    value: Option<ApiCapture>,
}

fn cache() -> &'static Mutex<HashMap<CacheKey, Cached>> {
    static CACHE: OnceLock<Mutex<HashMap<CacheKey, Cached>>> = OnceLock::new();
    CACHE.get_or_init(|| Mutex::new(HashMap::new()))
}

fn cached(
    pid: i32,
    title: Option<String>,
    source: Source,
    read: impl FnOnce() -> Option<ApiCapture>,
) -> Option<ApiCapture> {
    let key = CacheKey { pid, title, source };
    if let Ok(mut cache) = cache().lock() {
        if let Some(entry) = cache.get_mut(&key) {
            if entry.at.elapsed() < CACHE_TTL {
                entry.at = Instant::now();
                return entry.value.clone();
            }
        }
    }
    let value = read();
    if let Ok(mut cache) = cache().lock() {
        cache.insert(
            key,
            Cached {
                at: Instant::now(),
                value: value.clone(),
            },
        );
    }
    value
}

#[derive(Clone)]
struct ApiCapture {
    raw: Vec<u8>,
    cols: u16,
    rows: u16,
    foreground_pid: Option<i32>,
    process: Option<String>,
    command_line: Option<String>,
    cwd: Option<PathBuf>,
    tty: Option<PathBuf>,
}

impl ApiCapture {
    fn into_capture(self) -> Capture {
        build_capture(
            &self.raw,
            self.cols,
            self.rows,
            CaptureMeta {
                foreground_pid: self.foreground_pid,
                process: self.process,
                command_line: self.command_line,
                cwd: self.cwd,
                tty: self.tty,
                log: None,
            },
        )
    }
}

pub(crate) fn capture(pid: i32, title: Option<String>) -> Option<Capture> {
    let (kitty, wezterm) = match detect_family(pid) {
        Some(Family::Kitty(kitty_pid)) => (
            cached(pid, title.clone(), Source::Kitty, || {
                kitty_capture(kitty_pid, title.as_deref())
            }),
            None,
        ),
        Some(Family::WezTerm(wezterm_pid)) => (
            None,
            cached(pid, title.clone(), Source::WezTerm, || {
                wezterm_capture(wezterm_pid, title.as_deref())
            }),
        ),
        None => (None, None),
    };
    let target_tty = kitty
        .as_ref()
        .and_then(|capture| capture.tty.clone())
        .or_else(|| wezterm.as_ref().and_then(|capture| capture.tty.clone()));
    if let Some(tmux) = cached(pid, title.clone(), Source::Tmux, || {
        tmux_capture(pid, target_tty.as_deref())
    }) {
        return Some(tmux.into_capture());
    }
    kitty.or(wezterm).map(ApiCapture::into_capture)
}

#[derive(Clone, Copy)]
enum Family {
    Kitty(i32),
    WezTerm(i32),
}

fn detect_family(pid: i32) -> Option<Family> {
    for candidate in family_pids(pid) {
        if is_kitty_process(candidate) {
            return Some(Family::Kitty(candidate));
        }
        if is_wezterm_process(candidate) {
            return Some(Family::WezTerm(candidate));
        }
    }
    None
}

fn family_pids(pid: i32) -> Vec<i32> {
    let mut result = vec![pid];
    let mut current = pid;
    for _ in 0..8 {
        let Some(parent) = parent_pid(current) else {
            break;
        };
        if parent <= 1 || result.contains(&parent) {
            break;
        }
        result.push(parent);
        current = parent;
    }
    result
}

fn tree_pids(pid: i32) -> Vec<i32> {
    let mut result = vec![pid];
    result.extend(descendant_pids(pid, &HashSet::from([pid])));
    result
}

fn descendant_pids(pid: i32, seen: &HashSet<i32>) -> Vec<i32> {
    let children = children_map();
    let mut seen = seen.clone();
    let mut result = Vec::new();
    let mut queue = VecDeque::from([pid]);
    while let Some(parent) = queue.pop_front() {
        for child in children.get(&parent).into_iter().flatten() {
            if seen.insert(*child) {
                result.push(*child);
                queue.push_back(*child);
                if result.len() >= RELATED_LIMIT {
                    return result;
                }
            }
        }
    }
    result
}

fn is_kitty_process(pid: i32) -> bool {
    read_comm(pid) == "kitty" || command_program(pid) == "kitty"
}

fn is_wezterm_process(pid: i32) -> bool {
    let comm = read_comm(pid);
    let program = command_program(pid);
    comm.starts_with("wezterm") || program.starts_with("wezterm")
}

fn is_tmux_client_process(pid: i32) -> bool {
    let comm = read_comm(pid);
    comm == "tmux" || command_program(pid) == "tmux"
}

fn command_program(pid: i32) -> String {
    read_cmdline(pid)
        .split_whitespace()
        .next()
        .map(basename)
        .unwrap_or_default()
}

fn basename(path: &str) -> String {
    Path::new(path)
        .file_name()
        .map(|name| name.to_string_lossy().to_string())
        .unwrap_or_else(|| path.to_string())
}

fn run(program: &str, args: &[String], env: Option<(&str, &str)>) -> Option<Output> {
    let mut command = Command::new(program);
    command
        .args(args)
        .stdin(Stdio::null())
        .stdout(Stdio::piped())
        .stderr(Stdio::piped())
        .process_group(0);
    if let Some((key, value)) = env {
        command.env(key, value);
    }
    let mut child = command.spawn().ok()?;
    let child_pid = child.id() as i32;
    let stdout = child.stdout.take()?;
    let stderr = child.stderr.take()?;
    let mut stdout_reader = Some(std::thread::spawn(move || read_all(stdout)));
    let mut stderr_reader = Some(std::thread::spawn(move || read_all(stderr)));
    let mut status = None;
    let mut stdout = None;
    let mut stderr = None;
    let deadline = Instant::now() + API_TIMEOUT;
    loop {
        if status.is_none() {
            match child.try_wait() {
                Ok(value) => status = value,
                Err(_) => break,
            }
        }
        if stdout.is_none()
            && stdout_reader
                .as_ref()
                .is_some_and(|reader| reader.is_finished())
        {
            stdout = stdout_reader.take().and_then(|reader| reader.join().ok());
        }
        if stderr.is_none()
            && stderr_reader
                .as_ref()
                .is_some_and(|reader| reader.is_finished())
        {
            stderr = stderr_reader.take().and_then(|reader| reader.join().ok());
        }
        if status.is_some() && stdout.is_some() && stderr.is_some() {
            break;
        }
        if Instant::now() >= deadline {
            break;
        }
        std::thread::sleep(Duration::from_millis(5));
    }
    if status.is_none() || stdout.is_none() || stderr.is_none() {
        unsafe {
            libc::kill(-child_pid, libc::SIGKILL);
        }
        let _ = child.kill();
        let _ = child.wait();
        if let Some(reader) = stdout_reader.take() {
            let _ = reader.join();
        }
        if let Some(reader) = stderr_reader.take() {
            let _ = reader.join();
        }
        return None;
    }
    let status = status?;
    let stdout = stdout?;
    let stderr = stderr?;
    status.success().then_some(Output {
        status,
        stdout,
        stderr,
    })
}

fn read_all(mut reader: impl Read) -> Vec<u8> {
    let mut data = Vec::new();
    let _ = reader.read_to_end(&mut data);
    data
}

fn truncate_api_text(mut text: Vec<u8>) -> Vec<u8> {
    if text.len() <= API_TEXT_LIMIT {
        return text;
    }
    text.drain(..text.len() - API_TEXT_LIMIT);
    if let Some(offset) = text.iter().position(|byte| *byte == b'\n') {
        text.drain(..=offset);
    }
    text
}

fn stdout_text(output: &Output) -> String {
    String::from_utf8_lossy(&output.stdout).to_string()
}

fn tty_path(pid: i32) -> Option<PathBuf> {
    for fd in [0, 1, 2] {
        let Ok(path) = fs::read_link(format!("/proc/{pid}/fd/{fd}")) else {
            continue;
        };
        if path.to_string_lossy().starts_with("/dev/pts/") {
            return Some(path);
        }
    }
    None
}

fn tty_foreground_pid(tty: &Path, related: &[i32]) -> Option<i32> {
    let path = CString::new(tty.as_os_str().as_bytes()).ok()?;
    let fd = unsafe {
        libc::open(
            path.as_ptr(),
            libc::O_RDONLY | libc::O_NOCTTY | libc::O_CLOEXEC,
        )
    };
    if fd >= 0 {
        let pgrp = unsafe { libc::tcgetpgrp(fd) };
        unsafe {
            libc::close(fd);
        }
        if pgrp > 0 && Path::new(&format!("/proc/{pgrp}")).exists() {
            return Some(pgrp);
        }
    }
    for pid in related {
        if tty_path(*pid).as_deref() != Some(tty) {
            continue;
        }
        let foreground = tpgid(*pid).unwrap_or(0);
        if foreground > 0 && Path::new(&format!("/proc/{foreground}")).exists() {
            return Some(foreground);
        }
        return Some(*pid);
    }
    None
}

fn read_cwd(pid: i32) -> Option<PathBuf> {
    fs::read_link(format!("/proc/{pid}/cwd")).ok()
}

fn process_env_value(pid: i32, key: &str) -> Option<String> {
    let data = fs::read(format!("/proc/{pid}/environ")).ok()?;
    for entry in data.split(|byte| *byte == 0) {
        let Some(rest) = entry.strip_prefix(key.as_bytes()) else {
            continue;
        };
        if let Some(value) = rest.strip_prefix(b"=") {
            return Some(String::from_utf8_lossy(value).to_string());
        }
    }
    None
}

fn env_from_related(related: &[i32], key: &str) -> Option<String> {
    related.iter().find_map(|pid| process_env_value(*pid, key))
}

fn kitty_addresses(kitty_pid: i32, tree: &[i32]) -> Vec<String> {
    let mut addresses = Vec::new();
    if let Some(value) = listen_on_argument(kitty_pid) {
        if value.starts_with("unix:") && !addresses.contains(&value) {
            addresses.push(value);
        }
    }
    for path in socket_paths(kitty_pid) {
        if path.to_ascii_lowercase().contains("kitty") {
            let address = format!("unix:{path}");
            if !addresses.contains(&address) {
                addresses.push(address);
            }
        }
    }
    for pid in tree {
        if let Some(value) = process_env_value(*pid, "KITTY_LISTEN_ON") {
            if value.starts_with("unix:") && !addresses.contains(&value) {
                addresses.push(value);
            }
        }
    }
    addresses
}

fn listen_on_argument(pid: i32) -> Option<String> {
    let command = read_cmdline(pid);
    let mut parts = command.split_whitespace();
    while let Some(part) = parts.next() {
        if part == "--listen-on" {
            return parts.next().map(str::to_string);
        }
        if let Some(value) = part.strip_prefix("--listen-on=") {
            return Some(value.to_string());
        }
    }
    None
}

fn socket_paths(pid: i32) -> Vec<String> {
    let mut inodes = HashSet::new();
    let Ok(entries) = fs::read_dir(format!("/proc/{pid}/fd")) else {
        return Vec::new();
    };
    for entry in entries.flatten() {
        let Ok(target) = fs::read_link(entry.path()) else {
            continue;
        };
        let text = target.to_string_lossy();
        if let Some(inode) = text
            .strip_prefix("socket:[")
            .and_then(|rest| rest.strip_suffix(']'))
        {
            inodes.insert(inode.to_string());
        }
    }
    if inodes.is_empty() {
        return Vec::new();
    }
    let Ok(table) = fs::read_to_string("/proc/net/unix") else {
        return Vec::new();
    };
    let mut paths = Vec::new();
    for line in table.lines().skip(1) {
        let fields: Vec<&str> = line.split_whitespace().collect();
        if fields.len() < 8 {
            continue;
        }
        if inodes.contains(fields[6]) && !paths.iter().any(|path| path == fields[7]) {
            paths.push(fields[7].to_string());
        }
    }
    paths
}

#[derive(Debug, Clone, PartialEq, Eq)]
struct KittyProcess {
    pid: i32,
    cmdline: Option<Vec<String>>,
    cwd: Option<String>,
}

#[derive(Debug, Clone, PartialEq, Eq)]
struct KittyWindow {
    window_id: i64,
    os_title: Option<String>,
    tab_title: Option<String>,
    window_title: Option<String>,
    focused: bool,
    active: bool,
    pid: i32,
    cwd: Option<String>,
    cmdline: Option<Vec<String>>,
    foreground_processes: Vec<KittyProcess>,
    cols: u16,
    rows: u16,
}

fn parse_kitty_list(text: &str) -> Option<Vec<KittyWindow>> {
    let root: Value = serde_json::from_str(text).ok()?;
    let os_windows = root.as_array()?;
    let mut windows = Vec::new();
    for os_window in os_windows {
        let os_focused = value_bool(os_window, "is_focused");
        let os_active = value_bool(os_window, "is_active");
        let os_title = value_str(os_window, "wm_name");
        for tab in value_array(os_window, "tabs") {
            let tab_focused = value_bool(tab, "is_focused");
            let tab_active = value_bool(tab, "is_active");
            let tab_title = value_str(tab, "title");
            for window in value_array(tab, "windows") {
                let window_id = value_i64(window, "id")?;
                let foreground_processes = value_array(window, "foreground_processes")
                    .iter()
                    .filter_map(|process| {
                        let pid = value_i64(process, "pid")?;
                        Some(KittyProcess {
                            pid: i32::try_from(pid).ok()?,
                            cmdline: value_strings(process, "cmdline"),
                            cwd: value_str(process, "cwd"),
                        })
                    })
                    .collect();
                windows.push(KittyWindow {
                    window_id,
                    os_title: os_title.clone(),
                    tab_title: tab_title.clone(),
                    window_title: value_str(window, "title"),
                    focused: os_focused || tab_focused || value_bool(window, "is_focused"),
                    active: os_active || tab_active || value_bool(window, "is_active"),
                    pid: value_i64(window, "pid")
                        .and_then(|pid| i32::try_from(pid).ok())
                        .unwrap_or(0),
                    cwd: value_str(window, "cwd"),
                    cmdline: value_strings(window, "cmdline"),
                    foreground_processes,
                    cols: value_u16(window, "columns").unwrap_or(DEFAULT_COLS),
                    rows: value_u16(window, "lines").unwrap_or(DEFAULT_ROWS),
                });
            }
        }
    }
    Some(windows)
}

fn select_kitty_window(windows: &[KittyWindow], title: Option<&str>) -> Option<usize> {
    if let Some(title) = title {
        if let Some(index) = windows.iter().position(|window| {
            window
                .window_title
                .as_deref()
                .is_some_and(|candidate| candidate.trim() == title)
        }) {
            return Some(index);
        }
        if let Some(index) = windows.iter().position(|window| {
            window
                .tab_title
                .as_deref()
                .is_some_and(|candidate| candidate.trim() == title)
        }) {
            return Some(index);
        }
        if let Some(index) = windows.iter().position(|window| {
            window
                .os_title
                .as_deref()
                .is_some_and(|candidate| candidate.trim() == title)
        }) {
            return Some(index);
        }
    }
    windows
        .iter()
        .position(|window| window.focused)
        .or_else(|| windows.iter().position(|window| window.active))
        .or_else(|| (!windows.is_empty()).then_some(0))
}

fn kitty_capture(kitty_pid: i32, title: Option<&str>) -> Option<ApiCapture> {
    let descendants = descendant_pids(kitty_pid, &HashSet::from([kitty_pid]));
    for address in kitty_addresses(kitty_pid, &descendants) {
        let base = vec![
            "@".to_string(),
            "--to".to_string(),
            address,
            "--use-password=never".to_string(),
        ];
        let mut list_args = base.clone();
        list_args.push("ls".to_string());
        let Some(list) = run("kitty", &list_args, None) else {
            continue;
        };
        let Some(windows) = parse_kitty_list(&stdout_text(&list)) else {
            continue;
        };
        let Some(index) = select_kitty_window(&windows, title) else {
            continue;
        };
        let window = &windows[index];
        let mut text_args = base;
        text_args.extend([
            "get-text".to_string(),
            "--match".to_string(),
            format!("id:{}", window.window_id),
            "--extent=screen".to_string(),
        ]);
        let Some(text) = run("kitty", &text_args, None) else {
            continue;
        };
        let foreground = window.foreground_processes.first();
        let command = foreground
            .and_then(|process| process.cmdline.as_ref())
            .or(window.cmdline.as_ref());
        let process = command
            .and_then(|arguments| arguments.first())
            .map(|program| basename(program))
            .filter(|program| !program.is_empty());
        let command_line = command
            .map(|arguments| arguments.join(" "))
            .filter(|command| !command.is_empty());
        let cwd = foreground
            .and_then(|process| process.cwd.clone())
            .or_else(|| window.cwd.clone())
            .map(PathBuf::from);
        return Some(ApiCapture {
            raw: truncate_api_text(text.stdout),
            cols: window.cols,
            rows: window.rows,
            foreground_pid: foreground
                .map(|process| process.pid)
                .or((window.pid > 0).then_some(window.pid)),
            process,
            command_line,
            cwd,
            tty: (window.pid > 0).then(|| tty_path(window.pid)).flatten(),
        });
    }
    None
}

#[derive(Debug, Clone, PartialEq, Eq)]
struct WezTermPane {
    pane_id: i64,
    pane_title: Option<String>,
    tab_title: Option<String>,
    window_title: Option<String>,
    active: bool,
    cwd: Option<PathBuf>,
    tty: Option<PathBuf>,
    cols: u16,
    rows: u16,
}

#[derive(Debug, Clone, PartialEq, Eq)]
struct WezTermClient {
    pid: Option<i32>,
    focused_pane_id: Option<i64>,
}

fn parse_wezterm_panes(text: &str) -> Option<Vec<WezTermPane>> {
    let root: Value = serde_json::from_str(text).ok()?;
    let panes = root.as_array()?;
    Some(
        panes
            .iter()
            .filter_map(|pane| {
                let pane_id = value_i64(pane, "pane_id")?;
                let cwd = value_str(pane, "cwd")
                    .or_else(|| value_str(pane, "working_dir"))
                    .and_then(|value| file_uri_path(&value));
                let tty = value_str(pane, "tty_name").map(PathBuf::from);
                Some(WezTermPane {
                    pane_id,
                    pane_title: value_str(pane, "title"),
                    tab_title: value_str(pane, "tab_title"),
                    window_title: value_str(pane, "window_title"),
                    active: value_bool(pane, "is_active") || value_bool(pane, "is_active_pane"),
                    cwd,
                    tty,
                    cols: value_u16(pane, "cols")
                        .or_else(|| value_u16(value_get(pane, "size"), "cols"))
                        .unwrap_or(DEFAULT_COLS),
                    rows: value_u16(pane, "rows")
                        .or_else(|| value_u16(value_get(pane, "size"), "rows"))
                        .unwrap_or(DEFAULT_ROWS),
                })
            })
            .collect(),
    )
}

fn parse_wezterm_clients(text: &str) -> Vec<WezTermClient> {
    let Ok(root) = serde_json::from_str::<Value>(text) else {
        return Vec::new();
    };
    let Some(clients) = root.as_array() else {
        return Vec::new();
    };
    clients
        .iter()
        .map(|client| WezTermClient {
            pid: value_i64(client, "pid").and_then(|pid| i32::try_from(pid).ok()),
            focused_pane_id: value_i64(client, "focused_pane_id"),
        })
        .collect()
}

fn select_wezterm_pane(
    panes: &[WezTermPane],
    clients: &[WezTermClient],
    related: &HashSet<i32>,
    title: Option<&str>,
) -> Option<usize> {
    if let Some(title) = title {
        if let Some(index) = panes.iter().position(|pane| {
            pane.pane_title
                .as_deref()
                .is_some_and(|candidate| candidate.trim() == title)
        }) {
            return Some(index);
        }
        if let Some(index) = panes.iter().position(|pane| {
            pane.tab_title
                .as_deref()
                .is_some_and(|candidate| candidate.trim() == title)
        }) {
            return Some(index);
        }
        if let Some(index) = panes.iter().position(|pane| {
            pane.window_title
                .as_deref()
                .is_some_and(|candidate| candidate.trim() == title)
        }) {
            return Some(index);
        }
    }
    let focused = clients
        .iter()
        .find(|client| client.pid.is_some_and(|pid| related.contains(&pid)))
        .and_then(|client| client.focused_pane_id);
    if let Some(pane_id) = focused {
        if let Some(index) = panes.iter().position(|pane| pane.pane_id == pane_id) {
            return Some(index);
        }
    }
    panes
        .iter()
        .position(|pane| pane.active)
        .or_else(|| (!panes.is_empty()).then_some(0))
}

fn wezterm_capture(wezterm_pid: i32, title: Option<&str>) -> Option<ApiCapture> {
    let descendants = descendant_pids(wezterm_pid, &HashSet::from([wezterm_pid]));
    let tree = tree_pids(wezterm_pid);
    let socket = env_from_related(&descendants, "WEZTERM_UNIX_SOCKET");
    let env = socket
        .as_deref()
        .map(|socket| ("WEZTERM_UNIX_SOCKET", socket));
    let list = run(
        "wezterm",
        &[
            "cli".to_string(),
            "--no-auto-start".to_string(),
            "list".to_string(),
            "--format".to_string(),
            "json".to_string(),
        ],
        env,
    )?;
    let panes = parse_wezterm_panes(&stdout_text(&list))?;
    let clients = run(
        "wezterm",
        &[
            "cli".to_string(),
            "--no-auto-start".to_string(),
            "list-clients".to_string(),
            "--format".to_string(),
            "json".to_string(),
        ],
        env,
    )
    .map(|output| parse_wezterm_clients(&stdout_text(&output)))
    .unwrap_or_default();
    let family: HashSet<i32> = family_pids(wezterm_pid).into_iter().collect();
    let index = select_wezterm_pane(&panes, &clients, &family, title)?;
    let pane = &panes[index];
    let text = run(
        "wezterm",
        &[
            "cli".to_string(),
            "--no-auto-start".to_string(),
            "get-text".to_string(),
            "--pane-id".to_string(),
            pane.pane_id.to_string(),
            "--start-line=-200".to_string(),
        ],
        env,
    )?;
    let foreground_pid = pane
        .tty
        .as_deref()
        .and_then(|tty| tty_foreground_pid(tty, &tree));
    let process = foreground_pid
        .map(read_comm)
        .map(|comm| comm.trim().to_string())
        .filter(|comm| !comm.is_empty());
    let command_line = foreground_pid
        .map(read_cmdline)
        .filter(|command| !command.is_empty());
    let cwd = pane
        .cwd
        .clone()
        .or_else(|| foreground_pid.and_then(read_cwd));
    Some(ApiCapture {
        raw: truncate_api_text(text.stdout),
        cols: pane.cols,
        rows: pane.rows,
        foreground_pid,
        process,
        command_line,
        cwd,
        tty: pane.tty.clone(),
    })
}

#[derive(Debug, Clone, PartialEq, Eq)]
struct TmuxClient {
    pid: i32,
    tty: String,
    session: String,
}

#[derive(Debug, Clone, PartialEq, Eq)]
struct TmuxPane {
    id: String,
    pid: Option<i32>,
    command: String,
    cwd: Option<PathBuf>,
    tty: Option<PathBuf>,
    cols: u16,
    rows: u16,
}

fn parse_tmux_clients(text: &str) -> Vec<TmuxClient> {
    text.lines()
        .filter_map(|line| {
            let fields: Vec<&str> = line.split('\t').collect();
            let pid = fields.first()?.trim().parse().ok()?;
            let tty = fields
                .get(1)
                .copied()
                .unwrap_or_default()
                .trim()
                .to_string();
            let session = fields
                .get(2)
                .copied()
                .unwrap_or_default()
                .trim()
                .to_string();
            (!tty.is_empty()).then_some(TmuxClient { pid, tty, session })
        })
        .collect()
}

fn parse_tmux_pane(text: &str) -> Option<TmuxPane> {
    let line = text.lines().next()?;
    let fields: Vec<&str> = line.split('\t').collect();
    let id = fields.first()?.trim();
    if !id.starts_with('%') {
        return None;
    }
    let pid = fields
        .get(1)
        .and_then(|value| value.trim().parse().ok())
        .filter(|pid| *pid > 0);
    Some(TmuxPane {
        id: id.to_string(),
        pid,
        command: fields
            .get(2)
            .copied()
            .unwrap_or_default()
            .trim()
            .to_string(),
        cwd: fields
            .get(3)
            .map(|value| value.trim())
            .filter(|value| !value.is_empty())
            .map(PathBuf::from),
        tty: fields
            .get(4)
            .map(|value| value.trim())
            .filter(|value| !value.is_empty())
            .map(PathBuf::from),
        cols: fields
            .get(5)
            .and_then(|value| value.trim().parse().ok())
            .unwrap_or(DEFAULT_COLS),
        rows: fields
            .get(6)
            .and_then(|value| value.trim().parse().ok())
            .unwrap_or(DEFAULT_ROWS),
    })
}

fn default_tmux_socket() -> PathBuf {
    tmux_socket_dir()
        .join(format!("tmux-{}", unsafe { libc::getuid() }))
        .join("default")
}

fn tmux_socket_dir() -> PathBuf {
    std::env::var_os("TMUX_TMPDIR")
        .map(PathBuf::from)
        .filter(|path| !path.as_os_str().is_empty())
        .unwrap_or_else(|| PathBuf::from("/tmp"))
}

fn tmux_client_socket(pid: i32) -> Option<PathBuf> {
    if !is_tmux_client_process(pid) {
        return None;
    }
    let tmpdir = process_env_value(pid, "TMUX_TMPDIR").filter(|value| !value.is_empty());
    parse_tmux_client_socket(&read_cmdline(pid), tmpdir.as_deref())
}

fn parse_tmux_client_socket(command: &str, tmpdir: Option<&str>) -> Option<PathBuf> {
    let mut parts = command.split_whitespace();
    if basename(parts.next()?) != "tmux" {
        return None;
    }
    let mut name = None;
    while let Some(part) = parts.next() {
        if part == "--" || part == "-" || !part.starts_with('-') {
            break;
        }
        match part {
            "-S" => return parts.next().map(PathBuf::from),
            "-L" => name = parts.next(),
            "-c" | "-f" | "-T" => {
                parts.next();
            }
            _ => {
                if let Some(path) = part.strip_prefix("-S").filter(|path| !path.is_empty()) {
                    return Some(PathBuf::from(path));
                }
                if let Some(value) = part.strip_prefix("-L").filter(|value| !value.is_empty()) {
                    name = Some(value);
                }
            }
        }
    }
    name.map(|name| {
        tmpdir
            .map(PathBuf::from)
            .unwrap_or_else(tmux_socket_dir)
            .join(format!("tmux-{}", unsafe { libc::getuid() }))
            .join(name)
    })
}

fn select_tmux_client(
    clients: &[TmuxClient],
    related: &HashSet<i32>,
    target_tty: Option<&Path>,
) -> Option<usize> {
    if let Some(tty) = target_tty {
        let tty = tty.to_string_lossy();
        return clients.iter().position(|client| client.tty == tty);
    }
    clients
        .iter()
        .position(|client| related.contains(&client.pid))
}

fn tmux_capture(pid: i32, target_tty: Option<&Path>) -> Option<ApiCapture> {
    let tree = tree_pids(pid);
    let client_pids: Vec<i32> = tree
        .iter()
        .copied()
        .filter(|candidate| is_tmux_client_process(*candidate))
        .collect();
    let has_client_process = !client_pids.is_empty();
    if !has_client_process && target_tty.is_none() {
        return None;
    }
    let preferred_client = target_tty
        .and_then(|tty| {
            client_pids
                .iter()
                .copied()
                .find(|pid| tty_path(*pid).as_deref() == Some(tty))
        })
        .or_else(|| client_pids.first().copied());
    let socket = preferred_client.and_then(tmux_client_socket);
    let tmpdir = preferred_client
        .and_then(|pid| process_env_value(pid, "TMUX_TMPDIR"))
        .filter(|value| !value.is_empty());
    let env = tmpdir.as_deref().map(|value| ("TMUX_TMPDIR", value));
    if !has_client_process && socket.is_none() && !default_tmux_socket().exists() {
        return None;
    }
    let base: Vec<String> = socket
        .as_ref()
        .map(|socket| vec!["-S".to_string(), socket.display().to_string()])
        .unwrap_or_default();
    let mut list_args = base.clone();
    list_args.extend([
        "list-clients".to_string(),
        "-F".to_string(),
        "#{client_pid}\t#{client_tty}\t#{client_session}\t#{client_activity}".to_string(),
    ]);
    let list = run("tmux", &list_args, env)?;
    let clients = parse_tmux_clients(&stdout_text(&list));
    let related_set: HashSet<i32> = tree.iter().copied().collect();
    let index = select_tmux_client(&clients, &related_set, target_tty)?;
    let client = &clients[index];

    let mut info_args = base.clone();
    info_args.extend([
        "display-message".to_string(),
        "-p".to_string(),
        "-c".to_string(),
        client.tty.clone(),
        "#{pane_id}\t#{pane_pid}\t#{pane_current_command}\t#{pane_current_path}\t#{pane_tty}\t#{pane_width}\t#{pane_height}".to_string(),
    ]);
    let info = run("tmux", &info_args, env)?;
    let pane = parse_tmux_pane(&stdout_text(&info))?;

    let mut text_args = base;
    text_args.extend([
        "capture-pane".to_string(),
        "-p".to_string(),
        "-t".to_string(),
        pane.id.clone(),
        "-S".to_string(),
        TMUX_SCROLLBACK.to_string(),
    ]);
    let text = run("tmux", &text_args, env)?;

    let foreground_pid = pane.pid.map(|pane_pid| {
        let foreground = tpgid(pane_pid).unwrap_or(0);
        if foreground > 0 && Path::new(&format!("/proc/{foreground}")).exists() {
            foreground
        } else {
            pane_pid
        }
    });
    let process = (!pane.command.is_empty())
        .then(|| pane.command.clone())
        .or_else(|| foreground_pid.map(|pid| read_comm(pid).trim().to_string()))
        .filter(|command| !command.is_empty());
    let command_line = foreground_pid
        .map(read_cmdline)
        .filter(|command| !command.is_empty());
    let cwd = pane
        .cwd
        .clone()
        .or_else(|| foreground_pid.and_then(read_cwd));
    Some(ApiCapture {
        raw: truncate_api_text(text.stdout),
        cols: pane.cols,
        rows: pane.rows,
        foreground_pid,
        process,
        command_line,
        cwd,
        tty: pane.tty,
    })
}

fn file_uri_path(value: &str) -> Option<PathBuf> {
    if let Some(rest) = value.strip_prefix("file://") {
        let path = if rest.starts_with('/') {
            rest.to_string()
        } else {
            let slash = rest.find('/')?;
            rest[slash..].to_string()
        };
        return Some(PathBuf::from(path));
    }
    value.starts_with('/').then(|| PathBuf::from(value))
}

fn value_get<'a>(value: &'a Value, key: &str) -> &'a Value {
    value.get(key).unwrap_or(&Value::Null)
}

fn value_str(value: &Value, key: &str) -> Option<String> {
    value
        .get(key)?
        .as_str()
        .map(str::to_string)
        .filter(|text| !text.is_empty())
}

fn value_i64(value: &Value, key: &str) -> Option<i64> {
    value.get(key)?.as_i64()
}

fn value_u16(value: &Value, key: &str) -> Option<u16> {
    value
        .get(key)?
        .as_u64()
        .and_then(|number| u16::try_from(number).ok())
}

fn value_bool(value: &Value, key: &str) -> bool {
    value.get(key).and_then(Value::as_bool).unwrap_or(false)
}

fn value_array<'a>(value: &'a Value, key: &str) -> &'a [Value] {
    value
        .get(key)
        .and_then(Value::as_array)
        .map(Vec::as_slice)
        .unwrap_or(&[])
}

fn value_strings(value: &Value, key: &str) -> Option<Vec<String>> {
    let values = value.get(key)?.as_array()?;
    Some(
        values
            .iter()
            .filter_map(|value| value.as_str().map(str::to_string))
            .collect(),
    )
}

#[cfg(test)]
mod tests {
    use super::*;

    const KITTY_LIST: &str = r#"[
      {
        "id": 1,
        "is_focused": false,
        "is_active": true,
        "wm_name": "first os window",
        "tabs": [
          {
            "id": 10,
            "title": "first tab",
            "is_focused": false,
            "is_active": true,
            "windows": [
              {
                "id": 101,
                "title": "first shell",
                "is_focused": false,
                "is_active": true,
                "pid": 4001,
                "cwd": "/home/user/first",
                "cmdline": ["bash"],
                "columns": 100,
                "lines": 30,
                "foreground_processes": [{"pid": 4101, "cmdline": ["cargo", "build"], "cwd": "/home/user/first"}]
              }
            ]
          }
        ]
      },
      {
        "id": 2,
        "is_focused": true,
        "is_active": true,
        "wm_name": "second os window",
        "tabs": [
          {
            "id": 20,
            "title": "second tab",
            "is_focused": true,
            "is_active": true,
            "windows": [
              {
                "id": 201,
                "title": "second shell",
                "is_focused": true,
                "is_active": true,
                "pid": 4002,
                "cwd": "/home/user/second",
                "cmdline": ["zsh"],
                "columns": 80,
                "lines": 24,
                "foreground_processes": []
              }
            ]
          }
        ]
      }
    ]"#;

    const WEZTERM_LIST: &str = r#"[
      {
        "window_id": 0,
        "tab_id": 0,
        "pane_id": 0,
        "title": "first pane",
        "tab_title": "first tab",
        "window_title": "first window",
        "cwd": "file://host/home/user/first",
        "is_active": false,
        "tty_name": "/dev/pts/10",
        "size": {"rows": 30, "cols": 100}
      },
      {
        "window_id": 1,
        "tab_id": 1,
        "pane_id": 1,
        "title": "second pane",
        "tab_title": "second tab",
        "window_title": "second window",
        "cwd": "file:///home/user/second",
        "is_active": true,
        "tty_name": "/dev/pts/11",
        "size": {"rows": 24, "cols": 80}
      }
    ]"#;

    #[test]
    fn kitty_title_wins_over_focus() {
        let windows = parse_kitty_list(KITTY_LIST).expect("kitty list");
        assert_eq!(select_kitty_window(&windows, Some("first shell")), Some(0));
        assert_eq!(select_kitty_window(&windows, None), Some(1));
    }

    #[test]
    fn kitty_window_title_beats_a_shared_tab_title() {
        let windows = parse_kitty_list(
            r#"[
              {"id": 1, "wm_name": "kitty", "is_focused": true, "is_active": true, "tabs": [
                {"id": 1, "title": "second", "is_focused": true, "is_active": true, "windows": [
                  {"id": 1, "title": "first", "pid": 1},
                  {"id": 2, "title": "second", "pid": 2}
                ]}
              ]}
            ]"#,
        )
        .expect("kitty list");
        assert_eq!(select_kitty_window(&windows, Some("second")), Some(1));
    }

    #[test]
    fn kitty_parses_foreground_process_and_size() {
        let windows = parse_kitty_list(KITTY_LIST).expect("kitty list");
        let first = &windows[0];
        assert_eq!(first.window_id, 101);
        assert_eq!(first.cols, 100);
        assert_eq!(first.rows, 30);
        assert_eq!(
            first.foreground_processes[0].cmdline,
            Some(vec!["cargo".to_string(), "build".to_string()])
        );
    }

    #[test]
    fn wezterm_title_and_focus_select_the_pane() {
        let panes = parse_wezterm_panes(WEZTERM_LIST).expect("wezterm list");
        assert_eq!(
            select_wezterm_pane(&panes, &[], &HashSet::new(), Some("first pane")),
            Some(0)
        );
        assert_eq!(
            select_wezterm_pane(&panes, &[], &HashSet::new(), None),
            Some(1)
        );
        let clients = parse_wezterm_clients(r#"[{"pid": 77, "focused_pane_id": 0}]"#);
        assert_eq!(
            select_wezterm_pane(&panes, &clients, &HashSet::from([77]), None),
            Some(0)
        );
    }

    #[test]
    fn wezterm_pane_title_beats_a_shared_tab_title() {
        let panes = parse_wezterm_panes(
            r#"[
              {"pane_id": 0, "title": "first", "tab_title": "second", "window_title": "second"},
              {"pane_id": 1, "title": "second", "tab_title": "second", "window_title": "second"}
            ]"#,
        )
        .expect("wezterm list");
        assert_eq!(
            select_wezterm_pane(&panes, &[], &HashSet::new(), Some("second")),
            Some(1)
        );
    }

    #[test]
    fn wezterm_reads_sizes_and_file_uris() {
        let panes = parse_wezterm_panes(WEZTERM_LIST).expect("wezterm list");
        assert_eq!(panes[0].cwd.as_deref(), Some(Path::new("/home/user/first")));
        assert_eq!(panes[0].tty.as_deref(), Some(Path::new("/dev/pts/10")));
        assert_eq!((panes[0].cols, panes[0].rows), (100, 30));
    }

    #[test]
    fn tmux_clients_match_the_terminal_tty() {
        let clients =
            parse_tmux_clients("500\t/dev/pts/20\tmain\t123\n501\t/dev/pts/21\tother\t99\n");
        assert_eq!(clients.len(), 2);
        assert_eq!(
            select_tmux_client(
                &clients,
                &HashSet::from([500, 501]),
                Some(Path::new("/dev/pts/21"))
            ),
            Some(1)
        );
        assert_eq!(
            select_tmux_client(&clients, &HashSet::from([501]), None),
            Some(1)
        );
        assert_eq!(
            select_tmux_client(
                &clients,
                &HashSet::from([500, 501]),
                Some(Path::new("/dev/pts/99"))
            ),
            None
        );
    }

    #[test]
    fn tmux_socket_flags_are_read_only_from_tmux_commands() {
        assert_eq!(
            parse_tmux_client_socket("/usr/bin/tmux -S /tmp/custom attach", None),
            Some(PathBuf::from("/tmp/custom"))
        );
        assert_eq!(
            parse_tmux_client_socket("tmux -S/tmp/custom attach", None),
            Some(PathBuf::from("/tmp/custom"))
        );
        assert_eq!(
            parse_tmux_client_socket("tmux -L named new-session", Some("/run/user/1000")),
            Some(PathBuf::from(format!(
                "/run/user/1000/tmux-{}/named",
                unsafe { libc::getuid() }
            )))
        );
        assert_eq!(
            parse_tmux_client_socket("tmux -Lnamed new-session", None),
            Some(PathBuf::from(format!("/tmp/tmux-{}/named", unsafe {
                libc::getuid()
            })))
        );
        assert_eq!(
            parse_tmux_client_socket("ssh -L 8080:localhost:80 host", None),
            None
        );
        assert_eq!(parse_tmux_client_socket("tmux -L", None), None);
    }

    #[test]
    fn tmux_pane_info_keeps_process_fields() {
        let pane = parse_tmux_pane("%3\t700\tcargo\t/home/user/project\t/dev/pts/22\t120\t40\n")
            .expect("pane");
        assert_eq!(pane.id, "%3");
        assert_eq!(pane.pid, Some(700));
        assert_eq!(pane.command, "cargo");
        assert_eq!(pane.cwd.as_deref(), Some(Path::new("/home/user/project")));
        assert_eq!(pane.tty.as_deref(), Some(Path::new("/dev/pts/22")));
        assert_eq!((pane.cols, pane.rows), (120, 40));
    }

    #[test]
    fn rejects_non_pane_output() {
        assert!(parse_tmux_pane("no server running\n").is_none());
        assert!(parse_kitty_list("not json").is_none());
        assert!(parse_wezterm_panes("not json").is_none());
    }
}
