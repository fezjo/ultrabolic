#!/usr/bin/env python3
"""Live Umbriel tests for the ultrabolic port.

Runs a private headless Umbriel on a magenta background with a knowable field
configuration, the shared test-pattern client, and the virtual pointer. Nothing
touches the user's session.

    mise run umbriel:live
    python3 ports/umbriel/tests/run.py --filter scale --keep

The suite is deliberately written against observable behaviour: client geometry
must not change, the drawn box must match the field curve, and pointer/popup
coordinates must be mapped into surface space.
"""

from __future__ import annotations

import argparse
import importlib.util
import json
import os
import re
import shutil
import signal
import subprocess
import sys
import time
import traceback
from pathlib import Path

from PIL import Image

HERE = Path(__file__).resolve().parent
REPO = HERE.parents[2]
CLIENT_DIR = REPO / "common" / "test-client"
CLIENT = CLIENT_DIR / "build" / "ultrabolic-test-client"
VPOINTER = CLIENT_DIR / "build" / "ultrabolic-vpointer"
UMBRIEL = Path(os.environ.get("UMBRIEL_DIR", REPO.parent / "umbriel")) / "build" / "umbriel"

sys.path.insert(0, str(REPO / "ports" / "hyprland" / "tests"))
from harness import bbox_of, count_colour, find_window_box, read_new_events

TEST_BG = (255, 0, 255)
GRID_PIXEL = (255, 27, 255)
POPUP_COLOUR = (160, 0, 255)
HIGHLIGHT_COLOUR = (255, 99, 161)  # #ffb454 at 0.55 over magenta
ARTIFACTS = Path("/tmp/ubt/umbriel")


class TestFailure(AssertionError):
    pass


def expect(condition, message):
    if not condition:
        raise TestFailure(message)


def expect_close(got, want, tolerance, what):
    if abs(got - want) > tolerance:
        raise TestFailure(f"{what}: got {got:.2f}, want {want:.2f} (tol {tolerance})")


def wait_until(predicate, timeout=6.0, interval=0.05, what="condition"):
    deadline = time.monotonic() + timeout
    last = None
    while time.monotonic() < deadline:
        try:
            value = predicate()
            if value:
                return value
            last = value
        except Exception as exc:  # noqa: BLE001
            last = exc
        time.sleep(interval)
    raise TestFailure(f"timed out waiting for {what} (last={last!r})")


def bands(shape, width):
    left, center, right = max(0.0, shape[0]), max(0.0, shape[1]), max(0.0, shape[2])
    total = left + center + right
    if total <= 1e-9:
        return 0.0, width, 0.0
    return width * left / total, width * center / total, width * right / total


def exponent(u):
    return 4.0 * u * u - 5.0 * u * u * u + 2.0 * u * u * u * u


def scale_at(shape, x, width):
    left, center, right = bands(shape, width)
    edge = min(1.0, max(0.02, shape[3]))
    if left > 0 and x < left:
        u = min(1.0, max(0.0, (left - x) / left))
        return edge ** exponent(u)
    focus_end = left + center
    if right > 0 and x > focus_end:
        u = min(1.0, max(0.0, (x - focus_end) / right))
        return edge ** exponent(u)
    return 1.0


