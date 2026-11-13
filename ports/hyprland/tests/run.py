#!/usr/bin/env python3
"""Live Hyprland tests for ultrabolic.

These run in a private nested Hyprland with a solid magenta background, a single
1280x720 output, a reusable test-pattern client and a virtual pointer. The real
session is only used as the host for the nested window.

    mise run test:live:hyprland
    python3 ports/hyprland/tests/run.py --filter scale --keep

The current plugin is tested as-is; the suite is intentionally written so it can
be run before a fix (baseline) and after a fix.
"""

from __future__ import annotations

import argparse
import json
import math
import os
import re
import shutil
import subprocess
import sys
import time
import traceback
from pathlib import Path

from PIL import Image

from harness import (
    CLIENT,
    CLIENT_DIR,
    PLUGIN,
    REPO,
    TEST_BG,
    HarnessError,
    HyprlandSession,
    bbox_of,
    count_colour,
    diff_count,
    find_window_box,
    read_new_events,
    wait_until,
)

ARTIFACTS = Path("/tmp/ubt/artifacts")


def run(command, cwd=None):
    print("+", " ".join(str(c) for c in command))
    subprocess.run(command, cwd=cwd, check=True)


def build_all():
    run(["make", "-C", str(CLIENT_DIR), "-j"])
    run(["cmake", "-S", str(REPO / "ports" / "hyprland"), "-B", str(REPO / "ports" / "hyprland" / "build"), "-DCMAKE_BUILD_TYPE=Release"])
    run(["cmake", "--build", str(REPO / "ports" / "hyprland" / "build"), "-j"])


def bands(shape, width):
    left, center, right = max(0.0, shape[0]), max(0.0, shape[1]), max(0.0, shape[2])
    total = left + center + right
    if total <= 1e-9:
        return 0.0, width, 0.0
    return width * left / total, width * center / total, width * right / total


def exponent(u):
    return 4.0 * u * u - 5.0 * u * u * u + 2.0 * u * u * u * u


def scale_at(shape, x, width):
    left_band, center_band, right_band = bands(shape, width)
    edge = min(1.0, max(0.02, shape[3]))
    if left_band > 0 and x < left_band:
        u = min(1.0, max(0.0, (left_band - x) / left_band))
        return edge ** exponent(u)
    focus_end = left_band + center_band
    if right_band > 0 and x > focus_end:
        u = min(1.0, max(0.0, (x - focus_end) / right_band))
        return edge ** exponent(u)
    return 1.0


def parse_shape(config_line: str):
    match = re.search(r"bands=([0-9.]+)/([0-9.]+)/([0-9.]+) edge=([0-9.]+)", config_line)
    if not match:
        raise AssertionError(f"cannot parse config line: {config_line!r}")
    return tuple(float(match.group(i)) for i in range(1, 5))


def expect_close(got, want, tolerance, what):
    if abs(got - want) > tolerance:
        raise AssertionError(f"{what}: got {got}, want {want} (tol {tolerance})")


def expect_box_close(got, want, tolerance, what):
    if got is None:
        raise AssertionError(f"{what}: no window found")
    for value, expected, name in zip(got, want, ("x", "y", "w", "h")):
        if abs(value - expected) > tolerance:
            raise AssertionError(f"{what}.{name}: got {value}, want {expected} (tol {tolerance}); box={got}")


