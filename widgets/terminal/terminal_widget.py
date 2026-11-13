#!/usr/bin/env python3
"""Compact GTK4 card for a terminal's foreground process or a wrapped job.

The widget is a normal Wayland client. With `--state` it reads a small JSON
status file written by a job wrapper. Without a state file it reads
`ULTRABOLIC_WIDGET_PID`, set by the compositor, and shows the terminal's real
foreground process and elapsed time from `/proc`. It never talks to the
compositor beyond being placed like any other window.
"""

from __future__ import annotations

import argparse
import atexit
import json
import math
import os
import shlex
import signal
import sys
import tempfile
import time
from pathlib import Path

# The card uses its own CSS and does not need desktop settings. Asking the
# portal on startup can add seconds when the portal/theme is cold or broken.
os.environ.setdefault("GTK_USE_PORTAL", "0")

import gi

gi.require_version("Gdk", "4.0")
gi.require_version("Gtk", "4.0")
gi.require_version("Pango", "1.0")
from gi.repository import Gdk, Gio, GLib, Gtk, Pango

APP_ID = "org.ultrabolic.TerminalWidget"
DEFAULT_WIDTH = 320
DEFAULT_HEIGHT = 200
MIN_WIDTH = 220
MIN_HEIGHT = 140
TICK_MS = 500
MAX_STATE_BYTES = 64 * 1024

CSS = """
window.job-card {
    background-color: #12151a;
    color: #e8ecf2;
    border-radius: 14px;
}
.job-card .job-header {
    margin-bottom: 1px;
}
.status-dot {
    font-size: 9px;
}
.status-text {
    font-size: 10px;
    font-weight: 700;
    letter-spacing: 1px;
}
.job-id {
    font-size: 9px;
    color: #6f7b8a;
    font-family: monospace;
}
.job-name {
    font-size: 17px;
    font-weight: 700;
    color: #f1f4f8;
}
.job-command {
    font-size: 10px;
    color: #808c9c;
}
.timer {
    font-family: monospace;
    font-size: 36px;
    font-weight: 700;
    color: #e8ecf2;
    letter-spacing: 1px;
}
.result-icon {
    font-size: 20px;
    font-weight: 700;
}
.result-text {
    font-size: 12px;
    font-weight: 700;
}
.footer-note {
    font-size: 9px;
    color: #6f7b8a;
}
.status-ok { color: #4ade80; }
.status-fail { color: #f87171; }
.status-running { color: #fbbf24; }
.status-unknown { color: #8a94a3; }
"""

STATUS_CLASSES = ("status-ok", "status-fail", "status-running", "status-unknown")


def _number(value, minimum=None):
    if isinstance(value, bool):
        return None
    if isinstance(value, (int, float)):
        number = float(value)
    elif isinstance(value, str):
        try:
            number = float(value.strip())
        except ValueError:
            return None
    else:
        return None
    if not math.isfinite(number):
        return None
    if minimum is not None and number < minimum:
        return None
    return number


def _integer(value):
    if isinstance(value, bool):
        return None
    if isinstance(value, int):
        return int(value)
    if isinstance(value, float):
        return int(value) if math.isfinite(value) else None
    if isinstance(value, str):
        try:
            return int(value.strip(), 10)
        except ValueError:
            return None
    return None


def _text(value):
    return value if isinstance(value, str) else None


def parse_state_text(text):
    """Parse one state document. Return None for malformed or partial data."""
    try:
        data = json.loads(text)
    except (TypeError, ValueError):
        return None
    if not isinstance(data, dict):
        return None
    if data.get("state") not in ("running", "exited"):
        return None

    started = _number(data.get("started"), minimum=0.0)
    if started is None:
        return None
    finished = _number(data.get("finished"), minimum=0.0)
    duration = _number(data.get("duration"), minimum=0.0)
    exit_code = _integer(data.get("exit_code"))

    if data["state"] == "exited":
        if exit_code is None:
            return None
        if duration is None and finished is not None:
            duration = max(0.0, finished - started)
        if duration is None:
            return None

    return {
        "id": _text(data.get("id")) or "",
        "command": _text(data.get("command")) or "",
        "pid": _integer(data.get("pid")),
        "state": data["state"],
        "started": started,
        "finished": finished,
        "exit_code": exit_code,
        "duration": duration,
        "cwd": _text(data.get("cwd")) or "",
    }


