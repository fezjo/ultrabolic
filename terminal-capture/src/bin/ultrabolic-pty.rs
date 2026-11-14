use std::ffi::{CStr, CString, OsStr};
use std::fs::{self, File, OpenOptions};
use std::io::{self, Seek, SeekFrom, Write};
use std::os::fd::RawFd;
use std::os::unix::ffi::OsStrExt;
use std::os::unix::fs::OpenOptionsExt;
use std::path::{Path, PathBuf};
use std::sync::atomic::{AtomicI32, Ordering};
use std::time::{Duration, Instant};

use libc::c_int;

const LOG_LIMIT: usize = 1024 * 1024;
const BUFFER_BYTES: usize = 64 * 1024;
const INPUT_LIMIT: usize = 1024 * 1024;

static SIGNAL_FD: AtomicI32 = AtomicI32::new(-1);

extern "C" fn on_signal(signal: c_int) {
    let fd = SIGNAL_FD.load(Ordering::Relaxed);
    if fd >= 0 {
        let byte = [signal as u8];
        unsafe {
            libc::write(fd, byte.as_ptr().cast(), 1);
        }
    }
}

fn main() {
    match run() {
        Ok(status) => std::process::exit(status),
        Err(error) => {
            eprintln!("ultrabolic-pty: {error}");
            std::process::exit(1);
        }
    }
}

fn run() -> io::Result<i32> {
    let pts = outer_pts().ok_or_else(|| io::Error::other("standard input is not a pty"))?;
    let log = match RingLog::new(&log_path(pts), LOG_LIMIT) {
        Ok(log) => Some(log),
        Err(error) => {
            eprintln!("ultrabolic-pty: cannot write output log: {error}");
            None
        }
    };

    let (master, child) = spawn()?;
    let termios = OuterTermios::raw()?;
    let result = bridge(master, child, log);
    termios.restore();
    unsafe {
        libc::close(master);
    }
    if result.is_err() {
        unsafe {
            libc::kill(-child, libc::SIGHUP);
        }
    }
    result
}

fn outer_pts() -> Option<u32> {
    if unsafe { libc::isatty(0) } != 1 {
        return None;
    }
    let name = unsafe { libc::ttyname(0) };
    if name.is_null() {
        return None;
    }
    let name = unsafe { CStr::from_ptr(name) }.to_string_lossy();
    name.strip_prefix("/dev/pts/")?.parse().ok()
}

fn log_path(pts: u32) -> PathBuf {
    let base = std::env::var_os("XDG_RUNTIME_DIR")
        .map(PathBuf::from)
        .filter(|path| !path.as_os_str().is_empty() && path.is_absolute())
        .unwrap_or_else(std::env::temp_dir);
    let dir = base.join("ultrabolic").join("pty");
    let _ = fs::create_dir_all(&dir);
    dir.join(format!("{pts}.log"))
}

struct RingLog {
    file: File,
    ring: Vec<u8>,
    limit: usize,
    written: u64,
}

impl RingLog {
    fn new(path: &Path, limit: usize) -> io::Result<Self> {
        let file = OpenOptions::new()
            .create(true)
            .write(true)
            .truncate(true)
            .custom_flags(libc::O_CLOEXEC)
            .open(path)?;
        Ok(Self {
            file,
            ring: Vec::with_capacity(limit),
            limit,
            written: 0,
        })
    }

    fn write(&mut self, data: &[u8]) -> io::Result<()> {
        if data.is_empty() {
            return Ok(());
        }
        self.ring.extend_from_slice(data);
        if self.ring.len() > self.limit {
            let excess = self.ring.len() - self.limit;
            self.ring.drain(..excess);
        }
        if self.written + data.len() as u64 > self.limit as u64 {
            self.file.set_len(0)?;
            self.file.seek(SeekFrom::Start(0))?;
            self.file.write_all(&self.ring)?;
            self.written = self.ring.len() as u64;
        } else {
            self.file.write_all(data)?;
            self.written += data.len() as u64;
        }
        Ok(())
    }
}

struct OuterTermios {
    saved: libc::termios,
}