class UmbrielSession:
    def __init__(
        self,
        state: Path,
        keep: bool = False,
        scale: float = 1.0,
        transform: str = "normal",
        outputs: int = 1,
    ):
        self.state = state
        self.keep = keep
        self.requested_scale = scale
        self.requested_transform = transform
        self.requested_outputs = outputs
        self.proc = None
        self.socket = None
        self.display = None
        self.output_w = None
        self.output_h = None
        self.output_scale = 1.0
        self.outputs_data = []
        self.log = state / "umbriel.log"
        self.config = state / "umbriel.toml"
        self.ultrabolic_config = state / "xdg" / "umbriel" / "ultrabolic.toml"
        self.clients = {}

    # ── lifecycle ──────────────────────────────────────────────────────────

    def write_config(
        self,
        grid_mode="highlight",
        widget_rule=None,
        widget_match="ultrabolic-test",
        field_enabled=True,
        widget_process=None,
        widget_title=None,
    ):
        umbriel = """
[general]
mod_key = "Alt"
show_cheatsheet = false

[appearance]
border_width = 0
outer_border_width = 0
corner_radius = 0

[appearance.shadow]
enabled = false

[appearance.blur]
enabled = false

[appearance.title_bar]
mode = "off"

[animation]
enabled = false

[colors]
backdrop = "#ff00ffff"

[layout]
mode = "ultrabolic"

[output.HEADLESS-1]
position = [0, 0]
"""
        if self.requested_scale != 1.0:
            umbriel += f"scale = {self.requested_scale}\n"
        if self.requested_transform != "normal":
            umbriel += f'transform = "{self.requested_transform}"\n'
        if self.requested_outputs > 1:
            umbriel += """
[output.HEADLESS-2]
position = [1280, 0]
"""
        self.config.write_text(umbriel)
        self.ultrabolic_config.parent.mkdir(parents=True, exist_ok=True)
        text = f"""
[field]
enabled = {str(field_enabled).lower()}

[grid]
mode = "{grid_mode}"
"""
        if widget_rule:
            text += f"""
[widgets]
enabled = true
edge_threshold = 30

[[widgets.rules]]
match_app_id = "{widget_match}"
"""
            if widget_title is not None:
                text += f'match_title = "{widget_title}"\n'
            if widget_process is not None:
                text += f'match_process = "{widget_process}"\n'
            text += f"""widget = "{widget_rule}"
width = 320
height = 200
"""
        self.ultrabolic_config.write_text(text)

    def start(self):
        self.state.mkdir(parents=True, exist_ok=True)
        (self.state / "xdg").mkdir(parents=True, exist_ok=True)
        # Keep wayland-0 and the IPC socket out of the user's runtime directory.
        runtime = self.state / "runtime"
        if runtime.exists():
            shutil.rmtree(runtime)
        runtime.mkdir(mode=0o700)
        self.write_config()
        env = os.environ.copy()
        env.pop("WAYLAND_DISPLAY", None)
        env.update(
            {
                "WLR_BACKENDS": "headless",
                "WLR_HEADLESS_OUTPUTS": str(self.requested_outputs),
                "WLR_LIBINPUT_NO_DEVICES": "1",
                "XDG_RUNTIME_DIR": str(runtime),
                "XDG_CONFIG_HOME": str(self.state / "xdg"),
            }
        )
        self.log.write_text("")
        self.proc = subprocess.Popen(
            [str(UMBRIEL), "-c", str(self.config)], env=env, stdout=self.log.open("w"), stderr=subprocess.STDOUT
        )

        def socket_path():
            match = re.search(r"IPC listening on (\S+)", self.log.read_text(errors="replace"))
            return match.group(1) if match else None

        self.socket = wait_until(socket_path, what="IPC socket")
        self.display = Path(self.socket).name.removeprefix("umbriel-").removesuffix(".sock")
        wait_until(self.cli_ok, what="IPC command")

        wait_until(
            lambda: any(o.get("focused") for o in json.loads(self.cli("outputs", "--json"))),
            what="focused output",
        )
        self.outputs_data = json.loads(self.cli("outputs", "--json"))
        focused = next(o for o in self.outputs_data if o.get("focused"))
        self.output_w = focused["logical_size"]["width"]
        self.output_h = focused["logical_size"]["height"]
        self.output_scale = focused.get("scale", 1.0)
        # Settle the first frame.
        self.screenshot("startup")

    def stop(self):
        if self.proc is not None and self.proc.poll() is None:
            self.proc.send_signal(signal.SIGTERM)
            try:
                self.proc.wait(timeout=5)
            except subprocess.TimeoutExpired:
                self.proc.kill()
                self.proc.wait(timeout=5)

    # ── CLI ────────────────────────────────────────────────────────────────

    def env(self):
        env = os.environ.copy()
        env["UMBRIEL_SOCKET"] = self.socket
        env["XDG_RUNTIME_DIR"] = str(self.state / "runtime")
        env.pop("WAYLAND_DISPLAY", None)
        return env

    def client_env(self):
        env = self.env()
        env["WAYLAND_DISPLAY"] = self.display
        return env

    def cli(self, *args):
        proc = subprocess.run(
            [str(UMBRIEL), *args],
            check=False,
            env=self.env(),
            capture_output=True,
            text=True,
            timeout=10,
        )
        if proc.returncode != 0:
            raise TestFailure(f"umbriel {' '.join(args)} failed: {proc.stderr.strip()}")
        return proc.stdout

    def cli_ok(self):
        try:
            self.cli("windows", "--json")
            return True
        except TestFailure:
            return False

    def msg(self, *args):
        return self.cli("msg", *args)

    def windows(self):
        return json.loads(self.cli("windows", "--json"))

    def window(self, app_id):
        for window in self.windows():
            if window.get("app_id") == app_id:
                return window
        return None

    # ── windows ────────────────────────────────────────────────────────────

    def spawn_client(self, app_id, width=400, height=240, events=None):
        events = events or self.state / f"{app_id}.jsonl"
        events.write_text("")
        try:
            self.msg(
                "spawn",
                str(CLIENT),
                "--width",
                str(width),
                "--height",
                str(height),
                "--app-id",
                app_id,
                "--title",
                app_id,
                "--events",
                str(events),
            )
        except TestFailure as error:
            # Under load the CLI can time out reading the reply after the
            # compositor has already spawned the client.
            if "malformed response" not in str(error):
                raise
        window = wait_until(lambda: self.window(app_id), what=f"window {app_id}")
        self.clients[app_id] = events
        return window

    def focus(self, app_id):
        window = self.window(app_id)
        expect(window is not None, f"window {app_id} missing")
        self.msg("window-focus", window["id"])
        wait_until(lambda: self.window(app_id)["focused"], what=f"focus {app_id}")

    def float(self, app_id):
        window = self.window(app_id)
        expect(window is not None, f"window {app_id} missing")
        if not window["floating"]:
            self.focus(app_id)
            self.msg("window-toggle-floating", window["id"])
            wait_until(lambda: self.window(app_id)["floating"], what=f"float {app_id}")

    def resize(self, app_id, width, height):
        self.focus(app_id)
        window = self.window(app_id)
        dx = (width - window["w"]) / self.output_w
        dy = (height - window["h"]) / self.output_h
        if abs(dx) > 0.001:
            self.msg("window-modify-width-right", f"{dx:.6f}")
        if abs(dy) > 0.001:
            self.msg("window-modify-height-down", f"{dy:.6f}")
        time.sleep(0.35)
        return self.window(app_id)

    def move_to(self, app_id, x):
        self.focus(app_id)
        window = self.window(app_id)
        dx = x - window["x"]
        if dx != 0:
            self.msg("window-move-by", str(dx), "0")
        time.sleep(0.35)
        return self.window(app_id)

    def close_client(self, app_id):
        window = self.window(app_id)
        if window is None:
            return
        pid = window.get("pid")
        if pid:
            try:
                os.kill(pid, signal.SIGTERM)
            except ProcessLookupError:
                pass
        wait_until(lambda: self.window(app_id) is None, what=f"{app_id} exit")

    # ── input and capture ──────────────────────────────────────────────────

    def screenshot(self, name, output=None):
        ARTIFACTS.mkdir(parents=True, exist_ok=True)
        path = ARTIFACTS / f"{name}.png"
        command = ["grim"]
        if output is not None:
            command += ["-o", output]
        command.append(str(path))
        subprocess.run(command, env=self.client_env(), check=True)
        return Image.open(path).convert("RGB")

    def output_data(self, name=None):
        if name is None:
            return next(o for o in self.outputs_data if o.get("focused"))
        return next(o for o in self.outputs_data if o.get("name") == name)

    def layout_extent(self):
        width = max(o["position"]["x"] + o["logical_size"]["width"] for o in self.outputs_data)
        height = max(o["position"]["y"] + o["logical_size"]["height"] for o in self.outputs_data)
        return (width, height)

    def pointer(self, commands, extent=None):
        width, height = extent or (self.output_w, self.output_h)
        script = "\n".join(commands) + "\n"
        proc = subprocess.run(
            [str(VPOINTER), "--extent", str(width), str(height)],
            check=False,
            input=script,
            text=True,
            env=self.client_env(),
            capture_output=True,
            timeout=20,
        )
        if proc.returncode != 0:
            raise TestFailure(f"vpointer failed: {proc.stderr.strip()}")

    def event_offset(self, app_id):
        path = self.clients[app_id]
        return path.stat().st_size if path.exists() else 0

    def new_events(self, app_id, offset):
        return read_new_events(self.clients[app_id], offset)[0]

    def field_shape(self):
        return (0.0, 2.0 / 3.0, 1.0 / 3.0, 1.0 / 9.0)

    def scale_for(self, window, output=None):
        data = self.output_data(output)
        centre = window["x"] + window["w"] / 2.0 - data["position"]["x"]
        return scale_at(self.field_shape(), centre, data["logical_size"]["width"])

    def expected_box(self, window, scale):
        return (
            window["x"] + (window["w"] - window["w"] * scale) / 2.0,
            window["y"] + (window["h"] - window["h"] * scale) / 2.0,
            window["w"] * scale,
            window["h"] * scale,
        )

    def drag(self, start, end, hold_ms=2500, steps=28, button="272", alt=True):
        hold = None
        if alt:
            hold = subprocess.Popen(
                ["wtype", "-M", "alt", "-s", str(hold_ms + 1500)],
                env=self.client_env(),
            )
            time.sleep(0.25)
        commands = [f"move {start[0]} {start[1]}", f"press {button}", "sleep 120"]
        for index in range(1, steps + 1):
            x = round(start[0] + (end[0] - start[0]) * index / steps)
            y = round(start[1] + (end[1] - start[1]) * index / steps)
            commands += [f"move {x} {y}", "sleep 55"]
        commands += [f"sleep {hold_ms}", f"release {button}", "quit"]
        self.pointer(commands)
        if hold is not None:
            hold.wait(timeout=10)

    def drag_async(self, start, end, hold_ms=3000, steps=28, button="272", alt=True):
        """Start a drag and return (process, hold) so the caller can screenshot mid-drag."""
        hold = None
        if alt:
            hold = subprocess.Popen(
                ["wtype", "-M", "alt", "-s", str(hold_ms + 1500)],
                env=self.client_env(),
            )
            time.sleep(0.25)
        commands = [f"move {start[0]} {start[1]}", f"press {button}", "sleep 120"]
        for index in range(1, steps + 1):
            x = round(start[0] + (end[0] - start[0]) * index / steps)
            y = round(start[1] + (end[1] - start[1]) * index / steps)
            commands += [f"move {x} {y}", "sleep 55"]
        commands += [f"sleep {hold_ms}", f"release {button}", "quit"]
        proc = subprocess.Popen(
            [str(VPOINTER), "--extent", str(self.output_w), str(self.output_h)],
            stdin=subprocess.PIPE,
            text=True,
            env=self.client_env(),
        )
        proc.stdin.write("\n".join(commands) + "\n")
        proc.stdin.flush()
        return proc, hold


