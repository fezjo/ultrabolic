use crate::git;
use crate::model::*;
use regex::Regex;
use serde::Deserialize;
use std::fs;
use std::path::{Path, PathBuf};
use std::sync::OnceLock;
use std::time::{SystemTime, UNIX_EPOCH};

#[derive(Debug, Clone, Default)]
pub struct Options {
    pub state: Option<PathBuf>,
    pub pid: Option<i32>,
    pub log: Option<PathBuf>,
    pub cwd: Option<PathBuf>,
    pub demo: Option<DemoKind>,
    pub dump: bool,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum DemoKind {
    Running,
    Editor,
    Ok,
    Fail,
}

impl DemoKind {
    pub fn parse(value: &str) -> Option<Self> {
        match value {
            "running" => Some(Self::Running),
            "editor" => Some(Self::Editor),
            "ok" => Some(Self::Ok),
            "fail" => Some(Self::Fail),
            _ => None,
        }
    }
}

pub struct Provider {
    options: Options,
}

impl Provider {
    pub fn new(options: Options) -> Self {
        Self { options }
    }

    pub fn snapshot(&self) -> ViewModel {
        if let Some(demo) = self.options.demo {
            return demo_view(demo);
        }
        if let Some(state) = self.options.state.as_deref() {
            if let Some(view) = load_state_view(state, &self.options) {
                return view;
            }
        }
        if let Some(pid) = self.options.pid {
            if let Some(view) = process_view(pid, &self.options) {
                return view;
            }
        }
        if let Some(cwd) = self.options.cwd.as_deref() {
            return ViewModel::Shell(shell_view_from_cwd(cwd, ShellKind::Other, ""));
        }
        ViewModel::Placeholder(PlaceholderView {
            message: "No terminal or job state".to_string(),
        })
    }
}

#[derive(Debug, Deserialize)]
struct RawState {
    id: Option<String>,
    command: Option<String>,
    pid: Option<i32>,
    state: Option<String>,
    started: Option<f64>,
    finished: Option<f64>,
    exit_code: Option<i32>,
    duration: Option<f64>,
    progress: Option<RawProgress>,
    output: Option<Vec<String>>,
    cwd: Option<String>,
}

#[derive(Debug, Deserialize)]
struct RawProgress {
    text: Option<String>,
    fraction: Option<f64>,
    percent: Option<f64>,
    value: Option<f64>,
    total: Option<f64>,
}

fn load_state_view(path: &Path, options: &Options) -> Option<ViewModel> {
    let text = fs::read_to_string(path).ok()?;
    let raw: RawState = serde_json::from_str(&text).ok()?;
    let state = raw.state.as_deref()?;
    let started = raw
        .started
        .filter(|value| value.is_finite() && *value >= 0.0)?;
    let pid = raw.pid.or(options.pid);
    let command = raw.command.unwrap_or_default();
    let id = raw.id.unwrap_or_default();
    let process = program_name(&command);
    let process = if process.is_empty() { id } else { process };
    let (job_state, exit_code) = match state {
        "running" => (JobState::Running, None),
        "exited" => (JobState::Exited, raw.exit_code),
        _ => return None,
    };
    let now = now();
    let elapsed = match job_state {
        JobState::Running => Some((now - started).max(0.0)),
        JobState::Exited => raw
            .duration
            .or_else(|| raw.finished.map(|finished| (finished - started).max(0.0))),
    };
    let capture = terminal_capture::capture(options.log.as_deref(), options.pid);
    let progress = raw.progress.and_then(progress_from_raw).or_else(|| {
        capture
            .as_ref()
            .and_then(|capture| lines_progress(&capture.progress_lines))
    });
    let state_cwd = raw.cwd.filter(|value| !value.is_empty()).map(PathBuf::from);
    // An exited PID may already belong to another process, so trust the cwd
    // the wrapper recorded instead of reading that PID's cwd. For a running
    // job, prefer the job's own cwd over the terminal's and the state file's.
    let cwd = match job_state {
        JobState::Exited => state_cwd.or_else(|| options.cwd.clone()),
        JobState::Running => raw
            .pid
            .and_then(read_cwd)
            .or(state_cwd)
            .or_else(|| options.pid.and_then(read_cwd))
            .or_else(|| options.cwd.clone()),
    };
    let output = raw.output.unwrap_or_default();
    let output = if output.is_empty() {
        capture
            .as_ref()
            .map(|capture| capture.lines.clone())
            .unwrap_or_default()
    } else {
        output
    };
    let exit_code = if job_state == JobState::Exited {
        exit_code.or_else(|| capture.as_ref().and_then(|capture| capture.exit_code))
    } else {
        None
    };
    if job_state == JobState::Running {
        if let Some(editor) =
            editor_view(&process, &command, cwd.as_deref(), started, output.clone())
        {
            return Some(ViewModel::Editor(editor));
        }
    }
    Some(ViewModel::Job(JobView {
        process,
        command: command.clone(),
        state: job_state,
        pid,
        started: Some(started),
        elapsed,
        exit_code,
        progress,
        details: details_for(&command, cwd.as_deref(), started),
        output,
    }))
}

fn progress_from_raw(raw: RawProgress) -> Option<Progress> {
    if let Some(fraction) = raw.fraction {
        let fraction = fraction.clamp(0.0, 1.0);
        let text = raw
            .text
            .unwrap_or_else(|| format!("{:.0}%", fraction * 100.0));
        return Some(Progress { text, fraction });
    }
    if let Some(percent) = raw.percent {
        let percent = percent.clamp(0.0, 100.0);
        return Some(Progress {
            text: format_percent(percent),
            fraction: percent / 100.0,
        });
    }
    match (raw.value, raw.total) {
        (Some(value), Some(total)) if total > 0.0 => Some(Progress {
            text: format!("{value:.0}/{total:.0}"),
            fraction: (value / total).clamp(0.0, 1.0),
        }),
        _ => raw.text.map(|text| Progress {
            text,
            fraction: 0.0,
        }),
    }
}

fn details_for(command: &str, cwd: Option<&Path>, started: f64) -> Details {
    let path = cwd.map(display_path).unwrap_or_default();
    let branch = cwd
        .and_then(git::detect)
        .and_then(|repo| repo.branch)
        .unwrap_or_default();
    Details {
        command: command.to_string(),
        path,
        branch,
        started: format_clock(started),
    }
}

fn process_view(pid: i32, options: &Options) -> Option<ViewModel> {
    let own_info = read_stat(pid)?;
    let (mut foreground, mut foreground_start) = foreground_pid(pid, own_info);
    let capture = terminal_capture::capture(options.log.as_deref(), options.pid);
    if let Some(api_pid) = capture.as_ref().and_then(|capture| capture.foreground_pid) {
        if api_pid != foreground {
            foreground = api_pid;
            foreground_start = read_stat(foreground).map(|info| info.starttime);
        }
    }
    let api_process = capture
        .as_ref()
        .and_then(|capture| capture.process.clone())
        .filter(|process| !process.is_empty());
    let api_cwd = capture.as_ref().and_then(|capture| capture.cwd.clone());
    let comm = api_process.clone().unwrap_or_else(|| read_comm(foreground));
    if let Some(shell) = ShellKind::from_comm(&comm) {
        let cwd = api_cwd
            .clone()
            .or_else(|| read_cwd(foreground))
            .or_else(|| options.cwd.clone())
            .unwrap_or_default();
        let branch = git::detect(&cwd)
            .and_then(|repo| repo.branch)
            .unwrap_or_default();
        return Some(ViewModel::Shell(shell_view_from_cwd_with_branch(
            &cwd, shell, &branch,
        )));
    }

    let command = capture
        .as_ref()
        .and_then(|capture| capture.command_line.clone())
        .filter(|command| !command.is_empty())
        .unwrap_or_else(|| read_cmdline(foreground));
    let process = {
        let name = api_process.unwrap_or_default();
        if !name.is_empty() {
            name
        } else {
            let name = program_name(&command);
            if name.is_empty() {
                comm
            } else {
                name
            }
        }
    };
    let started = foreground_start.and_then(start_epoch);
    let elapsed = started.map(|started| (now() - started).max(0.0));
    let cwd = api_cwd
        .or_else(|| read_cwd(foreground))
        .or_else(|| options.cwd.clone());
    let progress = capture
        .as_ref()
        .and_then(|capture| lines_progress(&capture.progress_lines));
    let output = capture
        .as_ref()
        .map(|capture| capture.lines.clone())
        .unwrap_or_default();
    if let Some(editor) = editor_view(
        &process,
        &command,
        cwd.as_deref(),
        started.unwrap_or_else(now),
        output.clone(),
    ) {
        return Some(ViewModel::Editor(editor));
    }
    Some(ViewModel::Job(JobView {
        process,
        command: command.clone(),
        state: JobState::Running,
        pid: Some(foreground),
        started,
        elapsed,
        exit_code: None,
        progress,
        details: details_for(&command, cwd.as_deref(), started.unwrap_or(now())),
        output,
    }))
}

/// Build an editor card when the foreground process is a known editor with a
/// file argument. Returns `None` for an editor with no file (an empty buffer
/// keeps the job card and its timer).
fn editor_view(
    process: &str,
    command: &str,
    cwd: Option<&Path>,
    started: f64,
    output: Vec<String>,
) -> Option<EditorView> {
    let editor = EditorKind::from_process(process)?;
    let file_path =
        editor_file_argument(editor, command).map(|argument| resolve_editor_path(&argument, cwd));
    let (file, directory) = match file_path {
        Some(path) => {
            let file = path
                .file_name()
                .map(|name| name.to_string_lossy().to_string())
                .filter(|name| !name.is_empty())
                .unwrap_or_else(|| display_path(&path));
            let directory = path.parent().map(display_path).unwrap_or_default();
            (file, directory)
        }
        None => (
            "untitled".to_string(),
            cwd.map(display_path).unwrap_or_default(),
        ),
    };
    let details = details_for(command, cwd, started);
    Some(EditorView {
        editor,
        process: process.to_string(),
        file,
        directory,
        branch: details.branch.clone(),
        details,
        output,
    })
}

/// The first argument that names a file, skipping editor options and `+cmd`
/// position arguments.
fn editor_file_argument(editor: EditorKind, command: &str) -> Option<String> {
    let mut args = command.split_whitespace().skip(1);
    while let Some(argument) = args.next() {
        if argument == "--" {
            return args.next().map(strip_line_suffix).map(str::to_string);
        }
        if argument == "--goto" {
            return args.next().map(strip_line_suffix).map(str::to_string);
        }
        if argument.starts_with('+') || argument.contains('"') || argument.contains('\'') {
            continue;
        }
        if argument.starts_with('-') {
            if editor_option_takes_value(editor, argument) {
                args.next();
            }
            continue;
        }
        return Some(strip_line_suffix(argument).to_string());
    }
    None
}

fn editor_option_takes_value(editor: EditorKind, argument: &str) -> bool {
    match editor {
        EditorKind::Vim | EditorKind::Neovim => matches!(
            argument,
            "-c" | "--cmd"
                | "-u"
                | "-U"
                | "-t"
                | "-S"
                | "-s"
                | "--startuptime"
                | "--servername"
                | "--remote-expr"
                | "--remote-send"
                | "--remote-tab"
                | "--remote"
        ),
        EditorKind::Helix => matches!(argument, "-c" | "--config"),
        EditorKind::Emacs => matches!(
            argument,
            "-l" | "--load" | "-f" | "--funcall" | "--eval" | "-T"
        ),
        EditorKind::Nano => matches!(
            argument,
            "-T" | "-Y" | "-E" | "-X" | "-r" | "-o" | "-Q" | "--operatingdir"
        ),
        EditorKind::Code => matches!(
            argument,
            "--user-data-dir" | "--extensions-dir" | "--locale" | "--log" | "--profile"
        ),
        EditorKind::Micro => matches!(argument, "-plugin" | "-options"),
    }
}

/// Strip a `file:line[:column]` suffix used by editors and `code --goto`.
fn strip_line_suffix(argument: &str) -> &str {
    if let Some((base, last)) = argument.rsplit_once(':') {
        if !last.is_empty() && last.chars().all(|c| c.is_ascii_digit()) {
            if let Some((head, middle)) = base.rsplit_once(':') {
                if !middle.is_empty() && middle.chars().all(|c| c.is_ascii_digit()) {
                    return head;
                }
            }
            return base;
        }
    }
    argument
}

fn resolve_editor_path(argument: &str, cwd: Option<&Path>) -> PathBuf {
    let path = Path::new(argument);
    if path.is_absolute() {
        path.to_path_buf()
    } else if let Some(cwd) = cwd {
        cwd.join(path)
    } else {
        path.to_path_buf()
    }
}

fn demo_view(kind: DemoKind) -> ViewModel {
    if let DemoKind::Editor = kind {
        let details = Details {
            command: "hx src/main.rs".to_string(),
            path: "~/src/ultrabolic".to_string(),
            branch: "feat/editor-card".to_string(),
            started: "07:51".to_string(),
        };
        return ViewModel::Editor(EditorView {
            editor: EditorKind::Helix,
            process: "hx".to_string(),
            file: "main.rs".to_string(),
            directory: "~/src/ultrabolic/src".to_string(),
            branch: "feat/editor-card".to_string(),
            details,
            output: Vec::new(),
        });
    }
    let now = now();
    let (process, command, state, exit_code, elapsed, progress) = match kind {
        DemoKind::Editor => unreachable!("handled above"),
        DemoKind::Running => (
            "cargo",
            "cargo build --release --all-features",
            JobState::Running,
            None,
            83.0,
            Some(Progress {
                text: "83%".to_string(),
                fraction: 0.83,
            }),
        ),
        DemoKind::Ok => (
            "rsync",
            "rsync -a --delete ~/src /run/media/backup",
            JobState::Exited,
            Some(0),
            247.0,
            None,
        ),
        DemoKind::Fail => (
            "cargo test",
            "cargo test --all-features",
            JobState::Exited,
            Some(101),
            193.0,
            None,
        ),
    };
    ViewModel::Job(JobView {
        process: process.to_string(),
        command: command.to_string(),
        state,
        pid: Some(4242),
        started: Some(now - elapsed),
        elapsed: Some(elapsed),
        exit_code,
        progress,
        details: Details {
            command: command.to_string(),
            path: "ultrabolic / ports/umbriel".to_string(),
            branch: "feat/widget-dark-band".to_string(),
            started: format_clock(now - elapsed),
        },
        output: vec![
            "Compiling ultrabolic v0.1.0".to_string(),
            "[############------] 83% 120/163".to_string(),
            "Finished dev [unoptimized + debuginfo]".to_string(),
        ],
    })
}

fn shell_view_from_cwd(cwd: &Path, shell: ShellKind, branch: &str) -> ShellView {
    let branch = git::detect(cwd)
        .and_then(|repo| repo.branch)
        .unwrap_or_else(|| branch.to_string());
    shell_view_from_cwd_with_branch(cwd, shell, &branch)
}

fn shell_view_from_cwd_with_branch(cwd: &Path, shell: ShellKind, branch: &str) -> ShellView {
    if let Some(repo) = git::detect(cwd) {
        let relative = cwd.strip_prefix(&repo.root).unwrap_or(Path::new(""));
        let parts: Vec<String> = relative
            .components()
            .map(|part| part.as_os_str().to_string_lossy().to_string())
            .filter(|part| !part.is_empty())
            .collect();
        let (path, path_full, big_path, path_first) = if parts.is_empty() {
            let parent = repo
                .root
                .parent()
                .map(display_path)
                .unwrap_or_else(|| "~".to_string());
            (parent.clone(), parent, format!("/{}", repo.name), true)
        } else {
            (
                shorten_parts(&parts, 2),
                parts.join("/"),
                format!("{}/", repo.name),
                false,
            )
        };
        return ShellView {
            shell,
            big: repo.name,
            big_path,
            path,
            path_full,
            path_first,
            branch: branch.to_string(),
            has_repo: true,
        };
    }

    let display = display_path(cwd);
    let parts: Vec<String> = display
        .split('/')
        .filter(|part| !part.is_empty())
        .map(ToOwned::to_owned)
        .collect();
    let big = parts.last().cloned().unwrap_or_else(|| "~".to_string());
    let parent: Vec<String> = if parts.len() > 1 {
        parts[..parts.len() - 1].to_vec()
    } else {
        vec!["~".to_string()]
    };
    ShellView {
        shell,
        big: big.clone(),
        big_path: format!("/{big}"),
        path: shorten_parts(&parent, 2),
        path_full: parent.join("/"),
        path_first: true,
        branch: branch.to_string(),
        has_repo: false,
    }
}

fn display_path(path: &Path) -> String {
    let text = path.to_string_lossy().to_string();
    if let Ok(home) = std::env::var("HOME") {
        if let Some(rest) = text.strip_prefix(&home) {
            return format!("~{rest}");
        }
    }
    text
}

fn now() -> f64 {
    SystemTime::now()
        .duration_since(UNIX_EPOCH)
        .map(|duration| duration.as_secs_f64())
        .unwrap_or(0.0)
}

fn format_percent(percent: f64) -> String {
    if (percent - percent.round()).abs() < 0.05 {
        format!("{:.0}%", percent)
    } else {
        format!("{percent:.1}%")
    }
}

#[derive(Debug, Clone)]
struct ProcInfo {
    pgrp: i32,
    tpgid: i32,
    starttime: u64,
}

fn read_stat(pid: i32) -> Option<ProcInfo> {
    let text = fs::read_to_string(format!("/proc/{pid}/stat")).ok()?;
    let (_, rest) = text.rsplit_once(')')?;
    let fields: Vec<&str> = rest.split_whitespace().collect();
    if fields.len() < 20 {
        return None;
    }
    Some(ProcInfo {
        pgrp: fields[2].parse().ok()?,
        tpgid: fields[5].parse().ok()?,
        starttime: fields[19].parse().ok()?,
    })
}

/// Direct children from the per-thread `children` files, without scanning all
/// of `/proc`.
fn child_pids(pid: i32) -> Vec<i32> {
    let mut children = Vec::new();
    let Ok(tasks) = fs::read_dir(format!("/proc/{pid}/task")) else {
        return children;
    };
    for task in tasks.flatten() {
        let Ok(text) = fs::read_to_string(task.path().join("children")) else {
            continue;
        };
        for token in text.split_whitespace() {
            if let Ok(child) = token.parse() {
                children.push(child);
            }
        }
    }
    children
}

fn targeted_descendants(pid: i32) -> Vec<i32> {
    let mut result = Vec::new();
    let mut queue = vec![pid];
    let mut seen = std::collections::HashSet::new();
    seen.insert(pid);
    while let Some(parent) = queue.pop() {
        for child in child_pids(parent) {
            if seen.insert(child) {
                result.push(child);
                queue.push(child);
            }
        }
    }
    result
}

fn tty_path(pid: i32) -> Option<String> {
    fs::read_link(format!("/proc/{pid}/fd/0"))
        .ok()
        .map(|path| path.to_string_lossy().to_string())
}

/// Resolve the terminal's foreground process and its start time without
/// building a table of every process on the system.
fn foreground_pid(pid: i32, own_info: ProcInfo) -> (i32, Option<u64>) {
    let mut tty_pid = None;
    for candidate in std::iter::once(pid).chain(targeted_descendants(pid)) {
        if let Some(path) = tty_path(candidate) {
            if path.starts_with("/dev/pts/") {
                tty_pid = Some(candidate);
                break;
            }
        }
    }
    let Some(tty_pid) = tty_pid else {
        return (pid, Some(own_info.starttime));
    };
    let tty_info = read_stat(tty_pid);
    let foreground = tty_info.as_ref().map(|info| info.tpgid).unwrap_or(0);
    if foreground > 0 {
        if let Some(info) = read_stat(foreground) {
            return (foreground, Some(info.starttime));
        }
        for child in targeted_descendants(tty_pid) {
            if let Some(info) = read_stat(child) {
                if info.pgrp == foreground {
                    return (child, Some(info.starttime));
                }
            }
        }
    }
    (tty_pid, tty_info.map(|info| info.starttime))
}

fn read_comm(pid: i32) -> String {
    fs::read_to_string(format!("/proc/{pid}/comm"))
        .map(|text| text.trim().to_string())
        .unwrap_or_default()
}

fn read_cmdline(pid: i32) -> String {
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

fn read_cwd(pid: i32) -> Option<PathBuf> {
    fs::read_link(format!("/proc/{pid}/cwd")).ok()
}

fn start_epoch(starttime: u64) -> Option<f64> {
    let uptime = fs::read_to_string("/proc/uptime")
        .ok()?
        .split_whitespace()
        .next()?
        .parse::<f64>()
        .ok()?;
    let clock = unsafe { libc::sysconf(libc::_SC_CLK_TCK) };
    if clock <= 0 {
        return None;
    }
    let started = starttime as f64 / clock as f64;
    Some(now() - (uptime - started).max(0.0))
}

fn progress_regex() -> &'static Regex {
    static REGEX: OnceLock<Regex> = OnceLock::new();
    REGEX.get_or_init(|| {
        Regex::new(r"(?i)(?:(\d{1,3}(?:\.\d+)?)\s*%|(\d+)\s*/\s*(\d+))").expect("progress regex")
    })
}

fn parse_progress(line: &str) -> Option<Progress> {
    let mut latest = None;
    for captures in progress_regex().captures_iter(line) {
        if let Some(percent) = captures.get(1) {
            let value = percent.as_str().parse::<f64>().ok()?;
            latest = Some(Progress {
                text: format_percent(value),
                fraction: (value / 100.0).clamp(0.0, 1.0),
            });
        } else if let (Some(done), Some(total)) = (captures.get(2), captures.get(3)) {
            let done = done.as_str().parse::<f64>().ok()?;
            let total = total.as_str().parse::<f64>().ok()?;
            if total > 0.0 {
                latest = Some(Progress {
                    text: format!("{done:.0}/{total:.0}"),
                    fraction: (done / total).clamp(0.0, 1.0),
                });
            }
        }
    }
    latest
}

fn lines_progress(lines: &[String]) -> Option<Progress> {
    lines.iter().rev().find_map(|line| parse_progress(line))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn parses_percent_and_ratio() {
        let percent = parse_progress("building [####----] 83% done").unwrap();
        assert_eq!(percent.text, "83%");
        assert!((percent.fraction - 0.83).abs() < 1e-9);

        let ratio = parse_progress("files 120/163").unwrap();
        assert_eq!(ratio.text, "120/163");
        assert!((ratio.fraction - 120.0 / 163.0).abs() < 1e-9);
    }

    #[test]
    fn uses_the_last_progress_match() {
        let progress = parse_progress("10% ... 45/50 ... 83%").unwrap();
        assert_eq!(progress.text, "83%");
    }

    #[test]
    fn demo_is_a_job_view() {
        let view = demo_view(DemoKind::Running);
        match view {
            ViewModel::Job(job) => {
                assert_eq!(job.process, "cargo");
                assert!(job.progress.is_some());
            }
            _ => panic!("expected a job view"),
        }
    }

    #[test]
    fn exited_state_keeps_the_wrapper_cwd_over_a_reused_pid() {
        let dir = std::env::temp_dir().join(format!("widget-core-cwd-{}", std::process::id()));
        std::fs::create_dir_all(&dir).unwrap();
        let state = dir.join("job.json");
        std::fs::write(
            &state,
            format!(
                r#"{{"id":"build","command":"cargo build","pid":{},"state":"exited","started":1000.0,"finished":1010.0,"exit_code":0,"duration":10.0,"cwd":"{}"}}"#,
                std::process::id(),
                dir.display()
            ),
        )
        .unwrap();
        let view = load_state_view(&state, &Options::default()).unwrap();
        let ViewModel::Job(job) = view else {
            panic!("expected a job view");
        };
        assert_eq!(job.details.path, display_path(&dir));
        let _ = std::fs::remove_dir_all(dir);
    }

    #[test]
    fn running_state_cwd_beats_the_terminal_pid_cwd() {
        let dir = std::env::temp_dir().join(format!("widget-core-run-cwd-{}", std::process::id()));
        std::fs::create_dir_all(&dir).unwrap();
        let state = dir.join("job.json");
        std::fs::write(
            &state,
            format!(
                r#"{{"id":"build","command":"sleep 5","state":"running","started":1000.0,"cwd":"{}"}}"#,
                dir.display()
            ),
        )
        .unwrap();
        let options = Options {
            pid: Some(std::process::id() as i32),
            ..Options::default()
        };
        let view = load_state_view(&state, &options).unwrap();
        let ViewModel::Job(job) = view else {
            panic!("expected a job view");
        };
        assert_eq!(job.details.path, display_path(&dir));
        let _ = std::fs::remove_dir_all(dir);
    }

    #[test]
    fn running_state_prefers_the_job_pid_cwd() {
        let dir = std::env::temp_dir().join(format!("widget-core-job-cwd-{}", std::process::id()));
        std::fs::create_dir_all(&dir).unwrap();
        let state = dir.join("job.json");
        std::fs::write(
            &state,
            format!(
                r#"{{"id":"build","command":"sleep 5","pid":{},"state":"running","started":1000.0,"cwd":"{}"}}"#,
                std::process::id(),
                dir.display()
            ),
        )
        .unwrap();
        let view = load_state_view(&state, &Options::default()).unwrap();
        let ViewModel::Job(job) = view else {
            panic!("expected a job view");
        };
        let here = std::env::current_dir().unwrap();
        assert_eq!(job.details.path, display_path(&here));
        let _ = std::fs::remove_dir_all(dir);
    }

    #[test]
    fn empty_state_cwd_falls_back_to_the_cli_cwd() {
        let dir = std::env::temp_dir().join(format!("widget-core-cli-cwd-{}", std::process::id()));
        std::fs::create_dir_all(&dir).unwrap();
        std::fs::write(
            dir.join("job.json"),
            r#"{"id":"build","command":"cargo build","pid":null,"state":"exited","started":1000.0,"finished":1010.0,"exit_code":0,"duration":10.0,"cwd":""}"#,
        )
        .unwrap();
        let options = Options {
            cwd: Some(dir.clone()),
            ..Options::default()
        };
        let view = load_state_view(&dir.join("job.json"), &options).unwrap();
        let ViewModel::Job(job) = view else {
            panic!("expected a job view");
        };
        assert_eq!(job.details.path, display_path(&dir));
        let _ = std::fs::remove_dir_all(dir);
    }

    #[test]
    fn detects_editor_file_arguments() {
        let file = |editor, command| editor_file_argument(editor, command);
        assert_eq!(
            file(EditorKind::Neovim, "nvim +42 src/main.rs"),
            Some("src/main.rs".to_string())
        );
        assert_eq!(
            file(EditorKind::Helix, "hx src/main.rs:12"),
            Some("src/main.rs".to_string())
        );
        assert_eq!(
            file(EditorKind::Code, "code --goto src/lib.rs:12:3"),
            Some("src/lib.rs".to_string())
        );
        assert_eq!(
            file(EditorKind::Nano, "nano -w notes.txt"),
            Some("notes.txt".to_string())
        );
        assert_eq!(
            file(EditorKind::Emacs, "emacs -nw notes.org"),
            Some("notes.org".to_string())
        );
        assert_eq!(file(EditorKind::Vim, "vim +PlugInstall"), None);
        assert_eq!(
            file(EditorKind::Neovim, "nvim -c 'set nu' file.rs"),
            Some("file.rs".to_string())
        );
        assert_eq!(strip_line_suffix("src/main.rs:12:3"), "src/main.rs");
        assert_eq!(strip_line_suffix("src/main.rs"), "src/main.rs");
    }

    #[test]
    fn editor_detection_ignores_other_programs() {
        assert_eq!(EditorKind::from_process("nvim"), Some(EditorKind::Neovim));
        assert_eq!(
            EditorKind::from_process("/usr/bin/hx"),
            Some(EditorKind::Helix)
        );
        assert_eq!(
            EditorKind::from_process("code-insiders"),
            Some(EditorKind::Code)
        );
        assert_eq!(EditorKind::from_process("cargo"), None);
    }

    #[test]
    fn editor_without_a_file_is_still_an_editor() {
        let cwd = Path::new("/tmp");
        let view = editor_view("nvim", "nvim", Some(cwd), 0.0, Vec::new()).unwrap();
        assert_eq!(view.editor, EditorKind::Neovim);
        assert_eq!(view.file, "untitled");
        assert_eq!(view.directory, "/tmp");
    }

    #[test]
    fn progress_uses_the_newest_line() {
        let lines = vec!["10%".to_string(), "done".to_string(), "83%".to_string()];
        assert_eq!(lines_progress(&lines).unwrap().text, "83%");
    }

    #[test]
    fn a_relay_log_fills_the_job_output() {
        if !terminal_capture::Terminal::available() {
            return;
        }
        let dir = std::env::temp_dir().join(format!("widget-core-log-{}", std::process::id()));
        std::fs::create_dir_all(&dir).unwrap();
        let log = dir.join("relay.log");
        std::fs::write(
            &log,
            "Script started on now\r\nhello\r\nworld\r\nScript done on now\r\n",
        )
        .unwrap();

        let options = Options {
            log: Some(log),
            ..Options::default()
        };
        let state = dir.join("state.json");
        std::fs::write(
            &state,
            format!(
                r#"{{"id":"build","command":"cargo build","state":"running","started":{}}}"#,
                now()
            ),
        )
        .unwrap();

        match load_state_view(&state, &options).expect("state view") {
            ViewModel::Job(job) => assert_eq!(job.output, ["hello", "world"]),
            _ => panic!("expected a job view"),
        }
        let _ = std::fs::remove_dir_all(dir);
    }

    #[test]
    fn shell_path_uses_repo_root() {
        let root = std::env::temp_dir().join(format!("widget-core-test-{}", std::process::id()));
        let sub = root.join("ports").join("umbriel");
        std::fs::create_dir_all(sub.join(".git")).unwrap();
        std::fs::write(sub.join(".git").join("HEAD"), "ref: refs/heads/main\n").unwrap();
        // The repo root is `sub`; the cwd is below it.
        let cwd = sub.join("src");
        std::fs::create_dir_all(&cwd).unwrap();
        let view = shell_view_from_cwd(&cwd, ShellKind::Fish, "");
        assert!(view.has_repo);
        assert_eq!(view.big, "umbriel");
        assert_eq!(view.branch, "main");
        assert!(view.path_full.starts_with("src"));
        let _ = std::fs::remove_dir_all(root);
    }
}