impl OuterTermios {
    fn raw() -> io::Result<Self> {
        let mut saved: libc::termios = unsafe { std::mem::zeroed() };
        if unsafe { libc::tcgetattr(0, &mut saved) } != 0 {
            return Err(last_error());
        }
        let mut raw = saved;
        unsafe {
            libc::cfmakeraw(&mut raw);
        }
        if unsafe { libc::tcsetattr(0, libc::TCSANOW, &raw) } != 0 {
            return Err(last_error());
        }
        Ok(Self { saved })
    }

    fn restore(&self) {
        unsafe {
            libc::tcsetattr(0, libc::TCSANOW, &self.saved);
        }
    }
}

fn spawn() -> io::Result<(RawFd, libc::pid_t)> {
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
        return Err(last_error());
    }
    copy_size(0, master);

    let child = unsafe { libc::fork() };
    if child < 0 {
        unsafe {
            libc::close(master);
            libc::close(slave);
        }
        return Err(last_error());
    }
    if child == 0 {
        unsafe {
            libc::close(master);
            libc::setsid();
            libc::ioctl(slave, libc::TIOCSCTTY, 0);
            libc::dup2(slave, 0);
            libc::dup2(slave, 1);
            libc::dup2(slave, 2);
            if slave > 2 {
                libc::close(slave);
            }
            exec_child();
        }
    }

    unsafe {
        libc::close(slave);
    }
    set_nonblocking(master)?;
    Ok((master, child))
}

fn exec_child() -> ! {
    let arguments: Vec<CString> = std::env::args_os()
        .skip(1)
        .map(|argument| {
            CString::new(argument.as_bytes()).unwrap_or_else(|_| CString::new("").unwrap())
        })
        .collect();

    let (program, argv) = if arguments.is_empty() {
        let shell = std::env::var_os("SHELL").unwrap_or_else(|| OsStr::new("/bin/sh").into());
        let program =
            CString::new(shell.as_bytes()).unwrap_or_else(|_| CString::new("/bin/sh").unwrap());
        let name = Path::new(&shell)
            .file_name()
            .unwrap_or_else(|| OsStr::new("sh"));
        let mut login = Vec::with_capacity(name.len() + 1);
        login.push(b'-');
        login.extend_from_slice(name.as_bytes());
        let login = CString::new(login).unwrap_or_else(|_| CString::new("-sh").unwrap());
        (program, vec![login])
    } else {
        (arguments[0].clone(), arguments)
    };

    let mut pointers: Vec<*const libc::c_char> =
        argv.iter().map(|argument| argument.as_ptr()).collect();
    pointers.push(std::ptr::null());
    unsafe {
        libc::execvp(program.as_ptr(), pointers.as_ptr());
        let message = b"ultrabolic-pty: exec failed\n";
        libc::write(2, message.as_ptr().cast(), message.len());
        libc::_exit(127);
    }
}

