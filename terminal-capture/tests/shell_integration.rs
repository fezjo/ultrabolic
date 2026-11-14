use std::fs::{self, File};
use std::io;
use std::os::fd::{FromRawFd, RawFd};
use std::os::unix::process::CommandExt;
use std::path::{Path, PathBuf};
use std::process::{Child, Command, Stdio};
use std::time::{Duration, Instant};

static LIVE_LOCK: std::sync::Mutex<()> = std::sync::Mutex::new(());

fn have(program: &str) -> bool {
    ["--version", "-V"].iter().any(|flag| {
        Command::new(program)
            .arg(flag)
            .stdin(Stdio::null())
            .stdout(Stdio::null())
            .stderr(Stdio::null())
            .status()
            .map(|status| status.success())
            .unwrap_or(false)
    })
}

fn temp_dir(prefix: &str) -> PathBuf {
    static COUNTER: std::sync::atomic::AtomicU64 = std::sync::atomic::AtomicU64::new(0);
    let root = if Path::new("/tmp/opencode").is_dir() {
        PathBuf::from("/tmp/opencode")
    } else {
        std::env::temp_dir()
    };
    let dir = root.join(format!(
        "ub-{prefix}-{}-{}",
        std::process::id(),
        COUNTER.fetch_add(1, std::sync::atomic::Ordering::Relaxed)
    ));
    fs::create_dir_all(&dir).expect("test dir");
    dir
}

fn shell_script(name: &str) -> String {
    format!("{}/shell-integration/{name}", env!("CARGO_MANIFEST_DIR"))
}

fn runtime_dir() -> PathBuf {
    std::env::var_os("XDG_RUNTIME_DIR")
        .map(PathBuf::from)
        .filter(|path| !path.as_os_str().is_empty() && path.is_absolute())
        .unwrap_or_else(std::env::temp_dir)
}

struct Pty {
    child: Child,
    master: RawFd,
    pts: u32,
}

impl Pty {
    fn spawn(program: &str, args: &[&str], envs: &[(&str, &str)]) -> Option<Self> {
        let mut master = 0;
        let mut slave = 0;
        if unsafe {
            libc::openpty(
                &mut master,
                &mut slave,
                std::ptr::null_mut(),
                std::ptr::null(),
                std::ptr::null(),
            )
        } != 0
        {
            return None;
        }
        let mut size: libc::winsize = unsafe { std::mem::zeroed() };
        size.ws_row = 24;
        size.ws_col = 100;
        unsafe {
            libc::ioctl(slave, libc::TIOCSWINSZ, &size);
        }
        let name = unsafe { libc::ttyname(slave) };
        if name.is_null() {
            unsafe {
                libc::close(master);
                libc::close(slave);
            }
            return None;
        }
        let name = unsafe { std::ffi::CStr::from_ptr(name) }
            .to_string_lossy()
            .into_owned();
        let pts: u32 = name.rsplit('/').next()?.parse().ok()?;

        let slave = unsafe { File::from_raw_fd(slave) };
        let stdin = slave.try_clone().ok()?;
        let stdout = slave.try_clone().ok()?;
        let stderr = slave;
        let mut command = Command::new(program);
        command
            .args(args)
            .stdin(Stdio::from(stdin))
            .stdout(Stdio::from(stdout))
            .stderr(Stdio::from(stderr))
            .env("TERM", "xterm-256color");
        for (key, value) in envs {
            command.env(key, value);
        }
        unsafe {
            command.pre_exec(|| {
                if libc::setsid() < 0 {
                    return Err(io::Error::last_os_error());
                }
                if libc::ioctl(0, libc::TIOCSCTTY, 0) != 0 {
                    return Err(io::Error::last_os_error());
                }
                Ok(())
            });
        }
        let child = command.spawn().ok()?;
        unsafe {
            let flags = libc::fcntl(master, libc::F_GETFL);
            libc::fcntl(master, libc::F_SETFL, flags | libc::O_NONBLOCK);
        }
        Some(Self { child, master, pts })
    }

    fn read(&mut self, out: &mut Vec<u8>) -> io::Result<()> {
        let mut buffer = [0u8; 65536];
        loop {
            let count =
                unsafe { libc::read(self.master, buffer.as_mut_ptr().cast(), buffer.len()) };
            if count > 0 {
                out.extend_from_slice(&buffer[..count as usize]);
                continue;
            }
            if count == 0 {
                return Ok(());
            }
            let error = io::Error::last_os_error();
            if error.kind() == io::ErrorKind::WouldBlock {
                return Ok(());
            }
            return Err(error);
        }
    }

