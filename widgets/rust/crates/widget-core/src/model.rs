use serde::{Deserialize, Serialize};

#[derive(Debug, Clone, Serialize, Deserialize, PartialEq)]
pub enum ViewModel {
    Job(JobView),
    /// A foreground editor with a file open. The file, not the elapsed time,
    /// is the interesting part of the card.
    Editor(EditorView),
    Shell(ShellView),
    Placeholder(PlaceholderView),
}

#[derive(Debug, Clone, Serialize, Deserialize, PartialEq)]
pub struct JobView {
    pub process: String,
    pub command: String,
    pub state: JobState,
    pub pid: Option<i32>,
    pub started: Option<f64>,
    pub elapsed: Option<f64>,
    pub exit_code: Option<i32>,
    pub progress: Option<Progress>,
    pub details: Details,
    pub output: Vec<String>,
}

impl JobView {
    pub fn status_label(&self) -> String {
        match self.state {
            JobState::Running => "RUNNING".to_string(),
            JobState::Exited => match self.exit_code {
                Some(code) => format!("EXIT {code}"),
                None => "EXITED".to_string(),
            },
        }
    }

    pub fn is_ok(&self) -> bool {
        self.exit_code == Some(0)
    }
}

#[derive(Debug, Clone, Copy, Serialize, Deserialize, PartialEq, Eq)]
pub enum EditorKind {
    Vim,
    Neovim,
    Helix,
    Emacs,
    Nano,
    Code,
    Micro,
}

impl EditorKind {
    /// Detect a commonly used editor from a process name.
    pub fn from_process(process: &str) -> Option<Self> {
        let name = process.rsplit('/').next().unwrap_or(process).trim();
        match name {
            "vi" | "vim" | "vimdiff" | "vimtutor" | "gvim" => Some(Self::Vim),
            "nvim" | "neovim" | "nvim-qt" => Some(Self::Neovim),
            "hx" | "helix" => Some(Self::Helix),
            "emacs" | "emacsclient" => Some(Self::Emacs),
            "nano" | "pico" => Some(Self::Nano),
            "code" | "codium" | "code-insiders" | "vscodium" => Some(Self::Code),
            "micro" => Some(Self::Micro),
            _ => None,
        }
    }

    pub fn label(self) -> &'static str {
        match self {
            Self::Vim => "VIM",
            Self::Neovim => "NVIM",
            Self::Helix => "HELIX",
            Self::Emacs => "EMACS",
            Self::Nano => "NANO",
            Self::Code => "CODE",
            Self::Micro => "MICRO",
        }
    }
}

#[derive(Debug, Clone, Serialize, Deserialize, PartialEq)]
pub struct EditorView {
    pub editor: EditorKind,
    /// The executable name, used for the program mark.
    pub process: String,
    /// The file's name, the card's headline.
    pub file: String,
    /// The file's full directory, used in the hover details.
    pub directory: String,
    /// A short tail of the directory for the compact band.
    pub location: String,
    pub branch: String,
    pub details: Details,
    pub output: Vec<String>,
}

#[derive(Debug, Clone, Copy, Serialize, Deserialize, PartialEq, Eq)]
pub enum JobState {
    Running,
    Exited,
}

#[derive(Debug, Clone, Serialize, Deserialize, PartialEq)]
pub struct Progress {
    pub text: String,
    pub fraction: f64,
}

#[derive(Debug, Clone, Default, Serialize, Deserialize, PartialEq)]
pub struct Details {
    pub command: String,
    pub path: String,
    pub branch: String,
    pub started: String,
}

#[derive(Debug, Clone, Serialize, Deserialize, PartialEq)]
pub struct ShellView {
    pub shell: ShellKind,
    pub big: String,
    pub big_path: String,
    pub path: String,
    pub path_full: String,
    pub path_first: bool,
    pub branch: String,
    pub has_repo: bool,
}

