use std::fs;
use std::path::{Path, PathBuf};

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct RepoInfo {
    pub root: PathBuf,
    pub name: String,
    pub branch: Option<String>,
}

pub fn detect(cwd: &Path) -> Option<RepoInfo> {
    let cwd = fs::canonicalize(cwd).ok()?;
    for dir in cwd.ancestors() {
        let dotgit = dir.join(".git");
        if !dotgit.exists() {
            continue;
        }
        let gitdir = if dotgit.is_dir() {
            dotgit
        } else {
            read_gitdir(&dotgit, dir)?
        };
        let branch = read_head(&gitdir);
        let name = dir.file_name()?.to_string_lossy().to_string();
        return Some(RepoInfo {
            root: dir.to_path_buf(),
            name,
            branch,
        });
    }
    None
}

fn read_gitdir(file: &Path, repo_root: &Path) -> Option<PathBuf> {
    let text = fs::read_to_string(file).ok()?;
    let line = text.lines().find_map(|line| line.strip_prefix("gitdir:"))?;
    let path = PathBuf::from(line.trim());
    Some(if path.is_absolute() {
        path
    } else {
        repo_root.join(path)
    })
}

fn read_head(gitdir: &Path) -> Option<String> {
    let text = fs::read_to_string(gitdir.join("HEAD")).ok()?;
    let text = text.trim();
    if let Some(branch) = text.strip_prefix("ref: refs/heads/") {
        return Some(branch.to_string());
    }
    if let Some(rest) = text.strip_prefix("ref: ") {
        return Some(rest.rsplit('/').next().unwrap_or(rest).to_string());
    }
    let short = text.chars().take(8).collect::<String>();
    if short.is_empty() {
        None
    } else {
        Some(short)
    }
}
