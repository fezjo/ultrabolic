"""Shared helpers for the Hyprland live tests.

The harness starts a private nested Hyprland on the host compositor. That keeps
the tests deterministic and away from the user's real monitors, while still
exercising the real renderer, screencopy path and input stack.
"""

from __future__ import annotations

import fcntl
import json
import os
import shutil
import re
import signal
import subprocess
import time
from pathlib import Path

from PIL import Image

REPO = Path(__file__).resolve().parents[3]
CLIENT_DIR = REPO / "common" / "test-client"
CLIENT = CLIENT_DIR / "build" / "ultrabolic-test-client"
VPOINTER = CLIENT_DIR / "build" / "ultrabolic-vpointer"
WINDOW_CAPTURE = CLIENT_DIR / "build" / "ultrabolic-window-capture"
LAYER = CLIENT_DIR / "build" / "ultrabolic-layer"
PLUGIN = REPO / "ports" / "hyprland" / "build" / "ultrabolic.so"

TEST_BG = (255, 0, 255)  # magenta

PIXEL_TL = (0, 255, 0)
PIXEL_TR = (255, 255, 0)
PIXEL_BL = (0, 255, 255)


class HarnessError(RuntimeError):
    pass


def wait_until(predicate, timeout=5.0, interval=0.05, what="condition"):
    deadline = time.monotonic() + timeout
    last = None
    while time.monotonic() < deadline:
        try:
            value = predicate()
            if value:
                return value
            last = value
        except Exception as exc:  # noqa: BLE001 - report the last failure
            last = exc
        time.sleep(interval)
    raise HarnessError(f"timed out waiting for {what} (last={last!r})")


