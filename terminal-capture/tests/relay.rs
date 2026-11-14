use std::ffi::{CStr, CString};
use std::fs;
use std::io;
use std::os::fd::RawFd;
use std::path::PathBuf;
use std::sync::Mutex;
use std::time::{Duration, Instant};

static RELAY_LOCK: Mutex<()> = Mutex::new(());

struct RelayRun {
    status: i32,
    log: PathBuf,
    log_size: u64,
    log_text: String,
}

fn run_relay(arguments: &[&str]) -> RelayRun {
    let mut master: RawFd = 0;
    let mut slave: RawFd = 0;
    let open = unsafe {
        libc::openpty(
            &mut master,
            &mut slave,
            std::ptr::null_mut(),
            std::ptr::null(),
            std::ptr::null(),
        )
    };
    assert_eq!(open, 0, "openpty: {}", io::Error::last_os_error());

    let mut size: libc::winsize = unsafe { std::mem::zeroed() };
    size.ws_row = 24;
    size.ws_col = 80;
    unsafe {
        libc::ioctl(slave, libc::TIOCSWINSZ, &size);
    }

    let tty = unsafe { CStr::from_ptr(libc::ttyname(slave)) }
        .to_string_lossy()
        .into_owned();
    let pts: u32 = tty
        .rsplit('/')
        .next()
        .expect("pty name")
        .parse()
        .expect("pty number");
    let log = log_path(pts);

    let binary = env!("CARGO_BIN_EXE_ultrabolic-pty");
    let argv: Vec<CString> = std::iter::once(binary)
        .chain(arguments.iter().copied())
        .map(|argument| CString::new(argument).expect("argument"))
        .collect();
    let mut pointers: Vec<*const libc::c_char> =
        argv.iter().map(|argument| argument.as_ptr()).collect();
    pointers.push(std::ptr::null());

    let child = unsafe { libc::fork() };
    assert!(child >= 0, "fork: {}", io::Error::last_os_error());
    if child == 0 {
        unsafe {
            libc::close(master);
            libc::setsid();
            libc::ioctl(slave, libc::TIOCSCTTY, 0);
            for fd in 0..3 {
                libc::dup2(slave, fd);
            }
            if slave > 2 {
                libc::close(slave);
            }
            libc::execv(argv[0].as_ptr(), pointers.as_ptr());
            libc::_exit(127);
        }
    }

    unsafe {
        libc::close(slave);
        let flags = libc::fcntl(master, libc::F_GETFL);
        libc::fcntl(master, libc::F_SETFL, flags | libc::O_NONBLOCK);
    }

    let deadline = Instant::now() + Duration::from_secs(20);
    let mut status = 0;
    loop {
        drain(master);
        let result = unsafe { libc::waitpid(child, &mut status, libc::WNOHANG) };
        if result == child {
            break;
        }
        assert!(Instant::now() < deadline, "relay did not exit");
        std::thread::sleep(Duration::from_millis(5));
    }
    drain(master);
    unsafe {
        libc::close(master);
    }

    let code = if libc::WIFEXITED(status) {
        libc::WEXITSTATUS(status)
    } else if libc::WIFSIGNALED(status) {
        128 + libc::WTERMSIG(status)
    } else {
        1
    };
    let metadata = fs::metadata(&log).ok();
    let log_size = metadata.map(|metadata| metadata.len()).unwrap_or(0);
    let log_text = fs::read_to_string(&log).unwrap_or_default();
    RelayRun {
        status: code,
        log,
        log_size,
        log_text,
    }
}

fn drain(master: RawFd) {
    let mut buffer = [0u8; 65536];
    loop {
        let count = unsafe { libc::read(master, buffer.as_mut_ptr().cast(), buffer.len()) };
        if count > 0 {
            continue;
        }
        if count == 0 {
            return;
        }
        let error = io::Error::last_os_error();
        if error.kind() != io::ErrorKind::WouldBlock {
            return;
        }
        return;
    }
}

fn log_path(pts: u32) -> PathBuf {
    let base = std::env::var_os("XDG_RUNTIME_DIR")
        .map(PathBuf::from)
        .filter(|path| !path.as_os_str().is_empty() && path.is_absolute())
        .unwrap_or_else(std::env::temp_dir);
    base.join("ultrabolic")
        .join("pty")
        .join(format!("{pts}.log"))
}

#[test]
fn relays_the_child_exit_status() {
    let _guard = RELAY_LOCK.lock().unwrap();
    let run = run_relay(&["/bin/sh", "-c", "printf hello; exit 7"]);
    assert_eq!(run.status, 7);
    assert!(run.log_text.contains("hello"), "log: {:?}", run.log_text);
    let _ = fs::remove_file(run.log);
}

#[test]
fn caps_the_output_log() {
    let _guard = RELAY_LOCK.lock().unwrap();
    let run = run_relay(&["/bin/sh", "-c", "yes x | head -c 2000000"]);
    assert_eq!(run.status, 0);
    assert!(run.log_size > 0);
    assert!(
        run.log_size <= 1024 * 1024,
        "log size {} exceeds the cap",
        run.log_size
    );
    let _ = fs::remove_file(run.log);
}