    fn wait_for(&mut self, out: &mut Vec<u8>, needle: &[u8]) -> bool {
        self.wait_for_after(out, 0, needle)
    }

    fn wait_for_after(&mut self, out: &mut Vec<u8>, start: usize, needle: &[u8]) -> bool {
        let deadline = Instant::now() + Duration::from_secs(10);
        loop {
            let _ = self.read(out);
            if out[start..]
                .windows(needle.len())
                .any(|window| window == needle)
            {
                return true;
            }
            if Instant::now() >= deadline {
                return false;
            }
            std::thread::sleep(Duration::from_millis(10));
        }
    }

    fn write_all(&mut self, mut data: &[u8]) -> io::Result<()> {
        while !data.is_empty() {
            let count = unsafe { libc::write(self.master, data.as_ptr().cast(), data.len()) };
            if count > 0 {
                data = &data[count as usize..];
                continue;
            }
            let error = io::Error::last_os_error();
            if error.kind() == io::ErrorKind::WouldBlock {
                std::thread::sleep(Duration::from_millis(5));
                continue;
            }
            return Err(error);
        }
        Ok(())
    }
}

impl Drop for Pty {
    fn drop(&mut self) {
        unsafe {
            libc::kill(self.child.id() as i32, libc::SIGKILL);
            libc::close(self.master);
        }
        let _ = self.child.wait();
    }
}

fn run_commands(pty: &mut Pty, out: &mut Vec<u8>) {
    assert!(pty.wait_for(out, b"\x1b]133;A"), "no prompt marker");
    pty.write_all(b"echo shell-live-marker\n").expect("echo");
    assert!(
        pty.wait_for(out, b"\x1b]133;D;0"),
        "no success status in {:?}",
        String::from_utf8_lossy(&out[out.len().saturating_sub(2000)..])
    );
    pty.write_all(b"false\n").expect("false");
    assert!(
        pty.wait_for(out, b"\x1b]133;D;1"),
        "no failure status in {:?}",
        String::from_utf8_lossy(&out[out.len().saturating_sub(2000)..])
    );
}

fn assert_markers(out: &[u8]) {
    for marker in [
        b"\x1b]133;A".as_slice(),
        b"\x1b]133;B".as_slice(),
        b"\x1b]133;C".as_slice(),
        b"\x1b]133;D;0".as_slice(),
        b"\x1b]133;D;1".as_slice(),
    ] {
        assert!(
            out.windows(marker.len()).any(|window| window == marker),
            "missing {:?} in shell output",
            String::from_utf8_lossy(marker)
        );
    }
}

#[test]
fn bash_emits_markers() {
    let _guard = LIVE_LOCK.lock().unwrap();
    if !have("bash") {
        return;
    }
    let script = shell_script("osc133.bash");
    let mut pty = Pty::spawn(
        "bash",
        &["--noprofile", "--rcfile", &script, "-i"],
        &[("HISTFILE", "/dev/null")],
    )
    .expect("bash pty");
    let mut out = Vec::new();
    run_commands(&mut pty, &mut out);
    assert_markers(&out);
}

#[test]
fn bash_first_prompt_has_no_status_marker() {
    let _guard = LIVE_LOCK.lock().unwrap();
    if !have("bash") {
        return;
    }
    let dir = temp_dir("bash-history");
    let history = dir.join("history");
    fs::write(&history, "echo old1\necho old2\n").expect("history");
    let script = shell_script("osc133.bash");
    let mut pty = Pty::spawn(
        "bash",
        &["--noprofile", "--rcfile", &script, "-i"],
        &[("HISTFILE", history.to_str().expect("history"))],
    )
    .expect("bash pty");
    let mut out = Vec::new();
    assert!(pty.wait_for(&mut out, b"\x1b]133;A"), "no first prompt");
    let prompt = out
        .windows(b"\x1b]133;A".len())
        .position(|window| window == b"\x1b]133;A")
        .expect("prompt marker");
    assert!(
        !out[..prompt]
            .windows(b"\x1b]133;D".len())
            .any(|window| window == b"\x1b]133;D"),
        "a status marker preceded the first prompt"
    );
    let _ = fs::remove_dir_all(dir);
}

#[test]
fn bash_reports_history_skipped_status() {
    let _guard = LIVE_LOCK.lock().unwrap();
    if !have("bash") {
        return;
    }
    let script = shell_script("osc133.bash");
    let mut pty = Pty::spawn(
        "bash",
        &["--noprofile", "--rcfile", &script, "-i"],
        &[("HISTFILE", "/dev/null"), ("HISTCONTROL", "ignorespace")],
    )
    .expect("bash pty");
    let mut out = Vec::new();
    assert!(pty.wait_for(&mut out, b"\x1b]133;A"), "no prompt");
    pty.write_all(b" false\n").expect("false");
    assert!(
        pty.wait_for(&mut out, b"\x1b]133;D;1"),
        "history-skipped command did not report status"
    );
}