fn bridge(master: RawFd, child: libc::pid_t, mut log: Option<RingLog>) -> io::Result<i32> {
    let (signal_read, signal_write) = signal_pipe()?;
    SIGNAL_FD.store(signal_write, Ordering::Relaxed);
    for signal in [libc::SIGWINCH, libc::SIGCHLD, libc::SIGHUP, libc::SIGTERM] {
        install_handler(signal)?;
    }

    let mut to_child: Vec<u8> = Vec::new();
    let mut buffer = vec![0u8; BUFFER_BYTES];
    let mut stdin_open = true;
    let mut master_eof = false;
    let mut child_status: Option<i32> = None;
    let mut drain_deadline: Option<Instant> = None;
    let mut close_deadline: Option<Instant> = None;

    loop {
        if child_status.is_none() {
            child_status = reap(child)?;
        }
        if child_status.is_some() {
            let deadline =
                drain_deadline.get_or_insert_with(|| Instant::now() + Duration::from_millis(500));
            if master_eof || Instant::now() >= *deadline {
                break;
            }
        }
        if let Some(deadline) = close_deadline {
            if Instant::now() >= deadline {
                unsafe {
                    libc::kill(-child, libc::SIGKILL);
                }
                break;
            }
        }

        let mut fds = [
            libc::pollfd {
                fd: 0,
                events: if stdin_open && to_child.len() < INPUT_LIMIT {
                    libc::POLLIN
                } else {
                    0
                },
                revents: 0,
            },
            libc::pollfd {
                fd: master,
                events: libc::POLLIN
                    | if to_child.is_empty() {
                        0
                    } else {
                        libc::POLLOUT
                    },
                revents: 0,
            },
            libc::pollfd {
                fd: signal_read,
                events: libc::POLLIN,
                revents: 0,
            },
        ];
        let ready = unsafe { libc::poll(fds.as_mut_ptr(), fds.len() as libc::nfds_t, 1000) };
        if ready < 0 {
            let error = last_error();
            if error.kind() == io::ErrorKind::Interrupted {
                continue;
            }
            return Err(error);
        }
        if ready == 0 {
            continue;
        }

        if fds[2].revents & libc::POLLIN != 0 {
            loop {
                match read_some(signal_read, &mut buffer) {
                    Ok(Some(0)) | Ok(None) => break,
                    Ok(Some(count)) => {
                        for signal in &buffer[..count] {
                            match c_int::from(*signal) {
                                libc::SIGWINCH => copy_size(0, master),
                                libc::SIGHUP | libc::SIGTERM => {
                                    close_deadline.get_or_insert_with(|| {
                                        Instant::now() + Duration::from_secs(2)
                                    });
                                    forward_signal(master, child, c_int::from(*signal));
                                }
                                _ => {}
                            }
                        }
                    }
                    Err(_) => break,
                }
            }
        }

        if stdin_open && fds[0].revents & (libc::POLLIN | libc::POLLHUP | libc::POLLERR) != 0 {
            match read_some(0, &mut buffer) {
                Ok(Some(0)) => {
                    stdin_open = false;
                    close_deadline.get_or_insert_with(|| Instant::now() + Duration::from_secs(2));
                    forward_signal(master, child, libc::SIGHUP);
                }
                Ok(Some(count)) => to_child.extend_from_slice(&buffer[..count]),
                Ok(None) => {}
                Err(_) => {
                    stdin_open = false;
                    close_deadline.get_or_insert_with(|| Instant::now() + Duration::from_secs(2));
                    forward_signal(master, child, libc::SIGHUP);
                }
            }
        }

        if !to_child.is_empty() && fds[1].revents & libc::POLLOUT != 0 {
            match write_some(master, &to_child) {
                Ok(Some(count)) => {
                    to_child.drain(..count);
                }
                Ok(None) => {}
                Err(_) => {
                    to_child.clear();
                    close_deadline.get_or_insert_with(|| Instant::now() + Duration::from_secs(2));
                    forward_signal(master, child, libc::SIGHUP);
                }
            }
        }

        if fds[1].revents & (libc::POLLIN | libc::POLLHUP | libc::POLLERR) != 0 {
            match read_some(master, &mut buffer) {
                Ok(Some(0)) => master_eof = true,
                Ok(Some(count)) => {
                    let chunk = &buffer[..count];
                    if let Some(log) = log.as_mut() {
                        let _ = log.write(chunk);
                    }
                    if write_all(1, chunk).is_err() {
                        close_deadline
                            .get_or_insert_with(|| Instant::now() + Duration::from_secs(2));
                        forward_signal(master, child, libc::SIGHUP);
                    }
                }
                Ok(None) => {}
                Err(error) if error.raw_os_error() == Some(libc::EIO) => master_eof = true,
                Err(_) => master_eof = true,
            }
        }
    }

    if let Some(status) = child_status {
        return Ok(status);
    }
    let mut status = 0;
    loop {
        let result = unsafe { libc::waitpid(child, &mut status, 0) };
        if result >= 0 {
            return Ok(exit_code(status));
        }
        let error = last_error();
        if error.kind() != io::ErrorKind::Interrupted {
            return Err(error);
        }
    }
}