class HyprlandSession:
    def __init__(self, runtime: Path | None = None, keep: bool = False, log_path: Path | None = None, transform: int = 0, scale: str = "1"):
        self.runtime = runtime or Path(os.environ.get("ULTRABOLIC_TEST_RUNTIME", "/tmp/ubt/runtime"))
        self.keep = keep
        self.log_path = log_path or (self.runtime.parent / "hyprland.log")
        self.transform = transform
        self.scale = scale
        self.proc: subprocess.Popen | None = None
        self.signature: str | None = None
        self.wayland: Path | None = None
        self.processes: list[subprocess.Popen] = []
        self.vpointer: subprocess.Popen | None = None
        self.nested_host_window: str | None = None
        self.host_output: str | None = None
        self.host_focus_before: str | None = None
        self.host_workspace_before: str | None = None
        self.host_workspace_before_name: str | None = None
        self.host_monitor_before: str | None = None
        self._host_clients_before: set[str] = set()
        self._lock_fd: int | None = None
        self._host_plugin_loaded: bool | None = None

    # ── lifecycle ──────────────────────────────────────────────────────────

    def _host_wayland(self) -> str:
        """Pick a host compositor that a nested Hyprland can actually use.

        Hyprland's Wayland backend binds wl_compositor v6. Some hosts (Umbriel
        currently) only advertise v5 and make the nested compositor abort, so
        probe every socket and keep the one that exposes v6.
        """
        override = os.environ.get("ULTRABOLIC_HOST_WAYLAND")
        if override:
            if override.startswith("/"):
                return override
            runtime = os.environ.get("XDG_RUNTIME_DIR", f"/run/user/{os.getuid()}")
            return str(Path(runtime) / override)

        runtime = os.environ.get("XDG_RUNTIME_DIR", f"/run/user/{os.getuid()}")
        candidates = []
        current = os.environ.get("WAYLAND_DISPLAY")
        if current:
            candidates.append(current if current.startswith("/") else str(Path(runtime) / current))
        for path in sorted(Path(runtime).glob("wayland-*")):
            if path.suffix == ".lock" or not path.is_socket():
                continue
            if str(path) not in candidates:
                candidates.append(str(path))

        for candidate in candidates:
            try:
                proc = subprocess.run(
                    ["wayland-info"],
                    env={**os.environ, "WAYLAND_DISPLAY": candidate},
                    capture_output=True,
                    text=True,
                    timeout=5,
                )
            except Exception:
                continue
            if proc.returncode != 0:
                continue
            match = re.search(r"interface: 'wl_compositor',\s+version:\s+(\d+)", proc.stdout)
            if match and int(match.group(1)) >= 6:
                return candidate

        raise HarnessError(
            "no host Wayland socket advertises wl_compositor >= 6; set ULTRABOLIC_HOST_WAYLAND"
        )

    def _host_env(self):
        env = os.environ.copy()
        env["XDG_RUNTIME_DIR"] = os.environ.get("XDG_RUNTIME_DIR", f"/run/user/{os.getuid()}")
        return env

    def _host_hyprland(self):
        """Return (env, wl_socket) for the host Hyprland instance, if any."""
        try:
            proc = subprocess.run(
                ["hyprctl", "instances", "-j"],
                env=self._host_env(),
                capture_output=True,
                text=True,
                timeout=5,
            )
            instances = json.loads(proc.stdout) if proc.returncode == 0 and proc.stdout.strip() else []
            wanted = Path(self._host_wayland()).name
        except Exception:
            return None
        for instance in instances:
            if instance.get("wl_socket") == wanted:
                env = self._host_env()
                env["HYPRLAND_INSTANCE_SIGNATURE"] = instance["instance"]
                return env, wanted
        return None

    def _host_clients(self, host_env):
        proc = subprocess.run(["hyprctl", "-j", "clients"], env=host_env, capture_output=True, text=True, timeout=10)
        if proc.returncode != 0:
            return []
        return json.loads(proc.stdout) if proc.stdout.strip() else []

    def _host_monitors(self, host_env):
        proc = subprocess.run(["hyprctl", "-j", "monitors"], env=host_env, capture_output=True, text=True, timeout=10)
        if proc.returncode != 0 or not proc.stdout.strip():
            return []
        try:
            return json.loads(proc.stdout)
        except json.JSONDecodeError:
            return []

    @staticmethod
    def _logical_monitor_box(monitor):
        width, height = int(monitor.get("width", 0) or 0), int(monitor.get("height", 0) or 0)
        if int(monitor.get("transform", 0) or 0) % 2 == 1:
            width, height = height, width
        scale = float(monitor.get("scale", 1) or 1)
        if scale <= 0:
            scale = 1.0
        return int(monitor.get("x", 0) or 0), int(monitor.get("y", 0) or 0), round(width / scale), round(height / scale)

    def _remove_stale_host_outputs(self, host_env):
        """Remove headless outputs left behind by a killed test run.

        A run that is SIGKILLed (or a `timeout` that lands after the graceful
        window) never reaches `stop()`, leaving its `UBT-<pid>` output in the
        user's layout. The output adds a workspace and, worse, a monitor edge
        next to the real one: a window dragged into a horizontal stash lands on
        that output's workspace, where the field has no stash on the facing side
        (it renders at 1:1) and the widget trigger can never fire. Remove any
        `UBT-*` output whose owning process is gone before creating our own.
        """
        for monitor in self._host_monitors(host_env):
            name = monitor.get("name", "")
            if not name.startswith("UBT-"):
                continue
            pid = name[len("UBT-"):]
            if not pid.isdigit():
                continue
            try:
                os.kill(int(pid), 0)
            except ProcessLookupError:
                pass
            except PermissionError:
                continue
            else:
                continue
            proc = subprocess.run(
                ["hyprctl", "output", "remove", name], env=host_env, capture_output=True, text=True, timeout=10
            )
            if proc.returncode == 0:
                print(f"harness: removed stale host output {name}")

    def _prepare_host_output(self, host_env, output):
        """Keep the private test output out of the host's horizontal row.

        Hyprland auto-places a new headless output to the right of the user's
        monitor. The field's stash is horizontal, so an output there silently
        turns a stash drag into a move to another workspace. Create the monitor
        rule *before* the output exists: it then maps below the host layout, and
        the user's existing monitors are not re-evaluated or moved. Horizontal
        drags on the real monitor cannot reach it; vertical dragging is not
        clamped by the field, so nothing changes for the drag-bounds rule.
        """
        others = [self._logical_monitor_box(m) for m in self._host_monitors(host_env) if m.get("name") != output]
        if not others:
            return
        x = min(bx for bx, _, _, _ in others)
        y = max(by + bh for _, by, _, bh in others)
        rule = f'hl.monitor({{output="{output}", mode="1920x1080", position="{x}x{y}", scale="1"}})'
        subprocess.run(["hyprctl", "eval", rule], env=host_env, capture_output=True, text=True, timeout=10)

    def _host_dispatch(self, host_env, lua):
        try:
            subprocess.run(["hyprctl", "dispatch", lua], env=host_env, capture_output=True, text=True, timeout=10)
        except Exception:
            return

    def _make_nested_floating(self):
        """Float and size the nested compositor window on the host.

        Without this, the nested output inherits the host tiling layout, so its
        size changes with whatever the master session happens to be doing.
        """
        host = self._host_hyprland()
        if not host:
            return
        host_env, wl_socket = host
        target = None
        deadline = time.monotonic() + 10.0
        while time.monotonic() < deadline and not target:
            for client in self._host_clients(host_env):
                if client.get("address") in self._host_clients_before:
                    continue
                title = (client.get("title") or "").lower()
                cls = (client.get("class") or "").lower()
                if wl_socket.lower() in title or "aquamarine" in cls or "hyprland" in cls:
                    target = client
                    break
            if not target:
                time.sleep(0.1)
        if not target:
            return

        address = target["address"]
        # Address-targeted dispatches: never focus the nested window on the
        # host. Focusing would steal the user's keyboard/pointer from whatever
        # they are doing while the tests run.
        if not target.get("floating"):
            self._host_dispatch(host_env, f'hl.dsp.window.float({{action="toggle",window="address:{address}"}})')
        self._host_dispatch(host_env, f'hl.dsp.window.resize({{x=1280,y=720,window="address:{address}"}})')
        if self.host_output:
            # Keep the nested compositor on a private headless output: it is
            # never occluded by the user's windows, so frame callbacks keep
            # flowing and the test output does not disturb the master session.
            self._host_dispatch(host_env, f'hl.dsp.window.move({{monitor="{self.host_output}",window="address:{address}"}})')
        else:
            self._host_dispatch(host_env, f'hl.dsp.window.move({{x=80,y=80,window="address:{address}"}})')
        self.nested_host_window = address

    def _host_damage(self):
        """Damage the host headless output without touching host focus."""
        host = self._host_hyprland()
        if not host:
            return
        env, _ = host
        if self._host_plugin_loaded is None:
            try:
                listed = subprocess.run(["hyprctl", "plugin", "list"], env=env, capture_output=True, text=True, timeout=5)
                self._host_plugin_loaded = "ultrabolic" in listed.stdout
            except Exception:
                self._host_plugin_loaded = False
        if self._host_plugin_loaded:
            subprocess.run(["hyprctl", "ultrabolic", "damage"], env=env, capture_output=True, text=True, timeout=5)

    def _host_poke(self):
        """Force one host frame so the nested compositor gets frame callbacks.

        A Wayland compositor nested inside another one only renders when its
        host surface is painted. If the host is idle, screencopy inside the
        nested compositor can wait forever for a frame.
        """
        host = self._host_hyprland()
        if not host:
            return
        env, _ = host
        address = self.nested_host_window
        if not address:
            # The nested window was not found (or has not mapped yet). If the
            # host runs the plugin, a full damage still forces a host frame.
            self._host_damage()
            return
        self._host_dispatch(env, f'hl.dsp.window.move({{x=1,y=0,relative=true,window="address:{address}"}})')
        self._host_dispatch(env, f'hl.dsp.window.move({{x=-1,y=0,relative=true,window="address:{address}"}})')

    def _restore_host_focus(self):
        """Give focus back only when the test holds it.

        The suite records the user's focus at start, but must not drag them
        back if they have moved to another workspace while it ran. Restore only
        while the active monitor is the private test output or the nested
        compositor window itself.
        """
        snapshot = self._current_host_focus()
        if not snapshot or not self._test_owns_focus(snapshot):
            return
        self._apply_host_focus(self._start_focus())

    def _start_focus(self):
        return {
            "monitor": self.host_monitor_before,
            "workspace": self.host_workspace_before,
            "workspace_name": self.host_workspace_before_name,
            "window": self.host_focus_before,
        }

    def _host_query(self, env, command):
        try:
            proc = subprocess.run(["hyprctl", "-j", command], env=env, capture_output=True, text=True, timeout=5)
        except Exception:
            return None
        if proc.returncode != 0 or not proc.stdout.strip():
            return None
        try:
            return json.loads(proc.stdout)
        except json.JSONDecodeError:
            return None

    def _host_focus_snapshot(self, env):
        workspace = self._host_query(env, "activeworkspace")
        window = self._host_query(env, "activewindow")
        workspace = workspace if isinstance(workspace, dict) else {}
        window = window if isinstance(window, dict) else {}
        if not workspace and not window:
            return None
        return {
            "monitor": workspace.get("monitor"),
            "workspace": workspace.get("address") or workspace.get("name"),
            "workspace_name": workspace.get("name"),
            "window": window.get("address"),
            "window_class": window.get("class"),
            "window_title": window.get("title"),
        }

    def _current_host_focus(self):
        try:
            host = self._host_hyprland()
            if not host:
                return None
            return self._host_focus_snapshot(host[0])
        except Exception:
            return None

    def _test_owns_focus(self, snapshot):
        if self.host_output is not None and snapshot.get("monitor") == self.host_output:
            return True
        if self.nested_host_window is not None and snapshot.get("window") == self.nested_host_window:
            return True
        if self.nested_host_window is None and snapshot.get("window") not in self._host_clients_before:
            # The host window was not found by title/class. Fall back to the
            # same match, but only for a client that appeared after the test
            # started, so another nested session is not mistaken for ours.
            try:
                socket = Path(self._host_wayland()).name.lower()
            except Exception:
                socket = ""
            title = (snapshot.get("window_title") or "").lower()
            klass = (snapshot.get("window_class") or "").lower()
            return (bool(socket) and socket in title) or "aquamarine" in klass or "hyprland" in klass
        return False

    def _apply_host_focus(self, snapshot):
        """Focus the recorded window, or its monitor and workspace."""
        if not snapshot:
            return
        try:
            host = self._host_hyprland()
            if not host:
                return
            env, _ = host
            current = self._host_focus_snapshot(env)
            if current:
                if snapshot.get("window") and current.get("window") == snapshot.get("window"):
                    return
                if not snapshot.get("window"):
                    target = snapshot.get("workspace") or snapshot.get("workspace_name")
                    if current.get("monitor") == snapshot.get("monitor") and current.get("workspace") == target:
                        return
            if snapshot.get("window") and self._host_window_exists(env, snapshot["window"]):
                # Focusing the window restores its monitor and workspace,
                # including a special workspace that `activeworkspace` reports
                # as the regular workspace underneath.
                self._host_dispatch(env, f'hl.dsp.focus({{window="address:{snapshot["window"]}"}})')
                return
            if snapshot.get("monitor"):
                self._host_dispatch(env, f'hl.dsp.focus({{monitor={self._lua_string(snapshot["monitor"])}}})')
            workspace = snapshot.get("workspace") or snapshot.get("workspace_name")
            if workspace:
                self._host_dispatch(env, f'hl.dsp.focus({{workspace={self._lua_string(workspace)}}})')
        except Exception:
            return

    @staticmethod
    def _lua_string(value):
        return '"' + str(value).replace("\\", "\\\\").replace('"', '\\"') + '"'

    def _host_window_exists(self, env, address):
        try:
            clients = self._host_clients(env)
        except Exception:
            return False
        return any(client.get("address") == address for client in clients)

    def _write_config(self) -> Path:
        config = self.runtime.parent / "hyprland.lua"
        config.write_text(
            f"""
hl.monitor({{
    output    = "",
    mode      = "1280x720",
    position  = "auto",
    scale     = "{self.scale}",
    transform = {self.transform},
}})

hl.config({{
    general = {{
        border_size = 0,
        gaps_in     = 0,
        gaps_out    = 0,
        col         = {{ active_border = "rgb(00ff00)", inactive_border = "rgb(00ff00)" }},
        resize_on_border = true,
    }},
    decoration = {{
        rounding = 0,
        shadow   = {{ enabled = false }},
        blur     = {{ enabled = false }},
    }},
    animations = {{ enabled = false }},
    misc = {{
        background_color         = "rgb(ff00ff)",
        disable_hyprland_logo    = true,
        disable_splash_rendering = true,
        disable_autoreload       = true,
        disable_xdg_env_checks   = true,
        disable_hyprland_guiutils_check = true,
        disable_watchdog_warning = true,
        disable_scale_notification = true,
    }},
    input = {{
        follow_mouse = 0,
    }},
}})

hl.bind("SUPER + mouse:272", hl.dsp.window.drag(), {{ mouse = true }})
"""
        )
        return config

    def clear_config_files(self):
        for path in (
            self.runtime.parent / "ultrabolic.toml",
            self.runtime.parent / "config" / "ultrabolic" / "config.toml",
        ):
            path.unlink(missing_ok=True)

    def start(self):
        self.runtime.parent.mkdir(parents=True, exist_ok=True)
        # One suite at a time across every runtime: concurrent suites create
        # host outputs and inject input into the same compositor.
        self._lock_fd = os.open("/tmp/ultrabolic-live-suite.lock", os.O_CREAT | os.O_RDWR, 0o600)
        try:
            fcntl.flock(self._lock_fd, fcntl.LOCK_EX | fcntl.LOCK_NB)
        except BlockingIOError:
            os.close(self._lock_fd)
            self._lock_fd = None
            raise HarnessError("another live test session is running")
        self.clear_config_files()
        if self.runtime.exists():
            shutil.rmtree(self.runtime)
        self.runtime.mkdir(parents=True)
        os.chmod(self.runtime, 0o700)
        (self.runtime.parent / "config").mkdir(exist_ok=True)
        (self.runtime.parent / "cache").mkdir(exist_ok=True)

        host = self._host_hyprland()
        self._host_clients_before = set()
        self.host_output = None
        self.host_focus_before = None
        self.host_workspace_before = None
        self.host_workspace_before_name = None
        self.host_monitor_before = None
        if host:
            host_env = host[0]
            try:
                self._host_clients_before = {c["address"] for c in self._host_clients(host_env)}
            except Exception:
                pass
            snapshot = self._host_focus_snapshot(host_env)
            if snapshot:
                self.host_focus_before = snapshot["window"]
                self.host_workspace_before = snapshot["workspace"] or snapshot["workspace_name"]
                self.host_workspace_before_name = snapshot["workspace_name"]
                self.host_monitor_before = snapshot["monitor"]
            self._remove_stale_host_outputs(host_env)
            output = f"UBT-{os.getpid()}"
            self._prepare_host_output(host_env, output)
            proc = subprocess.run(
                ["hyprctl", "output", "create", "headless", output],
                env=host_env,
                capture_output=True,
                text=True,
                timeout=10,
            )
            if proc.returncode == 0 and "ok" in proc.stdout.lower():
                self.host_output = output
                time.sleep(0.2)
        self.nested_host_window = None

        config = self._write_config()
        self.log_path.parent.mkdir(parents=True, exist_ok=True)
        log = self.log_path.open("wb")
        env = os.environ.copy()
        env.update(
            {
                "XDG_RUNTIME_DIR": str(self.runtime),
                "XDG_CONFIG_HOME": str(self.runtime.parent / "config"),
                "XDG_CACHE_HOME": str(self.runtime.parent / "cache"),
                "WAYLAND_DISPLAY": self._host_wayland(),
                "HYPRLAND_NO_SD_NOTIFY": "1",
                "XDG_CURRENT_DESKTOP": "Hyprland",
            }
        )
        hyprland = shutil.which("Hyprland")
        if not hyprland:
            raise HarnessError("Hyprland binary not found")

        self.proc = subprocess.Popen(
            [hyprland, "--config", str(config)],
            env=env,
            stdout=log,
            stderr=subprocess.STDOUT,
            stdin=subprocess.DEVNULL,
            start_new_session=True,
        )
        try:
            signature_dir = wait_until(self._find_instance, timeout=10, what="Hyprland instance socket")
            self.signature = signature_dir.name
            self.wayland = wait_until(self._find_wayland_socket, timeout=10, what="nested Wayland socket")
            wait_until(lambda: self.hyprctl("version", as_json=False) is not None, timeout=10, what="hyprctl")
            wait_until(lambda: self.monitors(), timeout=10, what="monitor")
            self._make_nested_floating()
            self._restore_host_focus()
            wait_until(lambda: self.monitors(), timeout=10, what="monitor after float")
        except Exception:
            self.stop()
            raise

    def _find_instance(self):
        if self.proc and self.proc.poll() is not None:
            raise HarnessError(f"nested Hyprland exited with {self.proc.returncode}")
        for d in (self.runtime / "hypr").glob("*"):
            if (d / ".socket.sock").exists():
                return d
        return None

    def _find_wayland_socket(self):
        # Hyprland picks the first free wayland-N in its runtime dir.
        for p in sorted(self.runtime.glob("wayland-*")):
            if p.is_socket():
                return p
        return None

    def stop(self):
        # A start() that failed before taking the lock must not delete the
        # config or runtime of the suite that does own them.
        if self._lock_fd is None and self.proc is None and not self.processes and self.vpointer is None and self.host_output is None:
            return

        # Remember where the user is now. Tearing down the nested window and its
        # output can make Hyprland fall back to the focus from before the test,
        # so restore this snapshot afterwards instead of the start state.
        user_focus = self._current_host_focus()
        test_owns = user_focus is not None and self._test_owns_focus(user_focus)
        start_focus = self._start_focus()
        for client in list(self.processes):
            self._terminate(client)
        self.processes.clear()
        if self.vpointer:
            self._terminate(self.vpointer)
            self.vpointer = None
        if self.proc and self.proc.poll() is None:
            try:
                self.hyprctl("dispatch exit", as_json=False)
            except Exception:
                pass
            try:
                self.proc.wait(timeout=5)
            except subprocess.TimeoutExpired:
                try:
                    self.proc.kill()
                    self.proc.wait(timeout=5)
                except Exception:
                    pass
        self.proc = None

        if self.host_output:
            host = self._host_hyprland()
            if host:
                host_env, _ = host
                try:
                    subprocess.run(
                        ["hyprctl", "output", "remove", self.host_output],
                        env=host_env,
                        capture_output=True,
                        text=True,
                        timeout=10,
                    )
                except Exception:
                    pass
            self.host_output = None

        # When the test owned focus, the user's current focus is the nested
        # window or output; restore the state from before the test instead.
        self._apply_host_focus(start_focus if test_owns or user_focus is None else user_focus)
        self.nested_host_window = None

        self.clear_config_files()
        if not self.keep and self.runtime.exists():
            shutil.rmtree(self.runtime, ignore_errors=True)
        if self._lock_fd is not None:
            fcntl.flock(self._lock_fd, fcntl.LOCK_UN)
            os.close(self._lock_fd)
            self._lock_fd = None

    @staticmethod
    def _terminate(proc: subprocess.Popen):
        if proc.poll() is not None:
            return
        proc.terminate()
        try:
            proc.wait(timeout=3)
        except subprocess.TimeoutExpired:
            proc.kill()
            proc.wait(timeout=3)

    # ── control ────────────────────────────────────────────────────────────

    def env(self) -> dict:
        env = os.environ.copy()
        env.update(
            {
                "XDG_RUNTIME_DIR": str(self.runtime),
                "HYPRLAND_INSTANCE_SIGNATURE": self.signature or "",
                "WAYLAND_DISPLAY": str(self.wayland),
            }
        )
        return env

    def hyprctl(self, *args, as_json=True):
        command = ["hyprctl"]
        if as_json:
            command.append("-j")
        command.extend(args)
        proc = subprocess.run(command, env=self.env(), capture_output=True, text=True, timeout=10)
        if proc.returncode != 0:
            raise HarnessError(f"hyprctl {' '.join(args)} failed: {proc.stderr.strip()}")
        out = proc.stdout
        if not as_json:
            return out
        return json.loads(out) if out.strip() else None

    def clients(self):
        return self.hyprctl("clients")

    def layers(self):
        return self.hyprctl("layers")

    def start_layer(self, namespace, edge="left", exclusive=0, width=40, height=0, margin=0):
        argv = [
            str(LAYER),
            "--namespace", namespace,
            "--edge", edge,
            "--exclusive", str(exclusive),
            "--width", str(width),
            "--height", str(height),
            "--margin", str(margin),
        ]
        proc = subprocess.Popen(argv, env=self.env(), stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        self.processes.append(proc)
        return proc

    def monitors(self):
        return self.hyprctl("monitors")

    def monitor(self):
        return self.monitors()[0]

    def logical_size(self):
        mon = self.monitor()
        width, height = mon["width"], mon["height"]
        if mon.get("transform", 0) % 2 == 1:
            width, height = height, width
        scale = float(mon.get("scale", 1) or 1)
        return round(width / scale), round(height / scale)

    def plugin_load(self, path: Path):
        self.hyprctl("plugin", "load", str(path), as_json=False)

    def plugin_unload(self, path: Path):
        self.hyprctl("plugin", "unload", str(path), as_json=False)

    def dispatch(self, lua: str):
        self.hyprctl("dispatch", lua, as_json=False)

    def ultrabolic(self, *args):
        return self.hyprctl("ultrabolic", *args, as_json=False).strip()

    # ── windows ────────────────────────────────────────────────────────────

    def launch_client(self, width=400, height=300, app_id="ultrabolic-test", title="ultrabolic-test", log_name="client", geometry_inset=0):
        events = self.runtime.parent / f"{log_name}-events.jsonl"
        state = self.runtime.parent / f"{log_name}-state.txt"
        log = self.runtime.parent / f"{log_name}.log"
        for p in (events, state, log):
            p.unlink(missing_ok=True)

        env = self.env()
        env["WAYLAND_DISPLAY"] = str(self.wayland)
        logf = log.open("wb")
        proc = subprocess.Popen(
            [
                str(CLIENT),
                "--width",
                str(width),
                "--height",
                str(height),
                "--app-id",
                app_id,
                "--title",
                title,
                "--events",
                str(events),
                "--state",
                str(state),
                "--geometry-inset",
                str(geometry_inset),
            ],
            env=env,
            stdout=logf,
            stderr=subprocess.STDOUT,
            stdin=subprocess.DEVNULL,
            start_new_session=True,
        )
        self.processes.append(proc)

        wait_until(state.exists, timeout=5, what=f"{app_id} state file")
        info = {}
        for line in state.read_text().splitlines():
            if "=" in line:
                key, value = line.split("=", 1)
                info[key] = value

        def mapped():
            for c in self.clients_json():
                if c.get("title") == title or c.get("class") == app_id:
                    return c
            return None

        info["window"] = wait_until(mapped, timeout=5, what=f"{app_id} mapped window")
        info["address"] = info["window"]["address"]
        info["events"] = events
        info["process"] = proc
        return info

    def clients_json(self):
        return self.clients()

    def place(self, address, x, y, width, height, floating=True):
        self.dispatch(f'hl.dsp.focus({{window="address:{address}"}})')
        current = None
        for client in self.clients_json():
            if client["address"] == address:
                current = client
                break
        if current is None:
            raise HarnessError(f"window {address} disappeared before placement")
        # Hyprland's Lua float dispatcher is a toggle even for action="set",
        # so only send it when the desired state differs.
        if bool(current.get("floating")) != floating:
            self.dispatch('hl.dsp.window.float({action="toggle"})')

        def placed():
            for c in self.clients_json():
                if c["address"] == address:
                    if c["at"] == [x, y] and c["size"] == [width, height]:
                        return c
            return None

        # A configure left over from the previous gesture can land after this
        # resize and restore the old width. Retry the geometry once.
        for attempt in range(2):
            self.dispatch(f"hl.dsp.window.resize({{x={width},y={height}}})")
            self.dispatch(f"hl.dsp.window.move({{x={x},y={y}}})")
            try:
                return wait_until(placed, timeout=2.5, what=f"window {address} placed at {x},{y} {width}x{height}")
            except HarnessError:
                if attempt:
                    raise
                time.sleep(0.2)

    def close_client(self, info):
        proc = info.get("process")
        if proc:
            self._terminate(proc)
            if proc in self.processes:
                self.processes.remove(proc)

    # ── capture ────────────────────────────────────────────────────────────

    def hold_super(self, milliseconds=6000):
        env = self.env()
        env["WAYLAND_DISPLAY"] = str(self.wayland)
        return subprocess.Popen(
            ["wtype", "-M", "logo", "-s", str(milliseconds), "-k", "Shift_L"],
            env=env,
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
        )

    def release_super(self):
        env = self.env()
        env["WAYLAND_DISPLAY"] = str(self.wayland)
        subprocess.run(["wtype", "-m", "logo"], env=env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, timeout=5)

    def stop_super(self, proc):
        """Stop the held-modifier process and release Super explicitly.

        Relying on wtype's exit cleanup is fragile when the process is killed.
        An explicit release makes the modifier state deterministic instead of
        letting it depend on how the previous test ended.
        """
        if proc:
            try:
                proc.terminate()
                proc.wait(timeout=2)
            except Exception:
                proc.kill()
        self.release_super()

    def poke_clients(self, settle=True):
        for proc in self.processes:
            if proc.poll() is None:
                try:
                    os.kill(proc.pid, signal.SIGUSR1)
                except ProcessLookupError:
                    pass
        if settle:
            time.sleep(0.08)

    def pump(self, rounds=10):
        """Keep the nested compositor and its host surface rendering."""
        for _ in range(rounds):
            self.poke_clients(settle=False)
            self._host_poke()
            time.sleep(0.02)

    def capture_window(self, app_id: str, path: Path):
        command = [str(WINDOW_CAPTURE), "--app-id", app_id, "--output", str(path)]
        self.pump()
        try:
            proc = subprocess.run(command, env=self.env(), capture_output=True, text=True, timeout=10)
        except subprocess.TimeoutExpired:
            self._host_poke()
            proc = subprocess.run(command, env=self.env(), capture_output=True, text=True, timeout=15)
        if proc.returncode != 0:
            raise HarnessError(f"window capture failed: {proc.stderr.strip()}")
        if proc.stderr.strip():
            print("window capture:", proc.stderr.strip())
        return Image.open(path).convert("RGB")

    def capture(self, path: Path, region: str | None = None):
        command = ["grim"]
        if region:
            command.extend(["-g", region])
        else:
            command.extend(["-o", self.monitor()["name"]])
        command.append(str(path))
        try:
            self.hyprctl("ultrabolic", "damage", as_json=False)
        except Exception:
            pass
        self.pump()
        self._host_damage()
        try:
            proc = subprocess.run(command, env=self.env(), capture_output=True, text=True, timeout=8)
        except subprocess.TimeoutExpired:
            # The nested compositor may have missed its host frame callback.
            try:
                self.hyprctl("ultrabolic", "damage", as_json=False)
            except Exception:
                pass
            self.pump(rounds=20)
            self._host_damage()
            proc = subprocess.run(command, env=self.env(), capture_output=True, text=True, timeout=12)
        if proc.returncode != 0:
            raise HarnessError(f"grim failed: {proc.stderr.strip()}")
        return Image.open(path).convert("RGB")

    # ── virtual pointer ────────────────────────────────────────────────────

    def start_vpointer(self):
        if self.vpointer and self.vpointer.poll() is None:
            return self.vpointer
        logical_w, logical_h = self.logical_size()
        env = self.env()
        env["WAYLAND_DISPLAY"] = str(self.wayland)
        self.vpointer = subprocess.Popen(
            [str(VPOINTER), "--extent", str(logical_w), str(logical_h)],
            env=env,
            stdin=subprocess.PIPE,
            stdout=subprocess.DEVNULL,
            stderr=subprocess.PIPE,
            text=True,
        )
        time.sleep(0.3)
        return self.vpointer

    def pointer(self, *commands):
        proc = self.start_vpointer()
        assert proc.stdin is not None
        for command in commands:
            proc.stdin.write(command + "\n")
        proc.stdin.flush()
        time.sleep(0.15)


# ── image helpers ──────────────────────────────────────────────────────────


def colour_mask(image: Image.Image, colour, tolerance=2):
    import numpy as np

    data = np.asarray(image, dtype=np.int16)
    target = np.array(colour, dtype=np.int16)
    diff = np.abs(data - target).max(axis=2)
    return diff <= tolerance


def find_window_box(image: Image.Image, background=TEST_BG, threshold=45, exclude=None, exclude_tolerance=2):
    """Largest contiguous non-background rectangle, ignoring thin grid lines.

    The nested test output is a solid colour with only the grid and one or two
    test windows. A horizontal scanline through the window therefore contains a
    run far wider than any grid line.

    `exclude` lists colours to treat as background; `exclude_tolerance` widens
    that match, which is useful for blended overlays such as the drag highlight
    row that spans the whole monitor.
    """
    import numpy as np

    data = np.asarray(image, dtype=np.int16)
    target = np.array(background, dtype=np.int16)
    mask = np.abs(data - target).max(axis=2) > threshold
    for colour in exclude or ():
        mask &= np.abs(data - np.array(colour, dtype=np.int16)).max(axis=2) > exclude_tolerance

    best = (0, None, None)  # length, row, x_start
    for y in range(mask.shape[0]):
        row = mask[y]
        if not row.any():
            continue
        # longest run of True in this row
        padded = np.concatenate(([False], row, [False]))
        edges = np.flatnonzero(padded[1:] != padded[:-1])
        starts = edges[0::2]
        ends = edges[1::2]
        lengths = ends - starts
        i = int(np.argmax(lengths))
        length = int(lengths[i])
        if length > best[0]:
            best = (length, y, int(starts[i]))

    if best[1] is None:
        return None

    width, y_probe, _ = best
    # Which rows contain a run of at least 80% of the maximum? That is the
    # window; grid lines never get close.
    rows = []
    for y in range(mask.shape[0]):
        row = mask[y]
        if not row.any():
            continue
        padded = np.concatenate(([False], row, [False]))
        edges = np.flatnonzero(padded[1:] != padded[:-1])
        lengths = edges[1::2] - edges[0::2]
        if len(lengths) and int(lengths.max()) >= width * 0.8:
            rows.append(y)

    if not rows:
        return None
    y0, y1 = min(rows), max(rows)

    # Refine the horizontal extent at the widest scanline in the window.
    row = mask[y_probe]
    padded = np.concatenate(([False], row, [False]))
    edges = np.flatnonzero(padded[1:] != padded[:-1])
    lengths = edges[1::2] - edges[0::2]
    i = int(np.argmax(lengths))
    x0 = int(edges[0::2][i])
    x1 = int(edges[1::2][i]) - 1

    return x0, y0, x1 - x0 + 1, y1 - y0 + 1


def read_new_events(path: Path, offset: int):
    if not path.exists():
        return [], offset
    with path.open("rb") as f:
        f.seek(offset)
        data = f.read()
    text = data.decode("utf-8", "replace")
    events = []
    for line in text.splitlines():
        line = line.strip()
        if line:
            events.append(json.loads(line))
    return events, offset + len(data)


def bbox_of(image: Image.Image, colour, tolerance=2):
    mask = colour_mask(image, colour, tolerance)
    ys, xs = mask.nonzero()
    if len(xs) == 0:
        return None
    return int(xs.min()), int(ys.min()), int(xs.max()), int(ys.max())


def count_colour(image: Image.Image, colour, tolerance=2):
    return int(colour_mask(image, colour, tolerance).sum())


def diff_count(a: Image.Image, b: Image.Image, threshold=6):
    import numpy as np

    da = np.asarray(a, dtype=np.int16)
    db = np.asarray(b, dtype=np.int16)
    if da.shape != db.shape:
        raise HarnessError(f"image sizes differ: {da.shape} vs {db.shape}")
    return int((np.abs(da - db).max(axis=2) > threshold).sum())