def load_state(path):
    """Read and validate a state file without ever raising."""
    if not path:
        return None, "no state path"
    try:
        with open(path, "r", encoding="utf-8") as handle:
            text = handle.read(MAX_STATE_BYTES)
    except FileNotFoundError:
        return None, "missing"
    except (OSError, UnicodeError):
        return None, "unreadable"
    state = parse_state_text(text)
    if state is None:
        return None, "malformed"
    return state, None


def _proc_table():
    """Read the /proc fields needed to find a terminal's foreground job."""
    table = {}
    with os.scandir("/proc") as entries:
        for entry in entries:
            if not entry.name.isdigit():
                continue
            try:
                text = Path(entry.path, "stat").read_text(encoding="utf-8")
                fields = text.rsplit(")", 1)[1].split()
                table[int(entry.name)] = {
                    "ppid": int(fields[1]),
                    "pgrp": int(fields[2]),
                    "tpgid": int(fields[5]),
                    "starttime": int(fields[19]),
                }
            except (OSError, ValueError, IndexError):
                continue
    return table


def _tty_path(pid):
    try:
        return os.readlink(f"/proc/{pid}/fd/0")
    except OSError:
        return ""


def _descendants(pid, table):
    children = {}
    for child, info in table.items():
        children.setdefault(info["ppid"], []).append(child)
    result = []
    queue = [pid]
    seen = {pid}
    while queue:
        parent = queue.pop()
        for child in children.get(parent, ()):
            if child not in seen:
                seen.add(child)
                result.append(child)
                queue.append(child)
    return result


def _foreground_pid(pid, table):
    """Find the process in the terminal's foreground process group."""
    if pid not in table:
        return pid
    # The terminal app itself often inherits the compositor's VT, so only a
    # child whose stdin is a pseudo-terminal identifies the actual session.
    tty_pid = None
    for candidate in [pid, *_descendants(pid, table)]:
        if _tty_path(candidate).startswith("/dev/pts/"):
            tty_pid = candidate
            break
    if tty_pid is None:
        return pid
    foreground = table[tty_pid]["tpgid"]
    if foreground <= 0:
        return tty_pid
    if foreground in table:
        return foreground
    for candidate, info in table.items():
        if info["pgrp"] == foreground:
            return candidate
    return tty_pid


def load_process_state(pid):
    """Describe the foreground process of a terminal, without a wrapper."""
    if not pid:
        return None, "no process"
    try:
        table = _proc_table()
    except OSError:
        return None, "unreadable"
    if pid not in table:
        return None, "missing"
    target = _foreground_pid(pid, table)
    info = table.get(target)
    if info is None:
        return None, "missing"
    try:
        comm = Path(f"/proc/{target}/comm").read_text(encoding="utf-8").strip()
        raw = Path(f"/proc/{target}/cmdline").read_bytes()
    except OSError:
        return None, "unreadable"
    command = " ".join(part.decode(errors="replace") for part in raw.split(b"\0") if part) or comm
    try:
        uptime = float(Path("/proc/uptime").read_text(encoding="utf-8").split()[0])
        clock = os.sysconf("SC_CLK_TCK")
        started = time.time() - (uptime - info["starttime"] / clock)
    except (OSError, ValueError, IndexError):
        started = time.time()
    try:
        cwd = os.readlink(f"/proc/{target}/cwd")
    except OSError:
        cwd = ""
    return {
        "id": comm,
        "command": command,
        "pid": target,
        "state": "running",
        "started": started,
        "finished": None,
        "exit_code": None,
        "duration": None,
        "cwd": cwd,
    }, None


def _env_int(name):
    try:
        return int(os.environ.get(name, ""))
    except (TypeError, ValueError):
        return None


def format_duration(seconds):
    if seconds is None or not math.isfinite(seconds):
        return "--:--"
    total = max(0, int(seconds))
    hours, remainder = divmod(total, 3600)
    minutes, secs = divmod(remainder, 60)
    if hours:
        return f"{hours}:{minutes:02d}:{secs:02d}"
    return f"{minutes:02d}:{secs:02d}"