#[derive(Debug, Clone, Copy, Serialize, Deserialize, PartialEq, Eq)]
pub enum ShellKind {
    Fish,
    Zsh,
    Bash,
    Other,
}

impl ShellKind {
    pub fn from_comm(comm: &str) -> Option<Self> {
        match comm.trim() {
            "fish" => Some(Self::Fish),
            "zsh" => Some(Self::Zsh),
            "bash" => Some(Self::Bash),
            "sh" | "dash" | "ksh" | "mksh" | "tcsh" | "csh" | "nu" | "elvish" | "xonsh" => {
                Some(Self::Other)
            }
            _ => None,
        }
    }

    pub fn label(self) -> &'static str {
        match self {
            Self::Fish => "fish",
            Self::Zsh => "zsh",
            Self::Bash => "bash",
            Self::Other => "shell",
        }
    }
}

#[derive(Debug, Clone, Serialize, Deserialize, PartialEq)]
pub struct PlaceholderView {
    pub message: String,
}

pub fn format_duration(seconds: Option<f64>) -> String {
    let Some(seconds) = seconds.filter(|value| value.is_finite() && *value >= 0.0) else {
        return "--:--".to_string();
    };
    let total = seconds.max(0.0) as u64;
    let hours = total / 3600;
    let minutes = (total % 3600) / 60;
    let secs = total % 60;
    if hours > 0 {
        format!("{hours}:{minutes:02}:{secs:02}")
    } else {
        format!("{minutes:02}:{secs:02}")
    }
}

pub fn format_clock(epoch: f64) -> String {
    if !epoch.is_finite() {
        return String::new();
    }
    let seconds = epoch as libc::time_t;
    let mut tm: libc::tm = unsafe { std::mem::zeroed() };
    let ok = unsafe { libc::localtime_r(&seconds, &mut tm) };
    if ok.is_null() {
        return String::new();
    }
    format!("{:02}:{:02}", tm.tm_hour, tm.tm_min)
}

pub fn program_name(command: &str) -> String {
    let command = command.trim();
    if command.is_empty() {
        return String::new();
    }
    for token in command.split_whitespace() {
        if token.is_empty() {
            continue;
        }
        if token.contains('=')
            && token
                .split_once('=')
                .map(|(name, _)| name.replace('_', "a"))
                .map(|name| name.chars().all(|c| c.is_ascii_alphanumeric()))
                .unwrap_or(false)
        {
            continue;
        }
        if let Some(name) = std::path::Path::new(token).file_name() {
            let name = name.to_string_lossy();
            if !name.is_empty() {
                return name.to_string();
            }
        }
    }
    String::new()
}

pub fn basename(path: &str) -> String {
    std::path::Path::new(path)
        .file_name()
        .map(|name| name.to_string_lossy().to_string())
        .unwrap_or_else(|| path.to_string())
}

pub fn shorten_parts(parts: &[String], keep: usize) -> String {
    if parts.len() <= keep + 1 {
        return parts.join("/");
    }
    format!("{}/…/{}", parts[0], parts[parts.len() - keep..].join("/"))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn formats_durations() {
        assert_eq!(format_duration(None), "--:--");
        assert_eq!(format_duration(Some(0.0)), "00:00");
        assert_eq!(format_duration(Some(65.0)), "01:05");
        assert_eq!(format_duration(Some(3661.0)), "1:01:01");
    }

    #[test]
    fn extracts_program_names() {
        assert_eq!(program_name("/usr/bin/cargo build --release"), "cargo");
        assert_eq!(program_name("FOO=1 /opt/tool/run"), "run");
        assert_eq!(program_name(""), "");
    }

    #[test]
    fn shortens_long_paths() {
        let parts = vec![
            "a".to_string(),
            "b".to_string(),
            "c".to_string(),
            "d".to_string(),
        ];
        assert_eq!(shorten_parts(&parts, 2), "a/…/c/d");
    }
}