class LiveTests:
    def __init__(self, session: HyprlandSession, plugin_path: Path):
        self.session = session
        self.plugin_path = plugin_path
        self.shape = None
        self.monitor_width = None
        self.client = None

    # ── helpers ────────────────────────────────────────────────────────────

    def config_line(self):
        return self.session.ultrabolic("config")

    def window(self, address):
        for client in self.session.clients():
            if client["address"] == address:
                return client
        raise AssertionError(f"window {address} not found")

    def field(self, address):
        line = self.session.ultrabolic(address)
        match = re.search(r"field=([0-9.]+)", line)
        if not match:
            raise AssertionError(f"cannot parse field from {line!r}")
        return float(match.group(1))

    def expected_scale(self, client):
        centre = client["at"][0] + client["size"][0] / 2.0
        return scale_at(self.shape, centre, self.monitor_width)

    def expected_content_box(self, client, scale, pixel_scale=1.0):
        x, y = client["at"]
        w, h = client["size"]
        return (
            (x + (w - w * scale) / 2.0) * pixel_scale,
            (y + (h - h * scale) / 2.0) * pixel_scale,
            w * scale * pixel_scale,
            h * scale * pixel_scale,
        )

    def screenshot(self, name, region=None):
        ARTIFACTS.mkdir(parents=True, exist_ok=True)
        path = ARTIFACTS / f"{name}.png"
        image = self.session.capture(path, region=region)
        return image, path

    def settle(self, seconds=0.35):
        time.sleep(seconds)

    def capture_until(self, name, predicate, attempts=6):
        image = None
        for attempt in range(attempts):
            image, _ = self.screenshot(name if attempt == 0 else f"{name}-{attempt}")
            if predicate(image):
                return image
            self.session.pump(rounds=8)
            time.sleep(0.08)
        return image

    def ensure_client(self):
        if self.client is None:
            self.client = self.session.launch_client(400, 300, log_name="main")
        return self.client

    # ── tests ──────────────────────────────────────────────────────────────

    def test_config(self):
        line = self.config_line()
        assert "bands=0.000/0.667/0.333" in line, line
        assert "edge=0.111" in line, line
        assert "grid=2" in line, line
        assert "tiled=full" in line, line
        assert "config=defaults" in line, line
        self.shape = parse_shape(line)
        self.monitor_width = self.session.logical_size()[0]

    def test_scale_and_no_reflow(self):
        self.ensure_client()
        address = self.client["address"]
        logical_w, logical_h = self.session.logical_size()

        if logical_w >= 1000:
            win_w, win_h = 400, 300
            y = 200 if logical_h >= 700 else 80
            max_x = max(0, logical_w - win_w)
            targets = sorted({min(v, max_x) for v in (200, 500, 750, 850)})
        else:
            win_w, win_h = 200, 150
            y = 100 if logical_h >= 500 else 40
            max_x = max(0, logical_w - win_w)
            targets = sorted({min(v, max_x) for v in (50, 200, 350, 500)})

        for target_x in targets:
            placed = self.session.place(address, target_x, y, win_w, win_h)
            self.settle()

            client = self.window(address)
            assert client["size"] == [win_w, win_h], f"client reflowed: {client['size']}"
            assert client["at"] == [target_x, y], f"client moved unexpectedly: {client['at']}"

            scale = self.field(address)
            expected = self.expected_scale(client)
            expect_close(scale, expected, 0.01, f"scale at x={target_x}")

            logical_w, logical_h = self.session.logical_size()
            probe, _ = self.screenshot(f"scale-{target_x}-probe")
            pixel_scale = probe.width / logical_w
            want = self.expected_content_box(client, scale, pixel_scale)

            def matches(img):
                box = find_window_box(img)
                return box is not None and all(abs(a - b) <= 4.0 for a, b in zip(box, want))

            image = self.capture_until(f"scale-{target_x}", matches)
            found = find_window_box(image)
            print(f"  x={target_x} at={client['at']} size={client['size']} scale={scale:.3f} px={pixel_scale:.3f} box={found} want={tuple(round(v,1) for v in want)}")
            expect_box_close(found, want, 4.0, f"content box at x={target_x}")

            # The logical client geometry must not change while the drawn box
            # does change.
            assert client["size"] == [win_w, win_h]
            assert client["at"] == placed["at"]

    def test_grid_capture(self):
        self.ensure_client()
        address = self.client["address"]
        self.session.place(address, 200, 200, 400, 300)
        self.settle()

        full, _ = self.screenshot("grid-full")
        region, _ = self.screenshot("grid-region", region="0,520 400x150")

        # The grid is an independent background layer: `on/off` controls
        # scaling, not the grid. Verify the lines are present in a window-free
        # stripe below the client. On the magenta background the grid blends to
        # a very specific colour.
        grid_pixels = count_colour(region, (255, 26, 255), tolerance=2) + count_colour(region, (255, 3, 255), tolerance=2)
        assert grid_pixels > 100, f"grid missing from capture ({grid_pixels} grid pixels)"

        # Full and region captures must agree exactly.
        crop = full.crop((0, 520, 400, 670))
        mismatch = diff_count(region, crop, threshold=4)
        assert mismatch == 0, f"region capture differs from full capture at {mismatch} pixels"

        # The test client itself must be present and unscaled in the focus band.
        box = find_window_box(full)
        assert box is not None
        client = self.window(address)
        expect_box_close(box, (client["at"][0], client["at"][1], 400, 300), 4.0, "grid capture client box")

    def test_grid_orientation(self):
        import numpy as np

        self.ensure_client()
        address = self.client["address"]
        logical_w, logical_h = self.session.logical_size()
        win_w = 400 if logical_w >= 1000 else 200
        win_h = 300 if logical_w >= 1000 else 150
        y = 40 if logical_h < 600 else 200
        self.session.place(address, 20, y, win_w, win_h)
        self.settle()

        image, _ = self.screenshot("grid-orientation")
        pixel_scale = image.width / logical_w
        data = np.asarray(image, dtype=np.int16)

        # Grid lines over the magenta background: white blended at low alpha.
        grid = (data[:, :, 0] > 235) & (data[:, :, 2] > 235) & (data[:, :, 1] > 8) & (data[:, :, 1] < 70)

        # Count grid pixels per column in a band below the test window. Vertical
        # lines are straight and produce tall peaks; the curved rows contribute
        # roughly evenly.
        band_top = int(min(image.height - 4, max(y + win_h + 20, logical_h * 0.65) * pixel_scale))
        band_bottom = int(min(image.height, band_top + max(30, int(40 * pixel_scale))))
        counts = grid[band_top:band_bottom, :].sum(axis=0)
        threshold = max(4, int((band_bottom - band_top) * 0.25))
        peaks = []
        i = 0
        while i < len(counts):
            if counts[i] >= threshold:
                j = i
                while j + 1 < len(counts) and counts[j + 1] >= threshold:
                    j += 1
                peaks.append((i + j) / 2.0)
                i = j + 1
            else:
                i += 1

        # Only the focus band has exactly CELL spacing.
        focus_end = logical_w * 2.0 / 3.0 * pixel_scale
        focus = [p for p in peaks if 10 * pixel_scale < p < focus_end - 10 * pixel_scale]
        assert len(focus) >= 3, f"not enough vertical grid lines in the focus band: {peaks}"
        spacings = [b - a for a, b in zip(focus, focus[1:])]
        median = sorted(spacings)[len(spacings) // 2]
        expected = 100.0 * pixel_scale
        assert abs(median - expected) <= expected * 0.18, (
            f"vertical grid spacing {median:.1f}px, expected {expected:.1f}px (transform={self.session.transform}, scale={self.session.scale})"
        )

    def test_off_restores(self):
        self.ensure_client()
        address = self.client["address"]
        self.session.place(address, 200, 200, 400, 300)
        self.settle()
        region = "0,520 400x150"

        def grid_count():
            self.session.pump(rounds=6)
            image, _ = self.screenshot("off-grid")
            return count_colour(image, (255, 26, 255), tolerance=2) + count_colour(image, (255, 3, 255), tolerance=2)

        assert grid_count() > 100, "grid missing before off"
        self.session.ultrabolic("off")
        self.settle(0.4)
        assert grid_count() < 10, "grid remains after off"
        self.session.ultrabolic("on")
        self.settle(0.4)
        assert grid_count() > 100, "grid missing after on"

    def test_config_watch(self):
        self.ensure_client()
        address = self.client["address"]
        self.session.place(address, 200, 200, 400, 300)
        self.settle()

        path = self.session.runtime.parent / "ultrabolic.toml"
        assert "grid=2" in self.config_line(), self.config_line()

        def wait_for_grid_mode(mode, timeout=4.0):
            deadline = time.monotonic() + timeout
            while time.monotonic() < deadline:
                self.session.poke_clients()
                if f"grid={mode}" in self.config_line():
                    return
                time.sleep(0.2)
            raise AssertionError(f"grid mode did not become {mode}: {self.config_line()}")

        path.write_text('[grid]\nmode = "none"\n')
        wait_for_grid_mode(0)

        path.unlink(missing_ok=True)
        wait_for_grid_mode(2)

    def test_pointer_mapping(self):
        self.ensure_client()
        address = self.client["address"]
        logical_w, logical_h = self.session.logical_size()
        if logical_w >= 1000:
            win_w, win_h, x, y = 400, 300, 850, 200 if logical_h >= 700 else 80
        else:
            win_w, win_h = 200, 150
            x, y = logical_w - 220, 100 if logical_h >= 600 else 40
        self.session.place(address, x, y, win_w, win_h)
        self.settle()

        image, _ = self.screenshot("pointer-base")
        box = find_window_box(image)
        assert box is not None, "scaled client not visible"

        scale = self.field(address)
        expected = self.expected_scale(self.window(address))
        expect_close(scale, expected, 0.01, "pointer test scale")

        x0, y0, w, h = box
        logical_w, logical_h = self.session.logical_size()
        pixel_scale = image.width / logical_w
        for fraction in (0.25, 0.75):
            px = int(round(x0 + w * fraction))
            py = int(round(y0 + h * 0.5))
            logical_px = px / pixel_scale
            logical_py = py / pixel_scale
            offset = self.client["events"].stat().st_size if self.client["events"].exists() else 0

            self.session.pointer(f"move {logical_px:.0f} {logical_py:.0f}")
            self.settle(0.25)
            events, _ = read_new_events(self.client["events"], offset)
            motions = [e for e in events if e.get("event") in ("enter", "motion")]
            assert motions, f"client received no pointer event at {px},{py}: {events}"

            last = motions[-1]
            want_x = (px - x0) / pixel_scale / scale
            want_y = (py - y0) / pixel_scale / scale
            expect_close(last["x"], want_x, 3.0, f"pointer x at {px},{py}")
            expect_close(last["y"], want_y, 3.0, f"pointer y at {px},{py}")

    def test_popup_anchor_stability(self):
        self.ensure_client()
        address = self.client["address"]
        self.session.place(address, 850, 200, 400, 300)
        self.settle()

        before, _ = self.screenshot("popup-before")
        before_box = find_window_box(before)
        assert before_box is not None, "scaled client not visible"
        before_field = self.field(address)
        before_client = self.window(address)

        scale = self.field(address)
        x0, y0, w, h = before_box
        px = int(round(x0 + w * 0.25))
        py = int(round(y0 + h * 0.5))

        self.session.pointer(f"move {px} {py}")
        self.settle(0.2)
        self.session.pointer("click 273")
        self.settle(0.5)
        after = self.capture_until("popup-open", lambda img: bbox_of(img, (160, 0, 255), tolerance=4) is not None)

        popup = bbox_of(after, (160, 0, 255), tolerance=4)
        assert popup is not None, "popup was not drawn"

        popup_x, popup_y, popup_r, popup_b = popup
        popup_w = popup_r - popup_x + 1
        popup_h = popup_b - popup_y + 1
        assert abs(popup_w - 120) <= 3, f"popup width {popup_w}, expected 120"
        assert abs(popup_h - 80) <= 3, f"popup height {popup_h}, expected 80"

        # Desired: the popup is unscaled but anchored at the drawn surface
        # point under the pointer, not at the real parent coordinate.
        expect_close(popup_x, px, 2.0, "popup x at drawn anchor")
        expect_close(popup_y, py, 2.0, "popup y at drawn anchor")

        # Opening a menu must not move or resize the drawn window. The popup
        # covers part of the window, so compare the visible top-left and width
        # plus the authoritative field scale/geometry.
        after_box = find_window_box(after, exclude=[(160, 0, 255)])
        assert after_box is not None
        expect_close(after_box[0], before_box[0], 2.0, "window x while popup open")
        expect_close(after_box[1], before_box[1], 2.0, "window y while popup open")
        expect_close(after_box[2], before_box[2], 2.0, "window width while popup open")
        expect_close(self.field(address), before_field, 0.01, "field scale while popup open")
        assert self.window(address)["size"] == before_client["size"], "client reflowed when popup opened"
        assert self.window(address)["at"] == before_client["at"], "client moved when popup opened"

        # Dismiss it.
        self.session.pointer("click 273")
        self.settle(0.3)

    def test_popup_nested(self):
        self.ensure_client()
        address = self.client["address"]
        self.session.place(address, 850, 200, 400, 300)
        self.settle()

        image, _ = self.screenshot("popup-nested-base")
        box = find_window_box(image)
        assert box is not None
        px = int(round(box[0] + box[2] / 2))
        py = int(round(box[1] + box[3] / 2))

        self.session.pointer(f"move {px} {py}")
        self.settle(0.2)
        self.session.pointer("click 273")
        self.settle(0.4)
        top_img = self.capture_until("popup-nested-top", lambda img: bbox_of(img, (160, 0, 255), tolerance=4) is not None)
        top = bbox_of(top_img, (160, 0, 255), tolerance=4)
        assert top is not None, "top-level popup missing"

        self.session.pointer("click 272")
        self.settle(0.4)
        child_img = self.capture_until("popup-nested-child", lambda img: bbox_of(img, (0, 128, 255), tolerance=4) is not None)
        child = bbox_of(child_img, (0, 128, 255), tolerance=4)
        assert child is not None, "nested popup missing"

        # A nested popup is offset from its parent by an unscaled amount.
        expect_close(child[0], top[0] + 20, 2.0, "nested popup x")
        expect_close(child[1], top[1] + 20, 2.0, "nested popup y")

        self.session.pointer("click 273")
        self.settle(0.2)

    def test_popup_csd_anchor(self):
        logical_w, logical_h = self.session.logical_size()
        if logical_w >= 1000:
            win_w, win_h, x, y = 400, 300, 850, 200 if logical_h >= 700 else 80
        else:
            win_w, win_h = 200, 150
            x, y = logical_w - 220, 100 if logical_h >= 600 else 40

        client = self.session.launch_client(
            win_w, win_h, app_id="ultrabolic-test-csd", title="ultrabolic-test-csd", log_name="csd", geometry_inset=8
        )
        try:
            self.session.place(client["address"], x, y, win_w, win_h)
            self.settle()
            image, _ = self.screenshot("popup-csd-before")
            box = find_window_box(image)
            assert box is not None
            px = int(round(box[0] + box[2] / 2))
            py = int(round(box[1] + box[3] / 2))

            # Force a motion event after the resize: the client may still hold
            # the pointer-local position from its pre-float/tiled size.
            self.session.pointer(f"move {px - 8} {py - 8}")
            self.settle(0.15)
            self.session.pointer(f"move {px} {py}")
            self.settle(0.2)
            self.session.pointer("click 273")
            self.settle(0.5)
            after = self.capture_until("popup-csd-open", lambda img: bbox_of(img, (160, 0, 255), tolerance=4) is not None)
            popup = bbox_of(after, (160, 0, 255), tolerance=4)
            assert popup is not None, "CSD popup was not drawn"
            expect_close(popup[0], px, 2.0, "CSD popup x at drawn anchor")
            expect_close(popup[1], py, 2.0, "CSD popup y at drawn anchor")
            self.session.pointer("click 273")
            self.settle(0.2)
        finally:
            self.session.close_client(client)

    def test_dead_area_fallthrough(self):
        self.ensure_client()
        foreground = self.client
        address = foreground["address"]
        self.session.place(address, 850, 200, 400, 300)

        background = self.session.launch_client(
            1000, 200, app_id="ultrabolic-test-bg", title="ultrabolic-test-bg", log_name="background"
        )
        self.session.place(background["address"], 200, 430, 1000, 200)
        # Raise the scaled window above the background.
        self.session.place(address, 850, 200, 400, 300)
        self.settle()

        # A point inside the scaled window's real box, outside its drawn box,
        # and inside the background client.
        px, py = 1150, 450

        fg_offset = foreground["events"].stat().st_size if foreground["events"].exists() else 0
        bg_events = background["events"]
        bg_offset = bg_events.stat().st_size if bg_events.exists() else 0

        self.session.pointer(f"move {px} {py}", "click 272")
        self.settle(0.35)

        bg_new, _ = read_new_events(bg_events, bg_offset)
        fg_new, _ = read_new_events(foreground["events"], fg_offset)

        bg_motion = [e for e in bg_new if e.get("event") in ("enter", "motion")]
        bg_buttons = [e for e in bg_new if e.get("event") == "button"]
        fg_motion = [e for e in fg_new if e.get("event") in ("enter", "motion", "button")]

        assert bg_motion, f"background did not receive pointer events: {bg_new}"
        assert bg_buttons, f"background did not receive the click: {bg_new}"
        assert not fg_motion, f"dead-area input reached the scaled client: {fg_new}"

        self.session.close_client(background)

    def test_window_capture_full_res(self):
        self.ensure_client()
        address = self.client["address"]
        self.session.place(address, 850, 200, 400, 300)
        self.settle()

        screen, _ = self.screenshot("window-capture-screen")
        box = find_window_box(screen)
        assert box is not None
        assert box[2] < 300, f"expected a scaled window on screen, got {box}"

        path = ARTIFACTS / "window-capture.ppm"
        window = self.session.capture_window("ultrabolic-test", path)

        # A window capture is a pristine render of the client, not the field
        # view: full 400x300 buffer, no grid, no scaled-down pixels.
        assert window.size == (400, 300), f"window capture is {window.size}, expected (400, 300)"
        assert box[2] < window.width, "window capture is not larger than the drawn box"

        # The pattern must be pixel-exact at 1:1.
        assert window.getpixel((4, 4)) == (255, 255, 255), "missing white outer border"
        assert window.getpixel((9, 9)) == (255, 32, 32), "missing red inner border"
        assert window.getpixel((16, 16)) == (0, 255, 0), "missing top-left marker"
        assert window.getpixel((383, 16)) == (255, 255, 0), "missing top-right marker"
        assert window.getpixel((16, 283)) == (0, 255, 255), "missing bottom-left marker"
        assert window.getpixel((383, 283)) == (255, 128, 0), "missing bottom-right marker"
        # A 2x2 checkerboard must be crisp, not downscaled.
        assert window.getpixel((30, 30)) == (255, 255, 255)
        assert window.getpixel((32, 30)) == (0, 0, 0)

    def test_drawn_corner_resize(self):
        self.ensure_client()
        address = self.client["address"]
        self.session.place(address, 850, 200, 400, 300)
        self.settle()

        before, _ = self.screenshot("resize-before")
        before_box = find_window_box(before)
        assert before_box is not None
        scale = self.field(address)
        x0, y0, w, h = before_box

        # Grab the drawn bottom-right corner, then drag it 40x30.
        sx = int(round(x0 + w - 2))
        sy = int(round(y0 + h - 2))
        dx, dy = 40, 30
        steps = 8
        commands = [f"move {sx} {sy}", "press 272"]
        for i in range(1, steps + 1):
            commands.append(f"move {sx + dx * i // steps} {sy + dy * i // steps}")
        commands.append("release 272")
        self.session.pointer(*commands)
        self.settle(0.5)

        after, _ = self.screenshot("resize-after")
        after_box = find_window_box(after)
        assert after_box is not None
        client = self.window(address)

        # The drawn edge must follow the pointer 1:1.
        expect_close(after_box[0] + after_box[2], x0 + w + dx, 5.0, "drawn right edge after resize")
        expect_close(after_box[1] + after_box[3], y0 + h + dy, 5.0, "drawn bottom edge after resize")

        # And the real client geometry must have changed by delta / scale.
        assert client["size"][0] > 400, f"client did not resize: {client}"
        assert client["size"][1] > 300, f"client did not resize: {client}"

        # Restore the standard size for the remaining tests.
        self.session.place(address, 850, 200, 400, 300)
        self.settle()

    def test_super_click_no_jump(self):
        self.ensure_client()
        address = self.client["address"]
        self.session.place(address, 850, 200, 400, 300)
        self.settle()
        before = self.window(address)
        before_field = self.field(address)

        image, _ = self.screenshot("click-before")
        box = find_window_box(image)
        assert box is not None
        logical_w, _ = self.session.logical_size()
        pixel_scale = image.width / logical_w
        px = int(round((box[0] + box[2] / 2) / pixel_scale))
        py = int(round((box[1] + box[3] / 2) / pixel_scale))

        super_proc = self.session.hold_super(2000)
        time.sleep(0.3)
        self.session.pointer(f"move {px} {py}", "press 272", "release 272")
        super_proc.terminate()
        try:
            super_proc.wait(timeout=2)
        except Exception:
            super_proc.kill()
        self.settle(0.5)

        after = self.window(address)
        assert after["at"] == before["at"], f"Super+click moved the window: {before['at']} -> {after['at']}"
        assert after["size"] == before["size"], f"Super+click resized the window: {before['size']} -> {after['size']}"
        expect_close(self.field(address), before_field, 0.01, "Super+click field scale")

    def test_fast_drag_settles(self):
        self.ensure_client()
        address = self.client["address"]
        logical_w, logical_h = self.session.logical_size()
        if logical_w >= 1000:
            win_w, win_h, start_x, y, delta = 400, 300, 200, 200 if logical_h >= 700 else 80, 600
        else:
            win_w, win_h, start_x, y, delta = 200, 150, 50, 100 if logical_h >= 600 else 40, 450

        self.session.place(address, start_x, y, win_w, win_h)
        self.settle()
        before, _ = self.screenshot("fastdrag-before")
        before_box = find_window_box(before)
        assert before_box is not None
        logical_w, logical_h = self.session.logical_size()
        pixel_scale = before.width / logical_w

        px = int(round(before_box[0] + before_box[2] / 2))
        py = int(round(before_box[1] + before_box[3] / 2))
        for attempt in range(2):
            super_proc = self.session.hold_super(8000)
            time.sleep(0.4)
            commands = [f"move {px / pixel_scale:.0f} {py / pixel_scale:.0f}", "press 272"]
            for i in range(1, 5):
                commands.append(f"move {(px + delta * pixel_scale * i / 4) / pixel_scale:.0f} {py / pixel_scale:.0f}")
            self.session.pointer(*commands)
            self.settle(0.4)

            client = self.window(address)
            if client["at"] != [start_x, y]:
                mid_field = self.field(address)
                mid_image, _ = self.screenshot("fastdrag-mid")
                mid_box = find_window_box(mid_image)
                mid_expected = self.expected_content_box(client, mid_field, pixel_scale)
                expect_box_close(mid_box, mid_expected, 6.0, "fast drag size while held")

                self.session.pointer("release 272")
                super_proc.terminate()
                try:
                    super_proc.wait(timeout=2)
                except Exception:
                    super_proc.kill()
                self.settle(0.9)

                after_image, _ = self.screenshot("fastdrag-after-release")
                after_box = find_window_box(after_image)
                expect_box_close(after_box, mid_box, 3.0, "fast drag must not change size at release")
                break

            self.session.pointer("release 272")
            super_proc.terminate()
            try:
                super_proc.wait(timeout=2)
            except Exception:
                super_proc.kill()
            self.settle(0.9)
            # The keybind may not have registered before the press; put the
            # window back and retry the whole gesture once.
            self.session.place(address, start_x, y, win_w, win_h)
            self.settle()

        client = self.window(address)
        scale = self.field(address)
        assert scale < 0.9, f"fast drag did not reach the stash (scale={scale}, at={client['at']})"
        expected = self.expected_content_box(client, scale, pixel_scale)
        image, _ = self.screenshot("fastdrag-after")
        found = find_window_box(image)
        expect_box_close(found, expected, 6.0, "fast drag settled box")

    def test_unload(self):
        self.ensure_client()
        address = self.client["address"]
        self.session.place(address, 850, 200, 400, 300)
        self.settle()
        assert self.field(address) < 0.9

        self.session.plugin_unload(self.plugin_path)
        self.settle()

        # The compositor must still answer.
        self.session.hyprctl("version", as_json=False)

        image, _ = self.screenshot("unload")
        client = self.window(address)
        box = find_window_box(image)
        expect_box_close(box, (client["at"][0], client["at"][1], 400, 300), 5.0, "unload content box")

        # No grid left behind in a window-free stripe.
        stripe = image.crop((0, 520, 400, 670))
        non_background = stripe.width * stripe.height - count_colour(stripe, TEST_BG, tolerance=4)
        assert non_background < 50, f"grid remains after unload ({non_background} pixels)"


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--no-build", action="store_true", help="skip building client and plugin")
    parser.add_argument("--keep", action="store_true", help="keep the nested compositor/runtime for debugging")
    parser.add_argument("--filter", default="", help="only run tests whose name contains this string")
    parser.add_argument("--transform", type=int, default=0, help="nested monitor transform (wl_output_transform)")
    parser.add_argument("--scale", default="1", help="nested monitor scale (e.g. 1 or 1.5)")
    args = parser.parse_args()

    if not args.no_build:
        build_all()

    if not PLUGIN.exists():
        raise SystemExit(f"plugin not built: {PLUGIN}")
    if not CLIENT.exists():
        raise SystemExit(f"test client not built: {CLIENT}")

    plugin_runtime = Path("/tmp/ubt/ultrabolic.so")
    plugin_runtime.parent.mkdir(parents=True, exist_ok=True)
    shutil.copy2(PLUGIN, plugin_runtime)

    session = HyprlandSession(keep=args.keep, transform=args.transform, scale=args.scale)
    failures = []
    try:
        session.start()
        session.plugin_load(plugin_runtime)
        wait_until(lambda: "ultrabolic:" in session.ultrabolic("config"), timeout=5, what="ultrabolic command")
        session.ultrabolic("on")
        # The plugin shows a load notification for 3 s; it would otherwise be
        # captured as a large opaque box at the top-right of the test output.
        time.sleep(3.4)

        tests = LiveTests(session, plugin_runtime)
        # Config parsing is required by every test; it is also a test.
        tests.test_config()
        cases = [
            ("config", tests.test_config),
            ("scale", tests.test_scale_and_no_reflow),
            ("grid", tests.test_grid_capture),
            ("grid-orientation", tests.test_grid_orientation),
            ("off-restores", tests.test_off_restores),
            ("config-watch", tests.test_config_watch),
            ("pointer", tests.test_pointer_mapping),
            ("popup", tests.test_popup_anchor_stability),
            ("popup-nested", tests.test_popup_nested),
            ("popup-csd", tests.test_popup_csd_anchor),
            ("window-capture", tests.test_window_capture_full_res),
            ("dead-area", tests.test_dead_area_fallthrough),
            ("resize", tests.test_drawn_corner_resize),
            ("super-click", tests.test_super_click_no_jump),
            ("fast-drag", tests.test_fast_drag_settles),
            ("unload", tests.test_unload),
        ]

        for name, fn in cases:
            if args.filter and args.filter not in name:
                continue
            try:
                fn()
            except Exception as exc:  # noqa: BLE001 - report every failure
                failures.append((name, exc))
                print(f"FAIL {name}: {exc}")
                traceback.print_exc()
            else:
                print(f"PASS {name}")
    finally:
        if args.keep:
            print(f"kept nested session: {session.signature} runtime={session.runtime} wayland={session.wayland}")
        else:
            session.stop()

    if failures:
        print(f"\n{len(failures)} test(s) failed")
        return 1
    print("\nall live tests passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