def program_name(command):
    """Return a short program name from a command line."""
    if not command.strip():
        return ""
    try:
        tokens = shlex.split(command, posix=True)
    except ValueError:
        tokens = command.split()
    for token in tokens:
        if not token:
            continue
        if "=" in token and token.split("=", 1)[0].replace("_", "a").isalnum():
            continue
        name = os.path.basename(token.rstrip("/"))
        if name:
            return name
    return ""


def derive_display(state, now=None):
    now = time.time() if now is None else now
    if state is None:
        return {
            "status": "unknown",
            "status_text": "IDLE",
            "title": "No job state",
            "detail": "Waiting for a wrapped job",
            "id": "",
            "pid": None,
            "elapsed": None,
            "elapsed_text": "--:--",
            "exit_code": None,
            "result_text": "no job data",
            "footer_note": "",
        }

    title = program_name(state["command"]) or state["id"] or "job"
    detail = state["command"]
    started = state["started"]
    pid = state["pid"]

    if state["state"] == "running":
        elapsed = max(0.0, now - started)
        return {
            "status": "running",
            "status_text": "RUNNING",
            "title": title,
            "detail": detail,
            "id": state["id"],
            "pid": pid,
            "elapsed": elapsed,
            "elapsed_text": format_duration(elapsed),
            "exit_code": None,
            "result_text": f"pid {pid}" if pid is not None else "running",
            "footer_note": f"started {time.strftime('%H:%M', time.localtime(started))}",
        }

    elapsed = state["duration"]
    if elapsed is None and state["finished"] is not None:
        elapsed = max(0.0, state["finished"] - started)
    exit_code = state["exit_code"]
    status = "ok" if exit_code == 0 else "fail"
    finished = state["finished"]
    return {
        "status": status,
        "status_text": "FINISHED",
        "title": title,
        "detail": detail,
        "id": state["id"],
        "pid": pid,
        "elapsed": elapsed,
        "elapsed_text": format_duration(elapsed),
        "exit_code": exit_code,
        "result_text": f"exit {exit_code}",
        "footer_note": (
            f"finished {time.strftime('%H:%M', time.localtime(finished))}"
            if finished is not None
            else ""
        ),
    }


def demo_state(kind, now=None):
    now = time.time() if now is None else now
    if kind == "running":
        return {
            "id": "demo-build",
            "command": "cargo build --release --all-features",
            "pid": 4242,
            "state": "running",
            "started": now - 83.0,
            "finished": None,
            "exit_code": None,
            "duration": None,
        }
    if kind == "ok":
        duration = 247.0
        return {
            "id": "demo-backup",
            "command": "rsync -a --delete ~/src /run/media/backup",
            "pid": 4243,
            "state": "exited",
            "started": now - duration,
            "finished": now,
            "exit_code": 0,
            "duration": duration,
        }
    duration = 193.0
    return {
        "id": "demo-test",
        "command": "cargo test --all-features",
        "pid": 4244,
        "state": "exited",
        "started": now - duration,
        "finished": now,
        "exit_code": 101,
        "duration": duration,
    }


def dump_payload(state, error, state_path, now=None):
    display = derive_display(state, now)
    payload = {
        "ok": state is not None,
        "state_path": state_path,
        "error": error,
        "id": None,
        "command": None,
        "pid": None,
        "state": None,
        "started": None,
        "finished": None,
        "exit_code": None,
        "duration": None,
        "cwd": None,
    }
    if state is not None:
        payload.update(state)
    payload["display"] = display
    return payload


class DemoStateFile:
    def __init__(self, kind):
        self.directory = tempfile.mkdtemp(prefix="ultrabolic-terminal-demo-")
        self.path = os.path.join(self.directory, "job.json")
        self._clean = True
        self.write(kind)
        atexit.register(self.cleanup)

    def write(self, kind):
        state = demo_state(kind)
        temporary = self.path + ".tmp"
        with open(temporary, "w", encoding="utf-8") as handle:
            json.dump(state, handle)
        os.replace(temporary, self.path)

    def cleanup(self):
        if not self._clean:
            return
        self._clean = False
        try:
            os.unlink(self.path)
        except OSError:
            pass
        try:
            os.rmdir(self.directory)
        except OSError:
            pass


def _replace_status_class(widget, status):
    for name in STATUS_CLASSES:
        widget.remove_css_class(name)
    widget.add_css_class(f"status-{status}")