#[test]
fn bash_prompt_theme_keeps_markers() {
    let _guard = LIVE_LOCK.lock().unwrap();
    if !have("bash") {
        return;
    }
    let dir = temp_dir("bash-theme");
    let rc = dir.join("rc.bash");
    fs::write(
        &rc,
        format!(
            "PROMPT_COMMAND='PS1=\"THEME> \"'\nsource {}\n",
            shell_script("osc133.bash")
        ),
    )
    .expect("rc");
    let mut pty = Pty::spawn(
        "bash",
        &["--noprofile", "--rcfile", rc.to_str().expect("rc"), "-i"],
        &[("HISTFILE", "/dev/null")],
    )
    .expect("bash pty");
    let mut out = Vec::new();
    assert!(pty.wait_for(&mut out, b"\x1b]133;A"), "no prompt");
    pty.write_all(b"true\n").expect("true");
    assert!(pty.wait_for(&mut out, b"\x1b]133;D;0"), "no status");
    let after_status = out
        .windows(b"\x1b]133;D;0".len())
        .rposition(|window| window == b"\x1b]133;D;0")
        .expect("status marker")
        + b"\x1b]133;D;0".len();
    assert!(
        pty.wait_for_after(&mut out, after_status, b"\x1b]133;A"),
        "prompt theme lost the prompt marker"
    );
    let _ = fs::remove_dir_all(dir);
}

#[test]
fn bash_reports_interrupt_status() {
    let _guard = LIVE_LOCK.lock().unwrap();
    if !have("bash") {
        return;
    }
    let script = shell_script("osc133.bash");
    let mut pty = Pty::spawn(
        "bash",
        &["--noprofile", "--rcfile", &script, "-i"],
        &[("HISTFILE", "/dev/null")],
    )
    .expect("bash pty");
    let mut out = Vec::new();
    assert!(pty.wait_for(&mut out, b"\x1b]133;A"), "no prompt");
    pty.write_all(b"sleep 30\n").expect("sleep");
    assert!(pty.wait_for(&mut out, b"\x1b]133;C"), "no output marker");
    std::thread::sleep(Duration::from_millis(200));
    pty.write_all(b"\x03").expect("interrupt");
    assert!(
        pty.wait_for(&mut out, b"\x1b]133;D;130"),
        "Ctrl-C did not report status 130"
    );
}

#[test]
fn zsh_emits_markers() {
    let _guard = LIVE_LOCK.lock().unwrap();
    if !have("zsh") {
        return;
    }
    let zdotdir = temp_dir("zshrc");
    fs::write(
        zdotdir.join(".zshrc"),
        format!("source {}\n", shell_script("osc133.zsh")),
    )
    .expect("zshrc");
    let zdotdir_text = zdotdir.display().to_string();
    let mut pty = Pty::spawn(
        "zsh",
        &["-i"],
        &[("ZDOTDIR", &zdotdir_text), ("HISTFILE", "/dev/null")],
    )
    .expect("zsh pty");
    let mut out = Vec::new();
    run_commands(&mut pty, &mut out);
    assert_markers(&out);
    let _ = fs::remove_dir_all(zdotdir);
}

#[test]
fn relay_capture_reports_command_status() {
    let _guard = LIVE_LOCK.lock().unwrap();
    if !have("bash") {
        return;
    }
    let script = shell_script("osc133.bash");
    let relay = env!("CARGO_BIN_EXE_ultrabolic-pty");
    let mut pty = Pty::spawn(
        relay,
        &["bash", "--noprofile", "--rcfile", &script, "-i"],
        &[("HISTFILE", "/dev/null")],
    )
    .expect("relay pty");
    let log = runtime_dir()
        .join("ultrabolic")
        .join("pty")
        .join(format!("{}.log", pty.pts));
    let mut out = Vec::new();
    assert!(pty.wait_for(&mut out, b"\x1b]133;A"), "no prompt");
    pty.write_all(b"false\n").expect("false");
    assert!(pty.wait_for(&mut out, b"\x1b]133;D;1"), "no failure status");
    let capture =
        terminal_capture::capture(None, Some(pty.child.id() as i32)).expect("relay capture");
    assert_eq!(capture.exit_code, Some(1));
    assert_eq!(capture.command.as_deref(), Some("false"));
    assert!(capture.completed);
    let _ = fs::remove_file(log);
}