fn signal_pipe() -> io::Result<(RawFd, RawFd)> {
    let mut fds = [0; 2];
    if unsafe { libc::pipe2(fds.as_mut_ptr(), libc::O_CLOEXEC | libc::O_NONBLOCK) } != 0 {
        return Err(last_error());
    }
    Ok((fds[0], fds[1]))
}

fn install_handler(signal: c_int) -> io::Result<()> {
    unsafe {
        let mut action: libc::sigaction = std::mem::zeroed();
        action.sa_sigaction = on_signal as *const () as usize;
        action.sa_flags = 0;
        libc::sigemptyset(&mut action.sa_mask);
        if libc::sigaction(signal, &action, std::ptr::null_mut()) != 0 {
            return Err(last_error());
        }
    }
    Ok(())
}

fn reap(child: libc::pid_t) -> io::Result<Option<i32>> {
    let mut status = 0;
    let result = unsafe { libc::waitpid(child, &mut status, libc::WNOHANG) };
    if result == 0 {
        return Ok(None);
    }
    if result < 0 {
        let error = last_error();
        if error.kind() == io::ErrorKind::Interrupted {
            return Ok(None);
        }
        return Err(error);
    }
    Ok(Some(exit_code(status)))
}

fn exit_code(status: c_int) -> i32 {
    if libc::WIFEXITED(status) {
        libc::WEXITSTATUS(status)
    } else if libc::WIFSIGNALED(status) {
        128 + libc::WTERMSIG(status)
    } else {
        1
    }
}

fn forward_signal(master: RawFd, child: libc::pid_t, signal: c_int) {
    let foreground = unsafe { libc::tcgetpgrp(master) };
    if foreground > 0 {
        unsafe {
            libc::kill(-foreground, signal);
        }
    }
    unsafe {
        libc::kill(-child, signal);
    }
}

fn copy_size(from: RawFd, to: RawFd) {
    let mut size: libc::winsize = unsafe { std::mem::zeroed() };
    if unsafe { libc::ioctl(from, libc::TIOCGWINSZ, &mut size) } == 0 {
        unsafe {
            libc::ioctl(to, libc::TIOCSWINSZ, &size);
        }
    }
}

fn set_nonblocking(fd: RawFd) -> io::Result<()> {
    let flags = unsafe { libc::fcntl(fd, libc::F_GETFL) };
    if flags < 0 {
        return Err(last_error());
    }
    if unsafe { libc::fcntl(fd, libc::F_SETFL, flags | libc::O_NONBLOCK) } < 0 {
        return Err(last_error());
    }
    Ok(())
}

fn read_some(fd: RawFd, buffer: &mut [u8]) -> io::Result<Option<usize>> {
    loop {
        let count = unsafe { libc::read(fd, buffer.as_mut_ptr().cast(), buffer.len()) };
        if count > 0 {
            return Ok(Some(count as usize));
        }
        if count == 0 {
            return Ok(Some(0));
        }
        let error = last_error();
        match error.kind() {
            io::ErrorKind::Interrupted => continue,
            io::ErrorKind::WouldBlock => return Ok(None),
            _ => return Err(error),
        }
    }
}

fn write_some(fd: RawFd, data: &[u8]) -> io::Result<Option<usize>> {
    loop {
        let count = unsafe { libc::write(fd, data.as_ptr().cast(), data.len()) };
        if count > 0 {
            return Ok(Some(count as usize));
        }
        if count == 0 {
            return Err(io::Error::new(
                io::ErrorKind::WriteZero,
                "write returned zero",
            ));
        }
        let error = last_error();
        match error.kind() {
            io::ErrorKind::Interrupted => continue,
            io::ErrorKind::WouldBlock => return Ok(None),
            _ => return Err(error),
        }
    }
}

fn write_all(fd: RawFd, mut data: &[u8]) -> io::Result<()> {
    while !data.is_empty() {
        let Some(count) = write_some(fd, data)? else {
            continue;
        };
        data = &data[count..];
    }
    Ok(())
}

fn last_error() -> io::Error {
    io::Error::last_os_error()
}