class TerminalWindow(Gtk.ApplicationWindow):
    def __init__(self, app, state_path, process_pid=None):
        super().__init__(application=app, title="Ultrabolic job")
        self.state_path = state_path
        self.process_pid = process_pid
        self.set_default_size(DEFAULT_WIDTH, DEFAULT_HEIGHT)
        # Request the card size for the first frame; some compositors map a new
        # toplevel at its minimum size. The map handler relaxes the minimum so
        # the slot can still be resized after it is placed.
        self.set_size_request(DEFAULT_WIDTH, DEFAULT_HEIGHT)
        self.set_resizable(True)
        self.set_decorated(False)
        self.add_css_class("job-card")
        self.connect("map", self._on_map)
        self._build_ui()
        self._refresh()

        key = Gtk.EventControllerKey()
        key.connect("key-pressed", self._on_key)
        self.add_controller(key)
        GLib.timeout_add(TICK_MS, self._tick)

    def _build_ui(self):
        root = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=4)
        root.set_margin_top(14)
        root.set_margin_bottom(12)
        root.set_margin_start(16)
        root.set_margin_end(16)
        self.set_child(root)

        header = Gtk.Box(orientation=Gtk.Orientation.HORIZONTAL, spacing=6)
        header.add_css_class("job-header")
        self.status_dot = Gtk.Label(label="●")
        self.status_dot.add_css_class("status-dot")
        self.status_dot.set_valign(Gtk.Align.CENTER)
        self.status_text = Gtk.Label(label="IDLE")
        self.status_text.add_css_class("status-text")
        self.status_text.set_xalign(0.0)
        self.job_id = Gtk.Label(label="")
        self.job_id.add_css_class("job-id")
        self.job_id.set_xalign(1.0)
        self.job_id.set_hexpand(True)
        self.job_id.set_ellipsize(Pango.EllipsizeMode.END)
        self.job_id.set_single_line_mode(True)
        header.append(self.status_dot)
        header.append(self.status_text)
        header.append(self.job_id)
        root.append(header)

        self.name = Gtk.Label(label="No job state")
        self.name.add_css_class("job-name")
        self.name.set_xalign(0.0)
        self.name.set_hexpand(True)
        self.name.set_ellipsize(Pango.EllipsizeMode.END)
        self.name.set_single_line_mode(True)
        self.name.set_max_width_chars(30)
        root.append(self.name)

        self.command = Gtk.Label(label="")
        self.command.add_css_class("job-command")
        self.command.set_xalign(0.0)
        self.command.set_hexpand(True)
        self.command.set_ellipsize(Pango.EllipsizeMode.END)
        self.command.set_single_line_mode(True)
        self.command.set_max_width_chars(42)
        root.append(self.command)

        self.timer = Gtk.Label(label="--:--")
        self.timer.add_css_class("timer")
        self.timer.set_xalign(0.0)
        self.timer.set_valign(Gtk.Align.CENTER)
        self.timer.set_vexpand(True)
        root.append(self.timer)

        footer = Gtk.Box(orientation=Gtk.Orientation.HORIZONTAL, spacing=6)
        self.result_icon = Gtk.Label(label="")
        self.result_icon.add_css_class("result-icon")
        self.result_icon.set_valign(Gtk.Align.CENTER)
        self.result_text = Gtk.Label(label="")
        self.result_text.add_css_class("result-text")
        self.result_text.set_xalign(0.0)
        self.result_text.set_ellipsize(Pango.EllipsizeMode.END)
        self.result_text.set_single_line_mode(True)
        self.footer_note = Gtk.Label(label="")
        self.footer_note.add_css_class("footer-note")
        self.footer_note.set_xalign(1.0)
        self.footer_note.set_hexpand(True)
        self.footer_note.set_ellipsize(Pango.EllipsizeMode.END)
        self.footer_note.set_single_line_mode(True)
        footer.append(self.result_icon)
        footer.append(self.result_text)
        footer.append(self.footer_note)
        root.append(footer)

    def _on_map(self, _widget):
        GLib.timeout_add(250, self._relax_minimum_size)
        return False

    def _relax_minimum_size(self):
        self.set_size_request(MIN_WIDTH, MIN_HEIGHT)
        return False

    def _on_key(self, _controller, keyval, _keycode, _state):
        if keyval == Gdk.KEY_Escape:
            self.close()
            return True
        return False

    def _tick(self):
        self._refresh()
        return True

    def _refresh(self):
        if self.process_pid:
            state, error = load_process_state(self.process_pid)
        else:
            state, error = load_state(self.state_path)
        display = derive_display(state)

        if state is None:
            if self.process_pid:
                display["detail"] = "Process is gone" if error == "missing" else "Cannot read process"
            elif error == "missing":
                display["detail"] = "Waiting for job state file"
            elif error == "malformed":
                display["detail"] = "State file is incomplete"
            elif error == "unreadable":
                display["detail"] = "State file is unreadable"
            else:
                display["detail"] = "Pass --state PATH or set ULTRABOLIC_JOB_STATE"
            display["footer_note"] = ""

        self.status_text.set_text(display["status_text"])
        self.status_dot.set_text("●")
        _replace_status_class(self.status_text, display["status"])
        _replace_status_class(self.status_dot, display["status"])
        _replace_status_class(self.result_icon, display["status"])
        _replace_status_class(self.result_text, display["status"])

        fallback_id = f"pid {self.process_pid}" if self.process_pid else (
            Path(self.state_path).name if self.state_path else ""
        )
        self.job_id.set_text(display["id"] or fallback_id)
        self.name.set_text(display["title"])
        self.command.set_text(display["detail"] or " ")
        self.command.set_tooltip_text(display["detail"] or None)
        self.name.set_tooltip_text(display["title"] or None)
        self.timer.set_text(display["elapsed_text"])
        self.footer_note.set_text(display["footer_note"])

        icons = {"ok": "✓", "fail": "✕", "running": "●", "unknown": "·"}
        self.result_icon.set_text(icons[display["status"]])
        self.result_text.set_text(display["result_text"])
        self.set_title(f"Job · {display['title']}")