class LiveTests:
    def __init__(self, session: UmbrielSession):
        self.session = session

    # ── helpers ────────────────────────────────────────────────────────────

    def box(self, image):
        box = find_window_box(image, background=TEST_BG, threshold=40)
        expect(box is not None, "no test window found in screenshot")
        return box

    def expect_box(self, got, want, tolerance, what):
        for value, expected, name in zip(got, want, ("x", "y", "w", "h")):
            expect_close(value, expected, tolerance, f"{what}.{name}")

    def prepare(self, app_id="ultrabolic-test", width=400, height=240):
        self.session.spawn_client(app_id, width=width, height=height)
        self.session.float(app_id)
        window = self.session.window(app_id)
        # Keep a small, predictable size for the scale curve.
        window = self.session.resize(app_id, width, height)
        return window

    # ── widget helpers ─────────────────────────────────────────────────────

    def widget_rule(self):
        events = self.session.state / "widget.jsonl"
        events.write_text("")
        rule = (
            f"{CLIENT} --width 320 --height 200 --app-id ultrabolic-widget "
            f"--title ultrabolic-widget --events {events}"
        )
        return rule, events

    def switch_to_widget(self, app="ultrabolic-src"):
        """Park a matching window and drag it until the widget takes its slot."""
        rule, events = self.widget_rule()
        self.session.write_config(widget_rule=rule, widget_match=app)
        source = self.prepare(app)
        self.session.move_to(app, 250)
        source = self.session.window(app)
        start = (source["x"] + source["w"] // 2, source["y"] + source["h"] // 2)
        self.session.drag(start, (self.session.output_w - 5, start[1]), hold_ms=400, steps=24)
        wait_until(lambda: self.session.window("ultrabolic-widget"), timeout=8, what="widget launch")
        self.session.clients["ultrabolic-widget"] = events
        wait_until(lambda: self.session.window("ultrabolic-widget")["focused"], timeout=4, what="widget focus")
        return source, self.session.window("ultrabolic-widget")

    def close_widget_clients(self, *app_ids):
        for app_id in app_ids:
            try:
                self.session.close_client(app_id)
            except Exception:  # noqa: BLE001, S110 - best-effort cleanup after a failed assertion
                pass
        self.session.write_config()

    # ── tests ──────────────────────────────────────────────────────────────

    def test_scale_and_no_reflow(self):
        app = "ultrabolic-scale"
        window = self.prepare(app)
        width, height = window["w"], window["h"]
        centres = [self.session.output_w * fraction for fraction in (0.15, 0.35, 0.5, 0.7)]
        for centre in centres:
            target_x = int(max(0, min(self.session.output_w - width, round(centre - width / 2))))
            window = self.session.move_to(app, target_x)
            scale = self.session.scale_for(window)
            image = self.session.screenshot(f"scale-{target_x}")
            found = self.box(image)
            want = self.session.expected_box(window, scale)
            print(
                f"  x={window['x']} size={window['w']}x{window['h']} scale={scale:.3f} "
                f"box={found} want={tuple(round(v, 1) for v in want)}"
            )
            self.expect_box(found, want, 4.0, f"scale box at x={window['x']}")
            latest = self.session.window(app)
            expect(latest["x"] == window["x"] and latest["y"] == window["y"], "client moved on its own")
            expect(latest["w"] == width and latest["h"] == height, "client reflowed")
        self.session.close_client(app)

    def test_grid_and_config_reload(self):
        stripe = self.session.screenshot("grid-on").crop((0, 0, 300, self.session.output_h))
        on = count_colour(stripe, GRID_PIXEL, tolerance=3)
        expect(on > 100, f"grid missing ({on} grid pixels)")

        self.session.write_config(grid_mode="none")
        wait_until(
            lambda: count_colour(
                self.session.screenshot("grid-wait").crop((0, 0, 300, self.session.output_h)),
                GRID_PIXEL,
                tolerance=3,
            )
            < 20,
            what="grid to disappear after config rewrite",
        )
        self.session.write_config(grid_mode="highlight")
        wait_until(
            lambda: count_colour(
                self.session.screenshot("grid-back").crop((0, 0, 300, self.session.output_h)),
                GRID_PIXEL,
                tolerance=3,
            )
            > 100,
            what="grid to return after config rewrite",
        )

    def test_pointer_mapping(self):
        app = "ultrabolic-pointer"
        window = self.prepare(app)
        width = window["w"]
        self.session.move_to(app, self.session.output_w - width - 20)
        window = self.session.window(app)
        scale = self.session.scale_for(window)
        expect(scale < 0.95, f"window did not enter the stash (scale={scale:.3f})")
        image = self.session.screenshot("pointer")
        box = self.box(image)

        for fraction in (0.25, 0.75):
            px = round(box[0] + box[2] * fraction)
            py = round(box[1] + box[3] * 0.5)
            offset = self.session.event_offset(app)
            self.session.pointer([f"move {px} {py}", "sleep 150", "quit"])
            events = self.session.new_events(app, offset)
            motions = [e for e in events if e.get("event") in ("enter", "motion")]
            expect(motions, f"no pointer event at {px},{py}: {events}")
            last = motions[-1]
            expect_close(last["x"], (px - box[0]) / scale, 4.0, f"pointer x at {px}")
            expect_close(last["y"], (py - box[1]) / scale, 4.0, f"pointer y at {py}")
        self.session.close_client(app)

    def test_popup_anchor(self):
        app = "ultrabolic-popup"
        window = self.prepare(app)
        width = window["w"]
        self.session.move_to(app, self.session.output_w - width - 20)
        window = self.session.window(app)
        scale = self.session.scale_for(window)
        expect(scale < 0.95, f"window did not enter the stash (scale={scale:.3f})")
        image = self.session.screenshot("popup-before")
        box = self.box(image)

        px = round(box[0] + box[2] * 0.5)
        py = round(box[1] + box[3] * 0.3)
        offset = self.session.event_offset(app)
        self.session.pointer([f"move {px} {py}", "click 273", "sleep 400", "quit"])
        events = self.session.new_events(app, offset)
        popup = next((e for e in events if e.get("event") == "popup"), None)
        expect(popup is not None, f"popup did not open: {events}")

        image = self.session.screenshot("popup")
        found = bbox_of(image, POPUP_COLOUR, tolerance=3)
        expect(found is not None, "popup not found in screenshot")
        want_x = box[0] + popup["x"] * scale
        want_y = box[1] + popup["y"] * scale
        expect_close(found[0], want_x, 6.0, "popup x anchor")
        expect_close(found[1], want_y, 6.0, "popup y anchor")
        # The real anchor is far from the drawn one; this catches an unscaled popup.
        expect(abs(found[0] - (window["x"] + popup["x"])) > 20 or abs(found[1] - (window["y"] + popup["y"])) > 20,
               "popup was placed at the real parent origin")
        self.session.close_client(app)

    def test_drag_scales_surface_and_clamps(self):
        app = "ultrabolic-drag"
        window = self.prepare(app)
        self.session.move_to(app, 200)
        window = self.session.window(app)
        start = (window["x"] + window["w"] // 2, window["y"] + window["h"] // 2)
        target = (self.session.output_w - 8, start[1])
        proc, hold = self.session.drag_async(start, target, hold_ms=2500)
        try:
            time.sleep(2.2)
            during = self.session.window(app)
            print(
                f"  drag: x={during['x']} size={during['w']}x{during['h']} "
                f"scale={during['field_scale']:.3f}"
            )
            image = self.session.screenshot("drag")
            box = find_window_box(image, background=TEST_BG, threshold=120)
            expect(box is not None, "no test window found during drag")
            scale = during["field_scale"]
            expect(during["w"] == window["w"] and during["h"] == window["h"], "client reflowed during drag")
            expect_close(box[2], window["w"] * scale, 6.0, "drawn width during drag")
            highlight = count_colour(image, HIGHLIGHT_COLOUR, tolerance=6)
            expect(highlight > 20, f"drag highlight missing ({highlight} pixels)")
            expect(box[0] + box[2] <= self.session.output_w + 1.0, "drawn right edge crossed the monitor")
        finally:
            proc.wait(timeout=15)
            if hold is not None:
                hold.wait(timeout=10)
        after = self.session.screenshot("drag-after")
        expect(count_colour(after, HIGHLIGHT_COLOUR, tolerance=6) < 20, "highlight survived release")
        self.session.close_client(app)

    def test_widget_switch(self):
        app = "ultrabolic-src"
        try:
            source, widget = self.switch_to_widget(app)
            hidden = self.session.window(app)
            expect(hidden is not None, "hidden original disappeared")
            expect(hidden["widget_hidden"], "original was not hidden")
            expect(not hidden["visible"], "hidden original is still visible")
            expect(hidden["pid"] == source["pid"], "original process was replaced")
            expect(not hidden["focused"], "hidden original kept focus")
            expect(widget["floating"], "widget did not open floating")
            expect(widget["focused"], "widget did not take focus")
            expect(widget["w"] == 320 and widget["h"] == 200, "widget ignored the rule size")

            # Pinned to the stash edge: the drawn right edge sits on the monitor edge, and the vertical centre follows
            # the original's settled slot.
            scale = widget["field_scale"]
            drawn_right = widget["x"] + widget["w"] / 2 + widget["w"] * scale / 2
            expect_close(drawn_right, self.session.output_w, 2.0, "widget drawn right edge")
            expect_close(widget["y"] + widget["h"] / 2, hidden["y"] + hidden["h"] / 2, 2.0, "widget centre y")
            expect_close(widget["field_scale"], self.session.scale_for(widget), 0.02, "widget field scale")

            # The widget is interactive; the hidden original receives nothing.
            image = self.box(self.session.screenshot("widget"))
            px = round(image[0] + image[2] / 2)
            py = round(image[1] + image[3] / 2)
            widget_offset = self.session.event_offset("ultrabolic-widget")
            original_offset = self.session.event_offset(app)
            self.session.pointer([f"move {px} {py}", "click 272", "sleep 250", "quit"])
            widget_events = self.session.new_events("ultrabolic-widget", widget_offset)
            original_events = self.session.new_events(app, original_offset)
            expect(
                [event for event in widget_events if event.get("event") == "button"],
                f"widget got no click: {widget_events}",
            )
            expect(
                not [event for event in original_events if event.get("event") in ("enter", "motion", "button")],
                f"hidden original received input: {original_events}",
            )

            # Focus cycling must not bring the hidden original back.
            self.session.msg("window-focus-next")
            time.sleep(0.2)
            expect(not self.session.window(app)["focused"], "focus cycle selected the hidden original")

            # A widget that exits restores the original where the card was, with its process intact.
            card = self.session.window("ultrabolic-widget")
            self.session.close_client("ultrabolic-widget")
            restored = wait_until(
                lambda: (self.session.window(app) if not self.session.window(app)["widget_hidden"] else None),
                timeout=8,
                what="original restore after widget exit",
            )
            expect(restored["visible"], "restored original is not visible")
            expect(restored["focused"], "restored original did not regain focus")
            expect(restored["pid"] == hidden["pid"], "restore changed the process")
            expect(restored["w"] == hidden["w"] and restored["h"] == hidden["h"], "restore changed the size")
            expect_close(restored["x"] + restored["w"] / 2, card["x"] + card["w"] / 2, 2.0, "restored centre x")
            expect_close(restored["y"] + restored["h"] / 2, card["y"] + card["h"] / 2, 2.0, "restored centre y")
        finally:
            self.close_widget_clients(app, "ultrabolic-widget")

    def test_widget_drag_back(self):
        app = "ultrabolic-src"
        try:
            _source, widget = self.switch_to_widget(app)
            initial_scale = widget["field_scale"]
            # First move the widget inward to the middle of the stash. It stays a widget and gets larger; only the
            # normal (focus) band restores the original.
            image = self.box(self.session.screenshot("widget-before-inward"))
            start = (round(image[0] + image[2] / 2), round(image[1] + image[3] / 2))
            stash_centre = round(self.session.output_w * (2.0 / 3.0 + 1.0 / 6.0))
            self.session.drag(start, (stash_centre, start[1]), hold_ms=300, steps=24)
            time.sleep(0.4)
            widget = self.session.window("ultrabolic-widget")
            expect(widget is not None, "widget disappeared before reaching the focus band")
            expect(widget["field_scale"] > initial_scale + 0.05, "widget did not grow when moved into the stash")
            expect(self.session.window(app)["widget_hidden"], "original restored outside the focus band")

            image = self.box(self.session.screenshot("widget-before-back"))
            start = (round(image[0] + image[2] / 2), round(image[1] + image[3] / 2))
            self.session.drag(start, (self.session.output_w // 2, start[1]), hold_ms=300, steps=30)
            restored = wait_until(
                lambda: (self.session.window(app) if not self.session.window(app)["widget_hidden"] else None),
                timeout=8,
                what="original restore after drag back",
            )
            expect(restored["visible"], "restored original is not visible")
            expect(restored["focused"], "restored original did not regain focus")
            wait_until(lambda: self.session.window("ultrabolic-widget") is None, timeout=8, what="widget dismiss")
        finally:
            self.close_widget_clients(app, "ultrabolic-widget")

    def test_widget_nonmatch(self):
        app = "ultrabolic-other"
        try:
            rule, _events = self.widget_rule()
            self.session.write_config(widget_rule=rule, widget_match="ultrabolic-src")
            self.prepare(app)
            self.session.move_to(app, 250)
            window = self.session.window(app)
            start = (window["x"] + window["w"] // 2, window["y"] + window["h"] // 2)
            self.session.drag(start, (self.session.output_w - 5, start[1]), hold_ms=400, steps=24)
            time.sleep(1.0)
            expect(self.session.window("ultrabolic-widget") is None, "a non-matching window launched a widget")
            expect(not self.session.window(app)["widget_hidden"], "a non-matching window was hidden")
        finally:
            self.close_widget_clients(app, "ultrabolic-widget")

    def test_widget_regex_match(self):
        app = "ultrabolic-src"
        try:
            rule, events = self.widget_rule()
            # One regex rule replaces a separate rule per terminal.
            self.session.write_config(
                widget_rule=rule,
                widget_match=r"^(ultrabolic-src|ultrabolic-other)$",
            )
            self.prepare(app)
            self.session.move_to(app, 250)
            window = self.session.window(app)
            start = (window["x"] + window["w"] // 2, window["y"] + window["h"] // 2)
            self.session.drag(start, (self.session.output_w - 5, start[1]), hold_ms=400, steps=24)
            widget = wait_until(lambda: self.session.window("ultrabolic-widget"), timeout=8, what="widget launch")
            self.session.clients["ultrabolic-widget"] = events
            expect(widget["floating"], "regex-matched widget did not open floating")
            expect(self.session.window(app)["widget_hidden"], "regex-matched original was not hidden")
            self.session.close_client("ultrabolic-widget")
            wait_until(
                lambda: (self.session.window(app) if not self.session.window(app)["widget_hidden"] else None),
                timeout=8,
                what="original restore after widget exit",
            )
        finally:
            self.close_widget_clients(app, "ultrabolic-widget")

    def test_widget_process_match(self):
        app = "ultrabolic-proc"
        try:
            rule, events = self.widget_rule()
            # The app_id pattern is empty (matches everything); only the kernel process name constrains the rule.
            self.session.write_config(widget_rule=rule, widget_match="", widget_process="ultrabolic-test.*")
            self.prepare(app)
            self.session.move_to(app, 250)
            window = self.session.window(app)
            start = (window["x"] + window["w"] // 2, window["y"] + window["h"] // 2)
            self.session.drag(start, (self.session.output_w - 5, start[1]), hold_ms=400, steps=24)
            widget = wait_until(lambda: self.session.window("ultrabolic-widget"), timeout=8, what="widget launch")
            self.session.clients["ultrabolic-widget"] = events
            expect(widget["floating"], "process-matched widget did not open floating")
            expect(self.session.window(app)["widget_hidden"], "process-matched original was not hidden")
            self.session.close_client("ultrabolic-widget")
            wait_until(
                lambda: (self.session.window(app) if not self.session.window(app)["widget_hidden"] else None),
                timeout=8,
                what="original restore after widget exit",
            )
        finally:
            self.close_widget_clients(app, "ultrabolic-widget")

    def test_widget_rule_removal(self):
        app = "ultrabolic-src"
        try:
            self.switch_to_widget(app)
            expect(self.session.window(app)["widget_hidden"], "widget switch did not hide the original")
            # A config reload that removes the rule restores the original and dismisses the widget.
            self.session.write_config(grid_mode="none")
            restored = wait_until(
                lambda: (self.session.window(app) if not self.session.window(app)["widget_hidden"] else None),
                timeout=8,
                what="original restore after rule removal",
            )
            expect(restored["visible"], "restored original is not visible")
            wait_until(lambda: self.session.window("ultrabolic-widget") is None, timeout=8, what="widget dismiss")
        finally:
            self.close_widget_clients(app, "ultrabolic-widget")

    def test_widget_program(self):
        """Run the real terminal job widget, not the test-pattern stand-in."""
        program = REPO / "widgets" / "terminal" / "terminal_widget.py"
        if importlib.util.find_spec("gi") is None or not program.exists():
            print("  skip: GTK4 bindings or terminal widget missing")
            return
        app = "ultrabolic-src"
        widget_app = "org.ultrabolic.TerminalWidget"
        try:
            rule = f"{sys.executable} {program}"
            self.session.write_config(widget_rule=rule, widget_match=app)
            source = self.prepare(app)
            self.session.move_to(app, 250)
            source = self.session.window(app)
            start = (source["x"] + source["w"] // 2, source["y"] + source["h"] // 2)
            self.session.drag(start, (self.session.output_w - 5, start[1]), hold_ms=400, steps=24)
            widget = wait_until(
                lambda: (
                    window
                    if (window := self.session.window(widget_app)) is not None and window["floating"]
                    else None
                ),
                timeout=20,
                what="terminal widget floating",
            )
            expect(self.session.window(app)["widget_hidden"], "terminal widget did not hide the original")
            wait_until(lambda: self.session.window(widget_app)["focused"], timeout=10, what="terminal widget focus")
            # The widget is a real GTK card and has a real drawn box.
            expect(widget["w"] == 320 and widget["h"] == 200, "terminal widget ignored the rule size")
            # It reads the source PID passed by the compositor, so it shows the real process rather than the demo.
            expect(
                "ultrabolic-test" in widget["title"],
                f"terminal widget did not show the live process: {widget['title']!r}",
            )
            self.box(self.session.screenshot("widget-program"))
            self.session.close_client(widget_app)
            wait_until(
                lambda: (self.session.window(app) if not self.session.window(app)["widget_hidden"] else None),
                timeout=8,
                what="original restore after terminal widget exit",
            )
        finally:
            self.close_widget_clients(app, widget_app)

    def test_dead_area(self):
        bg = "ultrabolic-bg"
        fg = "ultrabolic-fg"
        self.session.spawn_client(bg, width=1000, height=220)
        self.session.float(bg)
        self.session.resize(bg, self.session.output_w, self.session.output_h)
        self.session.move_to(bg, 0)
        foreground = self.prepare(fg)
        self.session.move_to(fg, self.session.output_w - foreground["w"] - 20)
        foreground = self.session.window(fg)
        self.session.focus(fg)
        image = self.session.screenshot("dead-area")
        box = self.box(image)
        # A point in the real box, outside the drawn box, over the background.
        px = min(self.session.output_w - 30, foreground["x"] + foreground["w"] - 10)
        py = box[1] + box[3] // 2
        fg_offset = self.session.event_offset(fg)
        bg_offset = self.session.event_offset(bg)
        self.session.pointer([f"move {px} {py}", "click 272", "sleep 250", "quit"])
        fg_new = self.session.new_events(fg, fg_offset)
        bg_new = self.session.new_events(bg, bg_offset)
        expect([e for e in bg_new if e.get("event") == "button"], f"background got no click: {bg_new}")
        expect(
            not [e for e in fg_new if e.get("event") in ("enter", "motion", "button")],
            f"dead-area input reached the scaled client: {fg_new}",
        )
        self.session.close_client(fg)
        self.session.close_client(bg)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--no-build", action="store_true")
    parser.add_argument("--filter", default="")
    parser.add_argument("--keep", action="store_true")
    args = parser.parse_args()

    if not args.no_build:
        subprocess.run(["make", "-C", str(CLIENT_DIR), "-j"], check=True)
        if not UMBRIEL.exists():
            raise SystemExit(f"Umbriel not built at {UMBRIEL}; run: mise run umbriel:build")

    session = UmbrielSession(Path("/tmp/ubt/umbriel-runtime"), keep=args.keep)
    failures = []
    try:
        session.start()
        tests = LiveTests(session)
        cases = [
            ("scale", tests.test_scale_and_no_reflow),
            ("grid", tests.test_grid_and_config_reload),
            ("pointer", tests.test_pointer_mapping),
            ("popup", tests.test_popup_anchor),
            ("drag", tests.test_drag_scales_surface_and_clamps),
            ("dead-area", tests.test_dead_area),
            ("widget", tests.test_widget_switch),
            ("widget-drag-back", tests.test_widget_drag_back),
            ("widget-nonmatch", tests.test_widget_nonmatch),
            ("widget-regex-match", tests.test_widget_regex_match),
            ("widget-process-match", tests.test_widget_process_match),
            ("widget-rule-removal", tests.test_widget_rule_removal),
            ("widget-program", tests.test_widget_program),
        ]
        for name, fn in cases:
            if args.filter and args.filter not in name:
                continue
            try:
                fn()
            except Exception as exc:  # noqa: BLE001
                failures.append((name, exc))
                print(f"FAIL {name}: {exc}")
                traceback.print_exc()
            else:
                print(f"PASS {name}")
    finally:
        if args.keep:
            print(f"kept session socket={session.socket} display={session.display} log={session.log}")
        else:
            session.stop()

    if failures:
        print(f"\n{len(failures)} test(s) failed")
        return 1
    print("\nall Umbriel live tests passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