struct Environment {
    saved: Vec<(&'static str, Option<std::ffi::OsString>)>,
}

impl Environment {
    fn set(values: &[(&'static str, &std::ffi::OsStr)]) -> Self {
        let keys = [
            "PATH",
            "XDG_RUNTIME_DIR",
            "KITTY_LISTEN_ON",
            "ULTRABOLIC_WIDGET_TITLE",
        ];
        let saved = keys
            .iter()
            .map(|key| (*key, std::env::var_os(key)))
            .collect();
        for (key, value) in values {
            std::env::set_var(key, value);
        }
        Self { saved }
    }
}

impl Drop for Environment {
    fn drop(&mut self) {
        for (key, value) in self.saved.drain(..) {
            match value {
                Some(value) => std::env::set_var(key, value),
                None => std::env::remove_var(key),
            }
        }
    }
}

#[test]
fn relay_log_wins_over_the_terminal_api() {
    let _guard = RELAY_LOCK.lock().unwrap();
    let dir = std::env::temp_dir().join(format!(
        "terminal-capture-api-precedence-{}",
        std::process::id()
    ));
    let _ = fs::remove_dir_all(&dir);
    fs::create_dir_all(&dir).unwrap();
    let bin = dir.join("bin");
    fs::create_dir_all(&bin).unwrap();
    let marker = dir.join("api-called");
    let fake_kitty = bin.join("kitty");
    fs::write(
        &fake_kitty,
        format!(
            "#!/bin/sh\nprintf x > '{}'\nexit 1\n",
            marker.to_string_lossy()
        ),
    )
    .unwrap();
    use std::os::unix::fs::PermissionsExt;
    fs::set_permissions(&fake_kitty, fs::Permissions::from_mode(0o755)).unwrap();

    let _environment = Environment::set(&[
        ("PATH", bin.as_os_str()),
        ("XDG_RUNTIME_DIR", dir.as_os_str()),
        (
            "KITTY_LISTEN_ON",
            std::ffi::OsStr::new("unix:/tmp/fake-kitty"),
        ),
        ("ULTRABOLIC_WIDGET_TITLE", std::ffi::OsStr::new("")),
    ]);

    let mut master: RawFd = 0;
    let mut slave: RawFd = 0;
    let open = unsafe {
        libc::openpty(
            &mut master,
            &mut slave,
            std::ptr::null_mut(),
            std::ptr::null(),
            std::ptr::null(),
        )
    };
    assert_eq!(open, 0, "openpty: {}", io::Error::last_os_error());
    let tty = unsafe { CStr::from_ptr(libc::ttyname(slave)) }
        .to_string_lossy()
        .into_owned();
    let pts: u32 = tty.rsplit('/').next().unwrap().parse().unwrap();
    let log = log_path(pts);
    fs::create_dir_all(log.parent().unwrap()).unwrap();
    fs::write(&log, "relay output\r\n").unwrap();

    let child = unsafe { libc::fork() };
    assert!(child >= 0, "fork: {}", io::Error::last_os_error());
    if child == 0 {
        unsafe {
            libc::close(master);
            libc::setsid();
            libc::ioctl(slave, libc::TIOCSCTTY, 0);
            for fd in 0..3 {
                libc::dup2(slave, fd);
            }
            if slave > 2 {
                libc::close(slave);
            }
            let program = CString::new("/bin/sh").unwrap();
            let name = CString::new("kitty ultrabolic-pty").unwrap();
            let flag = CString::new("-c").unwrap();
            let script = CString::new("/bin/sleep 30 & wait").unwrap();
            let arguments = [
                name.as_ptr(),
                flag.as_ptr(),
                script.as_ptr(),
                std::ptr::null(),
            ];
            libc::execv(program.as_ptr(), arguments.as_ptr());
            libc::_exit(127);
        }
    }
    unsafe {
        libc::close(slave);
    }

    let deadline = Instant::now() + Duration::from_secs(5);
    loop {
        let command = fs::read(format!("/proc/{child}/cmdline")).unwrap_or_default();
        if command
            .windows(b"ultrabolic-pty".len())
            .any(|part| part == b"ultrabolic-pty")
        {
            break;
        }
        assert!(Instant::now() < deadline, "fake relay did not start");
        std::thread::sleep(Duration::from_millis(10));
    }
    let deadline = Instant::now() + Duration::from_secs(5);
    loop {
        let children =
            fs::read_to_string(format!("/proc/{child}/task/{child}/children")).unwrap_or_default();
        if !children.trim().is_empty() {
            break;
        }
        assert!(
            Instant::now() < deadline,
            "fake relay did not start a child"
        );
        std::thread::sleep(Duration::from_millis(10));
    }

    let capture = terminal_capture::capture(None, Some(child)).expect("relay capture");
    if terminal_capture::Terminal::available() {
        assert_eq!(capture.lines, ["relay output"]);
    }
    assert!(
        !marker.exists(),
        "the API ran even though a relay log exists"
    );

    fs::remove_file(&log).unwrap();
    let _ = terminal_capture::capture(None, Some(child));
    assert!(
        marker.exists(),
        "the fake API command did not run without a relay log"
    );

    unsafe {
        libc::kill(child, libc::SIGKILL);
        libc::waitpid(child, std::ptr::null_mut(), 0);
        libc::close(master);
    }
    let _ = fs::remove_dir_all(dir);
}