def _install_signal_handlers(app, cleanup):
    def handle(_signum, _frame):
        cleanup()
        GLib.idle_add(app.quit)

    for signum in (signal.SIGTERM, signal.SIGINT):
        try:
            signal.signal(signum, handle)
        except (OSError, ValueError):
            pass


def build_parser():
    parser = argparse.ArgumentParser(
        description="Show a terminal's foreground process as a compact GTK4 card."
    )
    parser.add_argument(
        "--state",
        metavar="PATH",
        default=os.environ.get("ULTRABOLIC_JOB_STATE") or None,
        help="job state JSON (default: $ULTRABOLIC_JOB_STATE)",
    )
    parser.add_argument(
        "--pid",
        type=int,
        default=_env_int("ULTRABOLIC_WIDGET_PID"),
        help="terminal client PID whose foreground process to show "
        "(default: $ULTRABOLIC_WIDGET_PID)",
    )
    parser.add_argument(
        "--demo",
        choices=("running", "ok", "fail"),
        help="render a temporary demonstration state",
    )
    parser.add_argument(
        "--dump",
        action="store_true",
        help="print the parsed state as JSON and exit without a GUI",
    )
    return parser


def main(argv=None):
    args = build_parser().parse_args(argv)

    demo = DemoStateFile(args.demo) if args.demo else None
    state_path = demo.path if demo else args.state
    process_pid = None if (demo is not None or state_path) else args.pid
    source = f"pid:{process_pid}" if process_pid else state_path

    if args.dump:
        state, error = (
            load_process_state(process_pid) if process_pid else load_state(state_path)
        )
        print(json.dumps(dump_payload(state, error, source), indent=2))
        return 0

    app = Gtk.Application(application_id=APP_ID, flags=Gio.ApplicationFlags.NON_UNIQUE)
    GLib.set_application_name("Ultrabolic job widget")

    def activate(application):
        provider = Gtk.CssProvider()
        provider.load_from_data(CSS)
        display = Gdk.Display.get_default()
        Gtk.StyleContext.add_provider_for_display(
            display, provider, Gtk.STYLE_PROVIDER_PRIORITY_APPLICATION
        )
        window = TerminalWindow(application, state_path, process_pid)
        window.set_visible(True)

    app.connect("activate", activate)
    if demo is not None:
        _install_signal_handlers(app, demo.cleanup)
        app.connect("shutdown", lambda _app: demo.cleanup())

    return app.run([sys.argv[0]])


if __name__ == "__main__":
    raise SystemExit(main())
