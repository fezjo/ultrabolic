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
import math
import re
import shutil
import signal
import subprocess
import sys
import time
import traceback
from pathlib import Path


from harness import (
    CLIENT,
    CLIENT_DIR,
    PIXEL_BL,
    PIXEL_TL,
    PIXEL_TR,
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

class SkipTest(Exception):
    pass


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
        artifacts = self.session.runtime.parent / "artifacts"
        artifacts.mkdir(parents=True, exist_ok=True)
        path = artifacts / f"{name}.png"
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

    def reset_case(self):
        """Return the shared compositor, client and plugin to a known state."""
        self.session.pointer("release 272", "release 273")
        self.session.release_super()
        self.session.ultrabolic("off")
        self.session.clear_config_files()
        self.session.ultrabolic("reload")
        self.session.dispatch("hl.dsp.focus({workspace = 1})")
        self.session.ultrabolic("on")
        self.settle(0.25)

    def ensure_client(self):
        if self.client is not None and self.client["process"].poll() is None:
            return self.client
        self.client = self.session.launch_client(400, 300, log_name="main")
        return self.client

    def image_to_logical(self, image, x, y):
        logical_w, _ = self.session.logical_size()
        scale = image.width / logical_w
        return x / scale, y / scale

    def popup_at(self, name, before, fx, fy, colour=(160, 0, 255), warmup=False):
        """Right-click at a fraction of the window box in `before`.

        Returns the capture with the popup, the popup bbox and the logical
        click point. The client popup opens at the click and is 120x80.
        """
        box = find_window_box(before)
        assert box is not None, "window not visible"
        px = int(round(box[0] + box[2] * fx))
        py = int(round(box[1] + box[3] * fy))
        pointer_x, pointer_y = self.image_to_logical(before, px, py)

        if warmup:
            # The client may still hold the pointer-local position from its
            # pre-resize box; a motion first makes the next one land exactly.
            self.session.pointer(f"move {pointer_x - 8:.0f} {pointer_y - 8:.0f}")
            self.settle(0.15)
        self.session.pointer(f"move {pointer_x:.0f} {pointer_y:.0f}")
        self.settle(0.2)
        self.session.pointer("click 273")
        self.settle(0.5)

        after = self.capture_until(name, lambda img: bbox_of(img, colour, tolerance=4) is not None)
        popup = bbox_of(after, colour, tolerance=4)
        assert popup is not None, "popup was not drawn"
        return after, popup, (px, py)

    def place_in_right_stash(self, address, width=None, height=None):
        logical_w, logical_h = self.session.logical_size()
        w = width if width is not None else (400 if logical_w >= 600 else 200)
        h = height if height is not None else (300 if logical_h >= 500 else 150)
        x = max(0, logical_w - w - 30)
        y = 200 if logical_h >= 500 else 40
        self.session.place(address, x, y, w, h)
        return x, y, w, h

    # ── tests ──────────────────────────────────────────────────────────────

    def test_widget_switch(self):
        self.ensure_client()
        address = self.client["address"]
        logical_w, logical_h = self.session.logical_size()
        # A wide window exercises the effective-minimum-scale gate: it must not
        # switch while it is still shrinking, only once it has settled.
        win_w, win_h = (900, 400) if logical_w >= 1000 else (200, 150)
        y = (200 if logical_h >= 700 else 80) if logical_w >= 1000 else (100 if logical_h >= 500 else 40)
        self.session.place(address, 200, y, win_w, win_h)
        self.settle()

        # A tiled window must not be re-arranged when the widget maps or the
        # original is hidden. The widget is launched with an exec float rule so
        # it never enters the layout.
        other = self.session.launch_client(200, 150, app_id="ultrabolic-other", title="ultrabolic-other", log_name="widget-other")
        self.settle(0.6)
        other_before = self.window(other["address"])
        other_geometry = (other_before["at"], other_before["size"])

        config = self.session.runtime.parent / "ultrabolic.toml"
        widget_command = (
            f"{CLIENT} --width 220 --height 140 --grow-on-hover --unbounded-max "
            "--app-id ultrabolic-widget --title ultrabolic-widget"
        )
        config.write_text(
            "[widgets]\n"
            "enabled = true\n"
            "edge_threshold = 32\n"
            "detach_fraction = 0.05\n"
            "push_fraction = 0.01\n"
            "dwell_ms = 150\n"
            "\n"
            "[[widgets.rules]]\n"
            'match_app_id = "ultrabolic-test"\n'
            f'widget = "{widget_command}"\n'
            "width = 220\n"
            "height = 140\n"
        )
        self.session.ultrabolic("reload")
        self.settle(0.5)

        try:
            self._drag_to_x(address, logical_w - 1, hold=0.8)

            def widget_window():
                for client in self.session.clients():
                    if client.get("class") == "ultrabolic-widget":
                        return client
                return None

            def widget_gone():
                return not any(client.get("class") == "ultrabolic-widget" for client in self.session.clients())

            widget = wait_until(widget_window, timeout=8, what="widget window")
            original = self.window(address)
            assert original.get("hidden") is True, f"original not hidden: {original}"
            other_after = self.window(other["address"])
            assert (other_after["at"], other_after["size"]) == other_geometry, (
                f"widget switch re-tiled another window: {other_geometry} -> {other_after['at'], other_after['size']}"
            )

            # The card maps under the pointer, so move away first and let it
            # settle to its base size before checking the resting geometry.
            self.session.pointer(f"move {logical_w // 2:.0f} {logical_h // 2:.0f}")
            wait_until(
                lambda: self.window(widget["address"])["size"] == [220, 140],
                timeout=3,
                what="widget to settle to its base size",
            )

            widget_client = self.window(widget["address"])
            assert widget_client["size"] == [220, 140], f"widget has the wrong authored size: {widget_client['size']}"
            assert abs((widget_client["at"][0] + widget_client["size"][0]) - logical_w) <= 8, (
                f"widget not pinned to the right usable edge: {widget_client['at']} size={widget_client['size']}"
            )
            widget_line = self.session.ultrabolic(widget["address"])
            assert "field=1.000" in widget_line, f"widget is field-scaled: {widget_line}"

            # The card's own hover gesture raises its minimum size. The
            # compositor must grow it inward while keeping the outer edge
            # pinned, then shrink it back after the pointer leaves.
            hover_x = widget_client["at"][0] + widget_client["size"][0] / 2.0
            hover_y = widget_client["at"][1] + widget_client["size"][1] / 2.0
            self.session.pointer(f"move {hover_x:.0f} {hover_y:.0f}")
            grown = wait_until(
                lambda: (lambda w: w if w["size"][0] > 250 else None)(self.window(widget["address"])),
                timeout=3,
                what="widget to grow on hover",
            )
            assert abs((grown["at"][0] + grown["size"][0]) - logical_w) <= 8, (
                f"hover growth unpinned the widget: {grown['at']} size={grown['size']}"
            )

            self.session.pointer(f"move {logical_w // 2:.0f} {logical_h // 2:.0f}")
            wait_until(
                lambda: self.window(widget["address"])["size"] == [220, 140],
                timeout=3,
                what="widget to shrink after hover",
            )

            # A width/height rule change must resize the live widget without
            # restoring the original or breaking the next hover.
            config.write_text(
                "[widgets]\n"
                "enabled = true\n"
                "edge_threshold = 32\n"
                "detach_fraction = 0.05\n"
                "push_fraction = 0.01\n"
                "dwell_ms = 150\n"
                "\n"
                "[[widgets.rules]]\n"
                'match_app_id = "ultrabolic-test"\n'
                f'widget = "{widget_command}"\n'
                "width = 260\n"
                "height = 170\n"
            )
            self.session.ultrabolic("reload")
            wait_until(
                lambda: self.window(widget["address"])["size"] == [260, 170],
                timeout=3,
                what="live widget resize from the config",
            )
            assert self.window(address)["hidden"] is True, "config resize restored the original"

            resized_client = self.window(widget["address"])
            hover_x = resized_client["at"][0] + resized_client["size"][0] / 2.0
            hover_y = resized_client["at"][1] + resized_client["size"][1] / 2.0
            self.session.pointer(f"move {hover_x:.0f} {hover_y:.0f}")
            wait_until(
                lambda: self.window(widget["address"])["size"][0] > 290,
                timeout=3,
                what="resized widget to grow on hover",
            )
            self.session.pointer(f"move {logical_w // 2:.0f} {logical_h // 2:.0f}")
            wait_until(
                lambda: self.window(widget["address"])["size"] == [260, 170],
                timeout=3,
                what="resized widget to shrink after hover",
            )

            # Drag the widget back into the focus band: the original must be
            # restored and the widget must close.
            # A widget cannot be parked anywhere else in the stash. Nudge it
            # inward, release, and it must snap back to the outer edge.
            self._drag_to_x(widget["address"], logical_w - 10)
            self.settle(0.4)
            nudged = self.window(widget["address"])
            assert abs((nudged["at"][0] + nudged["size"][0]) - logical_w) <= 8, (
                f"widget stayed away from the edge after an in-stash nudge: {nudged['at']} size={nudged['size']}"
            )

            # The swap happens mid-drag: the widget window is already gone
            # while the button is still held and the original is moving.
            target_x = logical_w // 2
            self._drag_to_x(widget["address"], target_x, expect_window=False)
            restored = wait_until(
                lambda: self.window(address) if self.window(address).get("hidden") is False else None,
                timeout=5,
                what="original restored from a widget drag",
            )
            wait_until(widget_gone, timeout=5, what="widget to close after a drag back")

            # The swap happens while the button is held: the same gesture must
            # keep moving the restored original, not leave it at the boundary.
            restored_scale = self.field(address)
            restored_box = self.expected_content_box(restored, restored_scale)
            restored_centre = restored_box[0] + restored_box[2] / 2.0
            assert abs(restored_centre - target_x) <= 70, (
                f"drag did not continue on the restored window: centre={restored_centre:.0f} target={target_x}"
            )

            # Dwell negative: reach the edge and release immediately. The
            # window was pushed, but the dwell did not elapse, so it must stay a
            # window.
            _client, _scale, box = self._drawn_box(address)
            grab_x = box[0] + box[2] / 2.0
            grab_y = box[1] + box[3] / 2.0
            super_proc = self.session.hold_super(9000)
            time.sleep(0.35)
            self.session.pointer(
                f"move {grab_x:.0f} {grab_y:.0f}",
                "press 272",
                f"move {logical_w - 4:.0f} {grab_y:.0f}",
                "release 272",
            )
            self.session.stop_super(super_proc)
            self.settle(0.5)
            assert widget_gone(), "edge release without the dwell switched to a widget"

            config.unlink(missing_ok=True)
            self.session.ultrabolic("reload")

            wait_until(widget_gone, timeout=8, what="widget to close after the rule is removed")
            wait_until(lambda: self.window(address).get("hidden") is False, timeout=4, what="original to be restored")
        finally:
            config.unlink(missing_ok=True)
            self.session.ultrabolic("reload")
            self._restore_client(address)
            self.session.close_client(other)

    def ensure_setup(self):
        if self.shape is None:
            self.shape = parse_shape(self.config_line())
            self.monitor_width = self.session.logical_size()[0]

    def test_config(self):
        self.ensure_setup()
        line = self.config_line()
        assert "config=defaults" in line, line
        left, centre, right, edge = parse_shape(line)
        assert left == 0, line
        assert 0 < right < centre < 1, line
        assert 0 < edge < 1, line

        assert "unknown command" in self.session.ultrabolic("bogus")

        path = self.session.runtime.parent / "ultrabolic.toml"
        try:
            path.write_text("[field]\nedge_scale = nan\n")
            self._wait_for_config("edge=0.111")
            assert "config=defaults" not in self.config_line(), self.config_line()

            path.unlink(missing_ok=True)
            self.session.ultrabolic("reload")
            assert "config=defaults" in self.config_line(), self.config_line()

            path.write_text("[field\n")
            self.session.ultrabolic("reload")
            assert "config=defaults" in self.config_line(), self.config_line()
        finally:
            path.unlink(missing_ok=True)
            self.session.ultrabolic("reload")

    def test_config_file_precedence(self):
        shared = self.session.runtime.parent / "config" / "ultrabolic" / "config.toml"
        local = self.session.runtime.parent / "ultrabolic.toml"
        try:
            initial = parse_shape(self.config_line())

            shared.parent.mkdir(parents=True, exist_ok=True)
            shared.write_text("[field]\nband_center = 0.5\n")
            self._wait_for_config("bands=0.000/0.500/")

            # The WM-local file replaces the shared one; its values are not
            # merged into the shared file.
            local.write_text("[field]\nband_center = 0.4\n")
            self._wait_for_config("bands=0.000/0.400/")

            local.unlink()
            self._wait_for_config("bands=0.000/0.500/")

            shared.unlink()
            self.session.ultrabolic("reload")
            assert parse_shape(self.config_line()) == initial, self.config_line()
        finally:
            shared.unlink(missing_ok=True)
            local.unlink(missing_ok=True)
            self.session.ultrabolic("reload")

    def test_config_band_ratios(self):
        self.ensure_client()
        address = self.client["address"]
        logical_w, _ = self.session.logical_size()
        config = self.session.runtime.parent / "ultrabolic.toml"
        config.write_text("[field]\nband_left = 1\nband_center = 3\nband_right = 0\n")
        try:
            self._wait_for_config("bands=1.000/3.000/0.000")
            # 1:3:0 normalises to a 25% left stash and a 75% focus band, so a
            # window centred at 32% is still inside the focus band.
            self.session.place(address, int(logical_w * 0.32) - 100, 200, 200, 200)
            self.settle(0.3)
            assert self.field(address) > 0.999, "band ratios were not normalised"
        finally:
            config.unlink(missing_ok=True)
            self.session.ultrabolic("reload")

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
        logical_w, logical_h = self.session.logical_size()
        win_w = 400 if logical_w >= 600 else 200
        win_h = 300 if logical_h >= 500 else 150
        win_x = 200 if logical_w >= 600 else 40
        win_y = 200 if logical_h >= 500 else 40
        address = self.client["address"]

        # A colour no client or marker uses, so counting cannot pick up the
        # window. The default white/0.105 blend is not part of this test.
        config = self.session.runtime.parent / "ultrabolic.toml"
        config.write_text('[grid]\ncolor = "#7f00ff"\nalpha = 1.0\n')
        self._wait_for_config("grid=2")

        self.session.place(address, win_x, win_y, win_w, win_h)
        self.settle()

        full, _ = self.screenshot("grid-full")
        pixel_scale = full.width / logical_w
        stripe_y = win_y + win_h + 20
        stripe_h = max(1, logical_h - stripe_y - 10)
        stripe_w = min(400, logical_w)
        region, _ = self.screenshot("grid-region", region=f"0,{stripe_y} {stripe_w}x{stripe_h}")

        # The grid is an independent background layer: `on/off` controls
        # scaling, not the grid. Verify the lines are present in a window-free
        # stripe below the client.
        grid_pixels = count_colour(region, (127, 0, 255), tolerance=2)
        assert grid_pixels > 100, f"grid missing from capture ({grid_pixels} grid pixels)"

        # Full and region captures must agree exactly.
        crop = full.crop((0, round(stripe_y * pixel_scale), round(stripe_w * pixel_scale), round((stripe_y + stripe_h) * pixel_scale)))
        mismatch = diff_count(region, crop, threshold=4)
        assert mismatch == 0, f"region capture differs from full capture at {mismatch} pixels"

        # The test client itself must be present and unscaled in the focus band.
        box = find_window_box(full, exclude=[(127, 0, 255)])
        assert box is not None
        expect_box_close(box, (win_x * pixel_scale, win_y * pixel_scale, win_w * pixel_scale, win_h * pixel_scale), 4.0,
                         "grid capture client box")

        config.unlink(missing_ok=True)
        self.session.ultrabolic("reload")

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
        left_band, center_band, _ = bands(self.shape, logical_w)
        focus_end = (left_band + center_band) * pixel_scale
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

        # A colour no client or marker uses, so counting cannot pick up the
        # window. The default white/0.105 blend is not part of this test.
        config = self.session.runtime.parent / "ultrabolic.toml"
        config.write_text('[grid]\ncolor = "#7f00ff"\nalpha = 1.0\n')
        self._wait_for_config("grid=2")

        self.place_in_right_stash(address)
        self.settle()
        client = self.window(address)
        scale = self.field(address)
        assert scale < 0.9, f"test setup: client is not scaled (field={scale})"
        logical_w, _ = self.session.logical_size()

        def find_box(image):
            return find_window_box(image, exclude=[(127, 0, 255)], exclude_tolerance=2)

        def grid_count(image):
            return count_colour(image, (127, 0, 255), tolerance=2)

        image, _ = self.screenshot("off-grid")
        pixel_scale = image.width / logical_w
        assert grid_count(image) > 100, "grid missing before off"
        expect_box_close(
            find_box(image),
            self.expected_content_box(client, scale, pixel_scale),
            5.0,
            "scaled box before off",
        )

        self.session.ultrabolic("off")
        self.settle(0.4)

        def off_state(img):
            box = find_box(img)
            return box if box is not None and grid_count(img) < 10 and all(
                abs(a - b) <= 5.0
                for a, b in zip(
                    box,
                    (
                        client["at"][0] * pixel_scale,
                        client["at"][1] * pixel_scale,
                        client["size"][0] * pixel_scale,
                        client["size"][1] * pixel_scale,
                    ),
                )
            ) else None

        off_image = self.capture_until("off", off_state)
        assert grid_count(off_image) < 10, "grid remains after off"
        expect_box_close(
            find_box(off_image),
            (
                client["at"][0] * pixel_scale,
                client["at"][1] * pixel_scale,
                client["size"][0] * pixel_scale,
                client["size"][1] * pixel_scale,
            ),
            5.0,
            "unscaled box after off",
        )

        self.session.ultrabolic("on")
        self.settle(0.4)

        def on_state(img):
            box = find_box(img)
            scale_now = self.field(address)
            want = self.expected_content_box(self.window(address), scale_now, pixel_scale)
            return box if box is not None and grid_count(img) > 100 and all(
                abs(a - b) <= 5.0 for a, b in zip(box, want)
            ) else None

        on_image = self.capture_until("on-restored", on_state)
        assert grid_count(on_image) > 100, "grid missing after on"
        expect_box_close(
            find_box(on_image),
            self.expected_content_box(self.window(address), self.field(address), pixel_scale),
            5.0,
            "scaled box after on",
        )

        config.unlink(missing_ok=True)
        self.session.ultrabolic("reload")

    def test_off_drops_reservation(self):
        config_path = self.session.runtime.parent / "ultrabolic.toml"
        baseline = self.session.monitor().get("reserved") or [0, 0, 0, 0]
        config_path.write_text('[layout]\ntiled_scope = "focus"\n')
        try:
            self._wait_for_config("tiled=focus")
            reserved = self.session.monitor().get("reserved") or [0, 0, 0, 0]
            assert reserved[2] > baseline[2], f"focus scope did not reserve the right stash band: {reserved}"

            self.session.ultrabolic("off")
            self.settle(0.3)
            dropped = self.session.monitor().get("reserved") or [0, 0, 0, 0]
            assert dropped == baseline, f"reservation remains after off: {dropped}, baseline {baseline}"

            self.session.ultrabolic("on")
            self.settle(0.3)
            restored = self.session.monitor().get("reserved") or [0, 0, 0, 0]
            assert restored[2] > baseline[2], f"reservation missing after on: {restored}"
        finally:
            self.session.ultrabolic("on")
            config_path.unlink(missing_ok=True)
            self.session.ultrabolic("reload")
            self.settle(0.3)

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
        self.place_in_right_stash(address)
        self.settle()

        before, _ = self.screenshot("popup-before")
        before_box = find_window_box(before)
        assert before_box is not None, "scaled client not visible"
        before_field = self.field(address)
        before_client = self.window(address)

        after, popup, (px, py) = self.popup_at("popup-open", before, 0.25, 0.5)

        popup_x, popup_y, popup_r, popup_b = popup
        popup_w = popup_r - popup_x + 1
        popup_h = popup_b - popup_y + 1
        pixel_scale = before.width / self.session.logical_size()[0]
        assert abs(popup_w - 120 * pixel_scale) <= 3 * pixel_scale, f"popup width {popup_w}, expected {120 * pixel_scale}"
        assert abs(popup_h - 80 * pixel_scale) <= 3 * pixel_scale, f"popup height {popup_h}, expected {80 * pixel_scale}"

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
        self.place_in_right_stash(address)
        self.settle()

        image, _ = self.screenshot("popup-nested-base")
        top_img, top, _ = self.popup_at("popup-nested-top", image, 0.5, 0.5)

        self.session.pointer("click 272")
        self.settle(0.4)
        child_img = self.capture_until("popup-nested-child", lambda img: bbox_of(img, (0, 128, 255), tolerance=4) is not None)
        child = bbox_of(child_img, (0, 128, 255), tolerance=4)
        assert child is not None, "nested popup missing"

        # A nested popup is offset from its parent by an unscaled amount.
        pixel_scale = top_img.width / self.session.logical_size()[0]
        expect_close(child[0], top[0] + 20 * pixel_scale, 2.0 * pixel_scale, "nested popup x")
        expect_close(child[1], top[1] + 20 * pixel_scale, 2.0 * pixel_scale, "nested popup y")

        self.session.pointer("click 273")
        self.settle(0.2)

    def test_popup_reserved_area(self):
        """A menu must be able to leave the focus band the plugin reserves.

        Hyprland constrains window-owned popups to the monitor minus reserved
        area. `tiled_scope = focus` puts the stash bands into that reservation,
        so without the applyPositioning adjustment every menu is slid back into
        the focus band even though the window itself is in the right stash.
        """
        config_path = self.session.runtime.parent / "ultrabolic.toml"
        config_path.write_text('[layout]\ntiled_scope = "focus"\n')
        try:
            self._wait_for_config("tiled=focus")
            reserved = self.session.monitor().get("reserved") or [0, 0, 0, 0]
            assert reserved[2] > 100, f"tiled_scope=focus did not reserve the right stash band: {reserved}"
            print(f"  reserved={reserved}")
            self.ensure_client()
            address = self.client["address"]
            self.place_in_right_stash(address)
            self.settle(0.4)

            before, _ = self.screenshot("popup-reserved-before")
            after, popup, (px, py) = self.popup_at("popup-reserved-open", before, 0.25, 0.5)

            popup_w = popup[2] - popup[0] + 1
            popup_h = popup[3] - popup[1] + 1
            pixel_scale = before.width / self.session.logical_size()[0]
            assert abs(popup_w - 120 * pixel_scale) <= 3 * pixel_scale, f"popup width {popup_w}, expected {120 * pixel_scale}"
            assert abs(popup_h - 80 * pixel_scale) <= 3 * pixel_scale, f"popup height {popup_h}, expected {80 * pixel_scale}"
            print(f"  reserved popup: pointer=({px},{py}) popup=({popup[0]},{popup[1]})")
            expect_close(popup[0], px, 2.0, "popup x outside the focus band")
            expect_close(popup[1], py, 2.0, "popup y outside the focus band")

            self.session.pointer("click 273")
            self.settle(0.3)
        finally:
            config_path.unlink(missing_ok=True)
            self.session.ultrabolic("reload")
            self.settle(0.4)

    def test_popup_over_floating(self):
        self.ensure_client()
        address = self.client["address"]
        logical_w, logical_h = self.session.logical_size()
        if logical_w < 1000:
            raise SkipTest("needs room for a tiled window and a floating overlap")

        # A tiled owner must fill the output for the pointer to land on it.
        self.session.dispatch(f'hl.dsp.focus({{window="address:{address}"}})')
        if self.window(address).get("floating"):
            self.session.dispatch('hl.dsp.window.float({action="toggle"})')
        wait_until(
            lambda: self.window(address)["size"] == [logical_w, logical_h],
            timeout=5,
            what="tiled popup owner at full size",
        )
        self.settle(0.3)

        floating_x = int(logical_w * 0.55)
        floating_y = int(logical_h * 0.25)
        floating_w = max(150, int(logical_w * 0.2))
        floating_h = max(120, int(logical_h * 0.25))
        over = self.session.launch_client(
            floating_w, floating_h, app_id="ultrabolic-over", title="ultrabolic-over", log_name="popup-over"
        )
        try:
            self.session.place(over["address"], floating_x, floating_y, floating_w, floating_h)
            self.settle(0.4)
            assert self.field(over["address"]) > 0.999, "the floating window must stay at 1:1"

            # The popup opens at the pointer and extends 120 px right, so its
            # right part sits under the floating window.
            px = floating_x - 50
            py = floating_y + 10
            self.session.pointer(f"move {px} {py}")
            self.settle(0.2)
            self.session.pointer("click 273")
            self.settle(0.5)

            after = self.capture_until("popup-over-floating", lambda img: bbox_of(img, (160, 0, 255), tolerance=4) is not None)
            popup = bbox_of(after, (160, 0, 255), tolerance=4)
            assert popup is not None, "popup was not drawn"

            pixel_scale = after.width / logical_w
            popup_w = popup[2] - popup[0] + 1
            popup_h = popup[3] - popup[1] + 1
            assert abs(popup_w - 120 * pixel_scale) <= 4, f"popup is clipped by the floating window: width {popup_w}"
            assert abs(popup_h - 80 * pixel_scale) <= 4, f"popup height {popup_h}, expected {80 * pixel_scale}"
            expect_close(popup[0], px * pixel_scale, 3.0, "popup x")
            expect_close(popup[1], py * pixel_scale, 3.0, "popup y")

            # This strip is inside both the popup and the floating window.
            strip = after.crop(
                (
                    round((floating_x + 10) * pixel_scale),
                    round((py + 10) * pixel_scale),
                    round((floating_x + 60) * pixel_scale),
                    round((py + 70) * pixel_scale),
                )
            )
            magenta = count_colour(strip, (160, 0, 255), tolerance=4)
            assert magenta > strip.width * strip.height * 0.5, (
                f"the floating window covers the tiled window's popup ({magenta}/{strip.width * strip.height} magenta)"
            )

            self.session.pointer("click 273")
            self.settle(0.2)
        finally:
            self.session.close_client(over)

    def test_menu_near_floating(self):
        self.ensure_client()
        address = self.client["address"]
        logical_w, logical_h = self.session.logical_size()
        if logical_w < 1000:
            raise SkipTest("needs room for a tiled window and a scaled floating window")

        # The tiled owner fills the output.
        self.session.dispatch(f'hl.dsp.focus({{window="address:{address}"}})')
        if self.window(address).get("floating"):
            self.session.dispatch('hl.dsp.window.float({action="toggle"})')
        wait_until(
            lambda: self.window(address)["size"] == [logical_w, logical_h],
            timeout=5,
            what="tiled menu owner at full size",
        )
        self.settle(0.3)

        left_band, center_band, right_band = bands(self.shape, logical_w)
        if right_band < 120:
            raise SkipTest("no right stash band")

        # Just inside the right stash: scaled, but large enough that the menu
        # overlap exists at any output size.
        fw, fh = max(240, int(logical_w * 0.25)), max(180, int(logical_h * 0.3))
        centre_x = left_band + center_band + 0.16 * right_band
        fx, fy = int(round(centre_x - fw / 2.0)), int(logical_h * 0.25)
        over = self.session.launch_client(fw, fh, app_id="ultrabolic-menu-over", title="ultrabolic-menu-over", log_name="menu-over")
        try:
            self.session.place(over["address"], fx, fy, fw, fh)
            self.settle(0.4)
            scale = self.field(over["address"])
            assert 0.5 < scale < 0.999, f"the floating window is not scaled (field={scale})"

            over_win = self.window(over["address"])
            ox, oy = over_win["at"]
            ocx, ocy = ox + fw / 2.0, oy + fh / 2.0
            drawn_w, drawn_h = fw * scale, fh * scale

            # Inside the floating window's real box, outside its drawn box.
            px = int(ox + 10)
            py = int(oy + 30)
            assert ox <= px < ox + fw and oy <= py < oy + fh
            assert not (ocx - drawn_w / 2 <= px < ocx + drawn_w / 2 and ocy - drawn_h / 2 <= py < ocy + drawn_h / 2), (
                "test setup: the floating window is drawn under the click"
            )

            self.session.dispatch(f'hl.dsp.focus({{window="address:{address}"}})')
            self.settle(0.3)
            # Raise the tiled window in the window list while it stays visually
            # below the floating one. The dead-area walk must not rely on list
            # order to find it.
            self.session.dispatch(f'hl.dsp.window.alter_zorder({{mode="top", window="address:{address}"}})')
            self.settle(0.2)
            main_events = self.client["events"]
            over_events = over["events"]
            main_off = main_events.stat().st_size if main_events.exists() else 0
            over_off = over_events.stat().st_size if over_events.exists() else 0

            self.session.pointer(f"move {px} {py}", "click 273")
            self.settle(0.5)

            main_new, _ = read_new_events(main_events, main_off)
            assert any(e.get("event") == "button" and e.get("button") == 273 and e.get("state") == 1 for e in main_new), (
                f"the tiled window received no right click: {main_new}"
            )
            over_new, _ = read_new_events(over_events, over_off)
            assert not [e for e in over_new if e.get("event") in ("enter", "motion", "button")], (
                f"the floating window consumed the click: {over_new}"
            )

            image = self.capture_until("menu-near-floating", lambda img: bbox_of(img, (160, 0, 255), tolerance=4) is not None)
            popup = bbox_of(image, (160, 0, 255), tolerance=4)
            assert popup is not None, "the tiled window's menu did not open"
            pixel_scale = image.width / logical_w
            assert abs((popup[2] - popup[0] + 1) - 120 * pixel_scale) <= 4, "the menu is clipped"

            # Click inside the menu where it overlaps the floating window's
            # drawn box. The menu owns that click, not the window behind it.
            left = max(px + 1, int(math.ceil(ocx - drawn_w / 2 + 1)))
            right = min(px + 119, int(math.floor(ocx + drawn_w / 2 - 1)))
            top = max(py + 1, int(math.ceil(ocy - drawn_h / 2 + 1)))
            bottom = min(py + 79, int(math.floor(ocy + drawn_h / 2 - 1)))
            assert left <= right and top <= bottom, "test setup: the menu does not overlap the floating window's drawn box"
            qx, qy = (left + right) // 2, (top + bottom) // 2
            main_off = main_events.stat().st_size
            over_off = over_events.stat().st_size
            self.session.pointer(f"move {qx} {qy}", "click 272")
            self.settle(0.5)

            main_new, _ = read_new_events(main_events, main_off)
            over_new, _ = read_new_events(over_events, over_off)
            assert any(e.get("event") == "button" and e.get("button") == 272 and e.get("state") == 1 for e in main_new), (
                f"the menu did not receive the click: {main_new}"
            )
            assert not [e for e in over_new if e.get("event") in ("enter", "motion", "button")], (
                f"the floating window stole a menu click: {over_new}"
            )
            active = self.session.hyprctl("activewindow")
            assert active and active.get("address") == address, f"focus moved to {active}"

            self.session.pointer("click 273")
            self.settle(0.2)
        finally:
            self.session.close_client(over)

    def test_popup_csd_anchor(self):
        if self.client is not None:
            self.session.close_client(self.client)
            self.client = None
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
            assert box is not None, "CSD client not visible"
            pixel_scale = image.width / logical_w
            scale = self.field(client["address"])
            for fraction in (0.25, 0.75):
                px = int(round(box[0] + box[2] * fraction))
                py = int(round(box[1] + box[3] / 2.0))
                offset = client["events"].stat().st_size if client["events"].exists() else 0
                self.session.pointer(f"move {px / pixel_scale:.0f} {py / pixel_scale:.0f}")
                self.settle(0.25)
                events, _ = read_new_events(client["events"], offset)
                motions = [event for event in events if event.get("event") in ("enter", "motion")]
                assert motions, f"CSD client received no pointer event at {px},{py}: {events}"
                expect_close(motions[-1]["x"], (px - box[0]) / pixel_scale / scale, 3.0, "CSD pointer x")
                expect_close(motions[-1]["y"], (py - box[1]) / pixel_scale / scale, 3.0, "CSD pointer y")

            after, popup, (px, py) = self.popup_at("popup-csd-open", image, 0.5, 0.5, warmup=True)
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
        logical_w, logical_h = self.session.logical_size()
        fg_x, fg_y, fg_w, fg_h = self.place_in_right_stash(address)

        bg_y = max(0, fg_y + fg_h - max(40, int(fg_h * 0.25)))
        bg_h = max(80, logical_h - bg_y)
        background = self.session.launch_client(
            logical_w, bg_h, app_id="ultrabolic-test-bg", title="ultrabolic-test-bg", log_name="background"
        )
        self.session.place(background["address"], 0, bg_y, logical_w, bg_h)
        # Raise the scaled window above the background.
        self.place_in_right_stash(address)
        self.settle()

        # A point inside the scaled window's real box, outside its drawn box,
        # and inside the background client.
        px, py = fg_x + fg_w - 8, fg_y + fg_h - 8
        assert bg_y <= py < bg_y + bg_h, "test setup: background does not cover the point"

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

    def test_exposed_lower_window_receives_click(self):
        """The inverse of the dead-area case: an upper window's real box also
        covers the drawn box of the window below it. Where the lower window is
        the one actually drawn, the press must reach it; only the upper
        window's own dead area falls through."""
        self.ensure_client()
        below = self.client
        below_address = below["address"]
        logical_w, logical_h = self.session.logical_size()

        # Park the lower window deep in the right stash: its real box stays
        # large while the drawn box shrinks around the real centre.
        bw = max(160, int(round(logical_w * 0.31)))
        bh = min(max(120, int(round(logical_h * 0.42))), max(120, logical_h // 3 - 20))
        bx = logical_w - bw
        by = max(0, int(round(logical_h * 0.14)))
        self.session.place(below_address, bx, by, bw, bh)
        self.settle()

        scale = self.field(below_address)
        assert scale < 0.9, f"test setup: lower window is not scaled (field={scale})"
        placed = self.window(below_address)
        bcx = placed["at"][0] + bw / 2.0
        bcy = placed["at"][1] + bh / 2.0

        # Same x and width give the same field scale; a much taller frame whose
        # centre sits below moves the drawn box away from the lower window's
        # drawn centre while its real box still covers it.
        above = self.session.launch_client(bw, 3 * bh, app_id="ultrabolic-test-above", title="ultrabolic-test-above", log_name="above")
        try:
            above_address = above["address"]
            ah = 3 * bh
            ay = int(round(bcy + 0.9 * bh - ah / 2.0))
            self.session.place(above_address, bx, ay, bw, ah)
            self.settle()

            order = [c["address"] for c in self.session.clients()]
            assert order.index(above_address) > order.index(below_address), "test setup: upper window is not above the lower one"

            above_scale = self.field(above_address)
            acy = ay + ah / 2.0
            a_drawn_w, a_drawn_h = bw * above_scale, ah * above_scale
            px, py = bcx, bcy

            assert bx <= px < bx + bw and ay <= py < ay + ah, "test setup: upper real box does not cover the drawn centre of the lower window"
            assert not (bcx - a_drawn_w / 2 <= px < bcx + a_drawn_w / 2 and acy - a_drawn_h / 2 <= py < acy + a_drawn_h / 2), (
                f"test setup: upper drawn box covers the point (centre {bcx:.0f},{acy:.0f} size {a_drawn_w:.0f}x{a_drawn_h:.0f})"
            )

            below_events = below["events"]
            above_events = above["events"]
            b_off = below_events.stat().st_size if below_events.exists() else 0
            a_off = above_events.stat().st_size if above_events.exists() else 0

            self.session.pointer(f"move {px:.0f} {py:.0f}", "click 272")
            self.settle(0.35)

            b_new, _ = read_new_events(below_events, b_off)
            a_new, _ = read_new_events(above_events, a_off)

            b_buttons = [e for e in b_new if e.get("event") == "button"]
            a_reach = [e for e in a_new if e.get("event") in ("enter", "motion", "button")]
            assert b_buttons, f"the exposed lower window received no click: {b_new}"
            assert not a_reach, f"the upper window's dead area consumed the click: {a_new}"
        finally:
            self.session.close_client(above)

    def test_exposed_lower_window_between_two_dead_areas(self):
        """Two dead areas above the same visible window.

        windowAt(pos, ignore) can only exclude one window, so two overlapping
        dead areas used to make the fallthrough alternate A, B, A, B until the
        guard expired and return nullptr: the window that is actually drawn
        there was unreachable. The press must reach it.
        """
        self.ensure_client()
        below = self.client
        below_address = below["address"]
        logical_w, logical_h = self.session.logical_size()

        bw = max(160, int(round(logical_w * 0.31)))
        bh = min(max(120, int(round(logical_h * 0.42))), max(120, logical_h // 3 - 20))
        bx = logical_w - bw
        by = max(0, int(round(logical_h * 0.14)))
        self.session.place(below_address, bx, by, bw, bh)
        self.settle()

        placed = self.window(below_address)
        bcx = placed["at"][0] + bw / 2.0
        bcy = placed["at"][1] + bh / 2.0
        px, py = bcx, bcy

        # One tall window per side, same x/width so they share the field scale.
        # Both real boxes cover the point; their drawn boxes sit above and below
        # it, so each is a dead area exactly at the visible window.
        above_below = self.session.launch_client(bw, 3 * bh, app_id="ultrabolic-test-above1", title="ultrabolic-test-above1", log_name="above1")
        above_above = self.session.launch_client(bw, bh, app_id="ultrabolic-test-above2", title="ultrabolic-test-above2", log_name="above2")
        try:
            ay1 = int(round(bcy + 0.9 * bh - 1.5 * bh))
            self.session.place(above_below["address"], bx, ay1, bw, 3 * bh)
            self.settle()

            ay2 = int(round(bcy + 0.4 * bh - bh / 2.0))
            self.session.place(above_above["address"], bx, ay2, bw, bh)
            self.settle()

            order = [c["address"] for c in self.session.clients()]
            for name, info in (("above1", above_below), ("above2", above_above)):
                assert order.index(info["address"]) > order.index(below_address), f"test setup: {name} is not above the lower window"

            for name, info, top, height in (("above1", above_below, ay1, 3 * bh), ("above2", above_above, ay2, bh)):
                s = self.field(info["address"])
                centre_y = top + height / 2.0
                drawn_w, drawn_h = bw * s, height * s
                assert bx <= px < bx + bw and top <= py < top + height, f"test setup: {name} real box does not cover the point"
                assert not (bcx - drawn_w / 2 <= px < bcx + drawn_w / 2 and centre_y - drawn_h / 2 <= py < centre_y + drawn_h / 2), (
                    f"test setup: {name} drawn box covers the point"
                )

            below_events = below["events"]
            b_off = below_events.stat().st_size if below_events.exists() else 0
            a_offs = {}
            for name, info in (("above1", above_below), ("above2", above_above)):
                ev = info["events"]
                a_offs[name] = ev.stat().st_size if ev.exists() else 0

            self.session.pointer(f"move {px:.0f} {py:.0f}", "click 272")
            self.settle(0.35)

            b_new, _ = read_new_events(below_events, b_off)
            b_buttons = [e for e in b_new if e.get("event") == "button"]
            assert b_buttons, f"the visible lower window received no click: {b_new}"

            for name, info in (("above1", above_below), ("above2", above_above)):
                a_new, _ = read_new_events(info["events"], a_offs[name])
                a_reach = [e for e in a_new if e.get("event") in ("enter", "motion", "button")]
                assert not a_reach, f"{name}'s dead area consumed the click: {a_new}"
        finally:
            self.session.close_client(above_below)
            self.session.close_client(above_above)

    def test_window_capture_full_res(self):
        self.ensure_client()
        address = self.client["address"]
        self.place_in_right_stash(address, width=400, height=300)
        self.settle()

        screen, _ = self.screenshot("window-capture-screen")
        box = find_window_box(screen)
        assert box is not None
        logical_w, _ = self.session.logical_size()
        pixel_scale = screen.width / logical_w
        assert box[2] / pixel_scale < 400, f"expected a scaled window on screen, got {box}"

        path = self.session.runtime.parent / "artifacts" / "window-capture.ppm"
        window = self.session.capture_window("ultrabolic-test", path)

        # A window capture is a pristine render of the client, not the field
        # view: the client buffer at its own scale, no grid, no scaled-down
        # pixels. On a fractional output the buffer is scale times the logical
        # size.
        expected_w = round(400 * pixel_scale)
        expected_h = round(300 * pixel_scale)
        assert window.size == (expected_w, expected_h), f"window capture is {window.size}, expected {(expected_w, expected_h)}"
        assert box[2] / pixel_scale < window.width, "window capture is not larger than the drawn box"

        def pixel(x, y):
            return window.getpixel((round(x * pixel_scale), round(y * pixel_scale)))

        # The pattern must be pixel-exact at 1:1.
        assert pixel(4, 4) == (255, 255, 255), "missing white outer border"
        assert pixel(9, 9) == (255, 32, 32), "missing red inner border"
        assert pixel(16, 16) == (0, 255, 0), "missing top-left marker"
        assert pixel(383, 16) == (255, 255, 0), "missing top-right marker"
        assert pixel(16, 283) == (0, 255, 255), "missing bottom-left marker"
        assert pixel(383, 283) == (255, 128, 0), "missing bottom-right marker"
        # A 2x2 checkerboard must be crisp, not downscaled. At a fractional
        # output scale the capture is an upscale of the client buffer, so only
        # the 1:1 case can be pixel-exact.
        if pixel_scale == 1.0:
            assert window.getpixel((30, 30)) == (255, 255, 255)
            assert window.getpixel((32, 30)) == (0, 0, 0)

    def test_drawn_corner_resize(self):
        self.ensure_client()
        address = self.client["address"]
        logical_w, logical_h = self.session.logical_size()
        win_w, win_h = 400, 300
        win_x = max(0, logical_w - win_w - 100)
        win_y = min(200, max(0, logical_h - win_h - 100))
        self.session.place(address, win_x, win_y, win_w, win_h)
        self.settle()

        before, _ = self.screenshot("resize-before")
        before_box = find_window_box(before)
        assert before_box is not None
        pixel_scale = before.width / logical_w
        x0, y0, w, h = before_box

        # Grab just outside the drawn bottom-right corner, then drag it
        # 25x20 logical px.
        sx = int(round((x0 + w + 2) / pixel_scale))
        sy = int(round((y0 + h + 2) / pixel_scale))
        dx, dy = 25, 20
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
        expect_close(after_box[0] + after_box[2], x0 + w + dx * pixel_scale, 5.0 * pixel_scale, "drawn right edge after resize")
        expect_close(after_box[1] + after_box[3], y0 + h + dy * pixel_scale, 5.0 * pixel_scale, "drawn bottom edge after resize")

        # And the real client geometry must have changed by delta / scale.
        assert client["size"][0] > win_w, f"client did not resize: {client}"
        assert client["size"][1] > win_h, f"client did not resize: {client}"

        # A single fast motion must still put the drawn edge under the pointer;
        # the scale used to convert drawn to real must match the written box.
        self.session.place(address, win_x, win_y, win_w, win_h)
        self.settle()
        fast_before, _ = self.screenshot("resize-fast-before")
        fast_box = find_window_box(fast_before)
        assert fast_box is not None
        fx0, fy0, fw, fh = fast_box
        fsx = int(round((fx0 + fw + 2) / pixel_scale))
        fsy = int(round((fy0 + fh + 2) / pixel_scale))
        fdx, fdy = 80, 60
        self.session.pointer(f"move {fsx} {fsy}", "press 272", f"move {fsx + fdx} {fsy + fdy}", "release 272")
        self.settle(0.5)
        fast_after, _ = self.screenshot("resize-fast-after")
        fast_after_box = find_window_box(fast_after)
        assert fast_after_box is not None
        expect_close(fast_after_box[0] + fast_after_box[2], fx0 + fw + fdx * pixel_scale, 5.0 * pixel_scale,
                     "fast resize right edge")
        expect_close(fast_after_box[1] + fast_after_box[3], fy0 + fh + fdy * pixel_scale, 5.0 * pixel_scale,
                     "fast resize bottom edge")

        # Restore the standard size for the remaining tests.
        self.place_in_right_stash(address)
        self.settle()

    def test_drawn_border_ignores_hidden_workspace(self):
        self.ensure_client()
        address = self.client["address"]
        self.place_in_right_stash(address)
        self.settle()

        before, _ = self.screenshot("border-hidden-before")
        box = find_window_box(before)
        assert box is not None
        logical_w, _ = self.session.logical_size()
        pixel_scale = before.width / logical_w
        x0, y0, w, h = box
        px = int(round((x0 - 2) / pixel_scale))
        py = int(round((y0 + h / 2) / pixel_scale))

        geometry = self.window(address)
        self.session.dispatch(f'hl.dsp.focus({{window="address:{address}"}})')
        self.settle(0.2)
        self.session.dispatch("hl.dsp.window.move({workspace = 2})")
        self.settle(0.4)
        self.session.dispatch("hl.dsp.focus({workspace = 1})")
        self.settle(0.4)

        workspace_before = self.session.hyprctl("activeworkspace")
        self.session.pointer(f"move {px} {py}", "press 272", "release 272")
        self.settle(0.5)

        workspace_after = self.session.hyprctl("activeworkspace")
        assert workspace_after.get("name") == workspace_before.get("name"), (
            f"a border press on an invisible workspace switched workspace: {workspace_before} -> {workspace_after}"
        )
        after = self.window(address)
        assert after["at"] == geometry["at"] and after["size"] == geometry["size"], (
            f"the hidden window was changed: {geometry['at']} {geometry['size']} -> {after['at']} {after['size']}"
        )

        # Restore the shared client to the first workspace.
        self.session.dispatch(f'hl.dsp.focus({{window="address:{address}"}})')
        self.settle(0.2)
        self.session.dispatch("hl.dsp.window.move({workspace = 1})")
        self.settle(0.2)
        self.session.dispatch("hl.dsp.focus({workspace = 1})")
        self.settle(0.4)

    def test_super_click_no_jump(self):
        self.ensure_client()
        address = self.client["address"]
        self.place_in_right_stash(address)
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
        self.session.stop_super(super_proc)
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

        # During a move drag the row highlight spans the whole monitor at the
        # dragged window's row. `find_window_box` would otherwise lock onto that
        # 2 px band instead of the window. Its colour is the highlight colour
        # blended over the magenta test background.
        def find_box(image):
            return find_window_box(image, exclude=[(255, 99, 161)], exclude_tolerance=60)

        before, _ = self.screenshot("fastdrag-before")
        before_box = find_box(before)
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
                mid_box = find_box(mid_image)
                mid_expected = self.expected_content_box(client, mid_field, pixel_scale)
                expect_box_close(mid_box, mid_expected, 6.0, "fast drag size while held")

                self.session.pointer("release 272")
                self.session.stop_super(super_proc)
                self.settle(0.9)

                after_image, _ = self.screenshot("fastdrag-after-release")
                after_box = find_box(after_image)
                expect_box_close(after_box, mid_box, 3.0, "fast drag must not change size at release")
                break

            self.session.pointer("release 272")
            self.session.stop_super(super_proc)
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
        found = find_box(image)
        expect_box_close(found, expected, 6.0, "fast drag settled box")

    def test_drag_keeps_off_centre_grab(self):
        """An off-centre grab must stay under the pointer while the window scales."""
        self.ensure_client()
        address = self.client["address"]
        self.place_in_right_stash(address)
        self.settle()

        image, _ = self.screenshot("grab-hotspot-before")
        box = find_window_box(image)
        assert box is not None, "scaled client not visible"
        logical_w, _ = self.session.logical_size()
        pixel_scale = image.width / logical_w
        scale = self.field(address)
        fraction = 0.25
        grab_x = box[0] + box[2] * fraction
        grab_y = box[1] + box[3] / 2.0
        want_x = (grab_x - box[0]) / pixel_scale / scale

        events = self.client["events"]
        offset = events.stat().st_size if events.exists() else 0
        delta = 120
        super_proc = self.session.hold_super(9000)
        try:
            time.sleep(0.35)
            commands = [f"move {grab_x / pixel_scale:.0f} {grab_y / pixel_scale:.0f}", "press 272"]
            for i in range(1, 9):
                commands.append(f"move {(grab_x + delta * pixel_scale * i / 8) / pixel_scale:.0f} {grab_y / pixel_scale:.0f}")
            self.session.pointer(*commands)
            self.settle(0.4)
            # The compositor sends the motion before the drag controller writes
            # the final position. A few one-pixel moves make the client report
            # the coordinate for the settled window.
            for step in range(1, 4):
                self.session.pointer(f"move {grab_x / pixel_scale + delta + step:.0f} {grab_y / pixel_scale:.0f}")
                self.settle(0.15)

            new_events, _ = read_new_events(events, offset)
            motions = [e for e in new_events if e.get("event") in ("enter", "motion")]
            assert len(motions) >= 2, f"client received too few pointer motions during the drag: {new_events}"
            for motion in motions[-2:]:
                expect_close(motion["x"], want_x, 8.0, "off-centre grab stays under the pointer")
        finally:
            self.session.pointer("release 272")
            self.session.stop_super(super_proc)
            self.settle(0.6)
            self.place_in_right_stash(address)
            self.settle()

    def test_drag_row_highlight(self):
        """A move drag highlights lattice rows across the width; a resize does not."""
        self.ensure_client()
        address = self.client["address"]
        logical_w, logical_h = self.session.logical_size()
        _left_band, _center_band, right_band = bands(self.shape, logical_w)
        if right_band < 250:
            raise SkipTest("no right stash band wide enough for the row highlight")
        win_w, win_h = 400, 300
        win_x = min(760, max(0, logical_w - win_w))
        win_y = min(200, max(0, logical_h - win_h))

        config_path = self.session.runtime.parent / "ultrabolic.toml"
        highlight_hex = "#ff0080"
        highlight_alpha = 1.0
        config_path.write_text(
            "[grid]\n"
            f'highlight_color = "{highlight_hex}"\n'
            f"highlight_alpha = {highlight_alpha}\n"
            "highlight_thickness = 4.0\n"
        )
        expected = tuple(
            round(int(highlight_hex[index:index + 2], 16) * highlight_alpha + background * (1.0 - highlight_alpha))
            for index, background in zip((1, 3, 5), TEST_BG)
        )

        def highlight_pixels(image):
            return count_colour(image, expected, tolerance=2)

        def count_outside(image, box, pixel_scale, margin=4):
            left = int(max(0, round(box[0] * pixel_scale) - margin))
            right = int(min(image.width, round((box[0] + box[2]) * pixel_scale) + margin))
            return (
                highlight_pixels(image.crop((0, 0, left, image.height))),
                highlight_pixels(image.crop((right, 0, image.width, image.height))),
            )

        try:
            self._wait_for_config("grid=2")
            self.settle(0.3)
            self.session.place(address, win_x, win_y, win_w, win_h)
            self.settle()
            client = self.window(address)
            assert self.field(address) < 0.9, f"test setup: client is not scaled (field={self.field(address)})"

            before, _ = self.screenshot("highlight-before")
            assert highlight_pixels(before) < 10, f"highlight is shown before a drag ({highlight_pixels(before)} px)"
            pixel_scale = before.width / logical_w

            _client, _scale, box = self._drawn_box(address)
            grab_x = box[0] + box[2] / 2.0
            grab_y = box[1] + box[3] / 2.0

            super_proc = self.session.hold_super(9000)
            time.sleep(0.35)
            commands = [f"move {grab_x:.0f} {grab_y:.0f}", "press 272"]
            for i in range(1, 9):
                commands.append(f"move {grab_x - 40.0 * i / 8:.0f} {grab_y:.0f}")
            try:
                self.session.pointer(*commands)
                self.settle(0.4)
                assert self.window(address)["at"] != client["at"], "test setup: move drag did not start"

                held = self.capture_until("highlight-held", lambda image: highlight_pixels(image) > 500)
                _client, held_scale, held_box = self._drawn_box(address)
                pixel_scale = held.width / logical_w
                left_count, right_count = count_outside(held, held_box, pixel_scale)
                print(
                    f"  highlight: total={highlight_pixels(held)} left={left_count} right={right_count} "
                    f"scale={held_scale:.3f}"
                )
                assert highlight_pixels(held) > 500, "move drag drew no row highlight"
                assert left_count > 100, f"highlight missing left of the dragged window ({left_count} px)"
                assert right_count > 100, f"highlight missing right of the dragged window ({right_count} px)"
            finally:
                self.session.pointer("release 272")
                self.session.stop_super(super_proc)
                self.settle(0.7)

            released, _ = self.screenshot("highlight-released")
            assert highlight_pixels(released) < 10, f"highlight remains after release ({highlight_pixels(released)} px)"

            self.session.place(address, win_x, win_y, win_w, win_h)
            self.settle()
            _client, _scale, box = self._drawn_box(address)
            sx = box[0] + box[2] + 2
            sy = box[1] + box[3] + 2
            commands = [f"move {sx:.0f} {sy:.0f}", "press 272"]
            for i in range(1, 9):
                commands.append(f"move {sx + 40.0 * i / 8:.0f} {sy + 30.0 * i / 8:.0f}")
            try:
                self.session.pointer(*commands)
                self.settle(0.4)
                assert self.window(address)["size"] != client["size"], "test setup: resize drag did not start"
                resized, _ = self.screenshot("highlight-resize")
                assert highlight_pixels(resized) < 10, f"resize drag drew a row highlight ({highlight_pixels(resized)} px)"
            finally:
                self.session.pointer("release 272")
                self.settle(0.4)
        finally:
            try:
                self.session.pointer("release 272")
            except Exception:
                pass
            config_path.unlink(missing_ok=True)
            self.session.ultrabolic("reload")
            self._restore_client(address)
            self.settle(0.3)

    def test_tiled_drag_keeps_geometry(self):
        """A tiled window dragged with Super must follow the pointer exactly.

        A window that is tiled when the drag begins is floated by Hyprland, not
        by the field. The field must not write geometry, clamp it or leave a
        scale override behind. The control matrix compares the real movement
        with the field off, field on with `tiled_scope = full`, and field on
        with `tiled_scope = focus` (which adds a reservation and re-layout).
        """
        tiled = self.session.launch_client(500, 350, app_id="ultrabolic-tiled", title="ultrabolic-tiled", log_name="tiled")
        address = tiled["address"]
        config_path = self.session.runtime.parent / "ultrabolic.toml"
        dx, dy = 120, 60
        try:
            # The shared client is used by later tests. Park it outside the
            # tiled window's centre: a floating window under the press point
            # would take the drag and the tiled window would never float.
            if self.client:
                self.session.place(self.client["address"], 900, 40, 400, 300)
                self.settle(0.3)
            wait_until(lambda: not self.window(address)["floating"], timeout=5, what="tiled test window")

            self.session.ultrabolic("off")
            self.settle(0.4)
            off_before, off_held, off_after = self._drag_tiled(address, dx, dy)
            self._retile(address)

            self.session.ultrabolic("on")
            self.settle(0.4)
            full_before, full_held, full_after = self._drag_tiled(address, dx, dy)
            self._retile(address)

            config_path.write_text('[layout]\ntiled_scope = "focus"\n')
            self._wait_for_config("tiled=focus")
            self.settle(0.6)
            focus_before, focus_held, focus_after = self._drag_tiled(address, dx, dy)

            cases = (
                ("off", off_before, off_held, off_after),
                ("full", full_before, full_held, full_after),
                ("focus", focus_before, focus_held, focus_after),
            )
            for name, before, held, after in cases:
                print(f"  tiled {name}: before={before} held={held} after={after}")
                assert held[2] is True, f"{name}: tiled window did not float while dragged"
                # Hyprland re-tiles the window on release. The field must not
                # change that: the final tiled slot is exactly the starting one.
                expect_close(after[0][0], before[0][0], 1.0, f"{name}: final tiled x")
                expect_close(after[0][1], before[0][1], 1.0, f"{name}: final tiled y")
                expect_close(after[1][0], before[1][0], 1.0, f"{name}: final tiled width")
                expect_close(after[1][1], before[1][1], 1.0, f"{name}: final tiled height")

            base = (off_held[0][0] - off_before[0][0], off_held[0][1] - off_before[0][1])
            expect_close(base[0], dx, 2.0, "off: tiled drag did not follow the pointer in x")
            expect_close(base[1], dy, 2.0, "off: tiled drag did not follow the pointer in y")
            for name, before, held, _after in cases[1:]:
                delta = (held[0][0] - before[0][0], held[0][1] - before[0][1])
                expect_close(delta[0], base[0], 3.0, f"{name}: tiled drag x delta")
                expect_close(delta[1], base[1], 3.0, f"{name}: tiled drag y delta")
        finally:
            config_path.unlink(missing_ok=True)
            self.session.ultrabolic("reload")
            self.session.ultrabolic("on")
            self.session.close_client(tiled)
            if self.client:
                self._restore_client(self.client["address"])
            self.settle(0.4)

    def _restore_client(self, address):
        try:
            self.session.place(address, 200, 200, 400, 300)
        except Exception:
            try:
                self.session.dispatch(f'hl.dsp.focus({{window="address:{address}"}})')
                self.session.dispatch("hl.dsp.window.resize({x=400,y=300})")
                self.session.dispatch("hl.dsp.window.move({x=200,y=200})")
            except Exception:
                pass
            self.settle(0.5)

    def _find_layer(self, namespace):
        for _monitor, data in (self.session.layers() or {}).items():
            for _level, items in (data.get("levels") or {}).items():
                for item in items:
                    if item.get("namespace") == namespace:
                        return item
        return None

    def _wait_for_config(self, expected, timeout=4.0):
        # `reload` applies the file and re-applies a reservation change;
        # watching for the reported value alone does not prove the layout ran.
        self.session.ultrabolic("reload")
        deadline = time.monotonic() + timeout
        while expected not in self.config_line():
            if time.monotonic() > deadline:
                raise AssertionError(f"config did not reload: want {expected!r} in {self.config_line()!r}")
            self.session.poke_clients()
            time.sleep(0.15)

    def _drawn_box(self, address):
        client = self.window(address)
        scale = self.field(address)
        return client, scale, self.expected_content_box(client, scale)

    def _drag_to_x(self, address, target_x, expect_window=True, hold=0.0):
        _client, _scale, box = self._drawn_box(address)
        grab_x = box[0] + box[2] / 2.0
        grab_y = box[1] + box[3] / 2.0

        super_proc = self.session.hold_super(9000)
        time.sleep(0.35)
        commands = [f"move {grab_x:.0f} {grab_y:.0f}", "press 272"]
        steps = 12
        for i in range(1, steps + 1):
            x = grab_x + (target_x - grab_x) * i / steps
            commands.append(f"move {x:.0f} {grab_y:.0f}")
        try:
            self.session.pointer(*commands)
            if hold > 0:
                # Keep the button down at the target so a dwell-gated action
                # (the widget switch) can elapse before the release.
                time.sleep(hold)
            self.settle(0.6)
            if not expect_window:
                return None, None
            return self.window(address), self.field(address)
        finally:
            self.session.pointer("release 272")
            self.session.stop_super(super_proc)
            self.settle(0.7)

    def test_tiled_scope_keeps_layers_at_the_edge(self):
        """A bar must not be pushed to the stash horizon by tiled_scope."""
        config_path = self.session.runtime.parent / "ultrabolic.toml"
        config_path.write_text(
            "[field]\n"
            "band_left = 0.25\n"
            "band_center = 0.75\n"
            "band_right = 0.0\n"
            "edge_scale = 0.25\n"
            "\n[layout]\n"
            'tiled_scope = "focus"\n'
        )
        namespace = "ubt-edge-bar"
        layer = None
        try:
            self._wait_for_config("tiled=focus")

            monitor = self.session.monitor()
            logical_w, _ = self.session.logical_size()
            band = logical_w * 0.25
            layer = self.session.start_layer(namespace, edge="left", exclusive=32, width=40)
            found = wait_until(lambda: self._find_layer(namespace), timeout=6, what="edge layer surface")
            assert found["x"] == monitor["x"], f"bar pushed off the edge: {found}"
            assert found["y"] == monitor["y"], f"bar not full-height: {found}"
            assert found["w"] == 40, f"bar width changed: {found}"

            reserved = self.session.monitor()["reserved"]
            assert abs(reserved[0] - (band + 32)) <= 4, f"reserved={reserved}, band={band}, bar=32"

            self.session._terminate(layer)
            layer = None
            wait_until(lambda: self._find_layer(namespace) is None, timeout=4, what="edge layer surface removal")

            reserved = self.session.monitor()["reserved"]
            assert abs(reserved[0] - band) <= 4, f"reservation not restored: {reserved}, band={band}"
        finally:
            if layer is not None:
                self.session._terminate(layer)
                try:
                    wait_until(lambda: self._find_layer(namespace) is None, timeout=4, what="edge layer surface removal")
                except Exception:
                    pass
            config_path.unlink(missing_ok=True)
            self.session.ultrabolic("reload")

    def test_clamp_stops_at_reserved_edge(self):
        """A sidebar with an exclusive zone moves the horizontal drag bound."""
        config_path = self.session.runtime.parent / "ultrabolic.toml"
        config_path.write_text(
            "[field]\n"
            "band_left = 0.25\n"
            "band_center = 0.75\n"
            "band_right = 0.0\n"
            "edge_scale = 0.25\n"
            "\n[layout]\n"
            'tiled_scope = "focus"\n'
        )
        self._wait_for_config("tiled=focus")
        self.ensure_client()
        address = self.client["address"]
        # 900 px is much wider than the 40 px bar and the 280 px remaining
        # stash: the effective-scale cap must pin its outer edge at the bar and
        # shrink it, instead of parking it at 1:1.
        width, height = 900, 500
        self.session.place(address, 700, 150, width, height)
        self.settle(0.5)

        namespace = "ubt-clamp-bar"
        layer = self.session.start_layer(namespace, edge="left", exclusive=32, width=40)
        try:
            wait_until(lambda: self._find_layer(namespace), timeout=6, what="clamp layer surface")
            _client, scale = self._drag_to_x(address, 60)
            assert scale < 0.9, f"window did not enter the stash: scale={scale}"

            # The drawn content box stops at the bar's inner edge. The test
            # client adds a small border extent to the field box, so allow a
            # few logical px.
            _client, _scale, drawn = self._drawn_box(address)
            assert drawn[0] >= 32 - 4, f"window entered the bar: left={drawn[0]:.1f}"
            assert drawn[0] <= 32 + 14, f"window stopped before the bar: left={drawn[0]:.1f}"

            # Control: remove the bar and drag again; the same window must
            # reach the monitor edge now.
            self.session._terminate(layer)
            wait_until(lambda: self._find_layer(namespace) is None, timeout=4, what="clamp layer removal")
            self.session.place(address, 700, 150, width, height)
            self.settle(0.4)
            _client, scale = self._drag_to_x(address, 60)
            assert scale < 0.9, f"control window did not enter the stash: scale={scale}"

            _client, _scale, drawn = self._drawn_box(address)
            assert drawn[0] <= 8, f"window did not reach the monitor edge: left={drawn[0]:.1f}"
        finally:
            self.session._terminate(layer)
            config_path.unlink(missing_ok=True)
            self._restore_client(address)

    def test_clamp_drawn_box_does_not_overflow(self):
        """The drawn box, not the real box, is the clamp invariant."""
        config_path = self.session.runtime.parent / "ultrabolic.toml"
        config_path.write_text(
            "[field]\n"
            "band_left = 0.0\n"
            "band_center = 0.667\n"
            "band_right = 0.333\n"
            "edge_scale = 0.111\n"
            "\n[layout]\n"
            'tiled_scope = "full"\n'
        )
        self._wait_for_config("bands=0.000/0.667/0.333")
        try:
            self.ensure_client()
            address = self.client["address"]
            logical_w, _ = self.session.logical_size()
            width, height = 1000, 600
            self.session.place(address, 150, 150, width, height)
            self.settle(0.5)

            client, scale = self._drag_to_x(address, logical_w - 2)
            assert scale < 0.9, f"window did not enter the right stash: scale={scale} at={client['at']}"

            _client, _scale, drawn = self._drawn_box(address)
            right = drawn[0] + drawn[2]
            assert right <= logical_w + 2.0, f"drawn box overflows the monitor: right={right:.1f}, monitor={logical_w}"
            assert right >= logical_w - 10.0, f"window did not reach the right edge: right={right:.1f}"

            self._restore_client(address)
        finally:
            config_path.unlink(missing_ok=True)

    def _retile(self, address):
        client = self.window(address)
        if not client["floating"]:
            return
        self.session.dispatch(f'hl.dsp.focus({{window="address:{address}"}})')
        self.session.dispatch('hl.dsp.window.float({action="toggle"})')
        wait_until(lambda: not self.window(address)["floating"], timeout=3, what="window to be re-tiled")

    def _drag_tiled(self, address, dx, dy):
        """Drag a tiled window through the normal Super+drag gesture."""
        client = self.window(address)
        assert client["floating"] is False, f"window must start tiled: {client}"
        self.session.dispatch(f'hl.dsp.focus({{window="address:{address}"}})')
        self.settle(0.2)
        before = (list(client["at"]), list(client["size"]))
        cx = client["at"][0] + client["size"][0] / 2.0
        cy = client["at"][1] + client["size"][1] / 2.0

        # The Super keybind is injected through wtype. Under a loaded suite the
        # modifier occasionally is not held when the press arrives, so the
        # window never floats. A failed attempt moves nothing; retry the whole
        # gesture instead of failing the geometry assertions.
        for _attempt in range(3):
            super_proc = self.session.hold_super(8000)
            time.sleep(0.35)
            steps = 10
            commands = [f"move {cx:.0f} {cy:.0f}", "press 272"]
            for i in range(1, steps + 1):
                commands.append(f"move {cx + dx * i / steps:.0f} {cy + dy * i / steps:.0f}")
            try:
                self.session.pointer(*commands)
                self.settle(0.4)
                held_client = self.window(address)
                held = (list(held_client["at"]), list(held_client["size"]), held_client["floating"])
            finally:
                self.session.pointer("release 272")
                self.session.stop_super(super_proc)
                self.settle(0.6)
            if held[2]:
                break

        after = self.window(address)
        return before, held, (list(after["at"]), list(after["size"]), after["floating"])

    def _check_visible_case(self, address, x, y, win_w, win_h, pixel_scale):
        """A fully visible window at any band position must be undistorted."""
        self.session.place(address, x, y, win_w, win_h)
        self.settle(0.3)

        client = self.window(address)
        scale = self.field(address)
        expected = self.expected_content_box(client, scale, pixel_scale)
        image, _ = self.screenshot(f"clip-static-x{x}")
        box = find_window_box(image)
        assert box is not None, "client is not visible"
        expect_box_close(box, expected, 4.0, f"static drawn box x={x}")

        marker = bbox_of(image, PIXEL_TL, tolerance=24)
        assert marker is not None, "corner marker is missing"
        marker_w = marker[2] - marker[0] + 1
        marker_h = marker[3] - marker[1] + 1
        size = 8.0 * scale * pixel_scale
        print(f"  static x={x}: scale={scale:.2f} marker={marker_w}x{marker_h} expected={size:.1f}")
        expect_close(marker_w, size, 2.5, "static marker width")
        expect_close(marker_h, size, 2.5, "static marker height")

    def _check_side_clamp_case(self, address, side, logical_w, pixel_scale):
        """Dragging to a side edge pins the drawn box to the usable edge."""
        target_x = 1 if side == "left" else logical_w - 2
        self._drag_to_x(address, target_x)
        self.settle(0.3)

        client = self.window(address)
        scale = self.field(address)
        drawn = self.expected_content_box(client, scale, pixel_scale)
        right_edge = logical_w * pixel_scale
        if side == "left":
            over = -drawn[0]
            marker_colour = PIXEL_TR
        else:
            over = drawn[0] + drawn[2] - right_edge
            marker_colour = PIXEL_TL
        assert abs(over) <= 6.0 * pixel_scale, f"drawn box not pinned to the {side} usable edge (over={over:.1f}px)"
        assert scale < 0.65, f"window did not reach the stash scale at the {side} edge: {scale:.2f}"

        image, _ = self.screenshot(f"clip-side-{side}")
        marker = bbox_of(image, marker_colour, tolerance=24)
        assert marker is not None, f"{side}: corner marker is missing"
        marker_w = marker[2] - marker[0] + 1
        marker_h = marker[3] - marker[1] + 1
        size = 8.0 * scale * pixel_scale
        print(f"  side {side} clamp: over={over:.0f} scale={scale:.2f} marker={marker_w}x{marker_h} expected={size:.1f}")
        expect_close(marker_w, size, 2.5, f"{side} clamp marker width")
        expect_close(marker_h, size, 2.5, f"{side} clamp marker height")

    def _check_side_slice_case(self, address, x, logical_w, y, win_w, win_h, pixel_scale):
        """An externally placed, partly off-screen window must not stretch.

        A drag cannot reach this state (the usable-edge clamp stops it), but a
        direct move can, so the renderer must still map the visible slice.
        """
        self.session.place(address, x, y, win_w, win_h)
        self.settle(0.35)

        client = self.window(address)
        scale = self.field(address)
        drawn = self.expected_content_box(client, scale, pixel_scale)
        if x < 0:
            over = -drawn[0]
            marker_colour = PIXEL_TR
        else:
            over = drawn[0] + drawn[2] - logical_w * pixel_scale
            marker_colour = PIXEL_TL
        assert over > 100.0, f"window is not clipped past the side edge (over={over:.1f}px)"

        image, _ = self.screenshot(f"clip-slice-side-{x}")
        marker = bbox_of(image, marker_colour, tolerance=24)
        assert marker is not None, "corner marker is missing"
        marker_w = marker[2] - marker[0] + 1
        marker_h = marker[3] - marker[1] + 1
        size = 8.0 * scale * pixel_scale
        print(f"  side x={x}: over={over:.0f} scale={scale:.2f} marker={marker_w}x{marker_h} expected={size:.1f}")
        expect_close(marker_w, size, 2.5, "side marker width (content must not stretch)")
        expect_close(marker_h, size, 2.5, "side marker height")

    def test_clamp_pins_wide_window(self):
        """A window too wide for the stash shrinks with its outer edge pinned."""
        config_path = self.session.runtime.parent / "ultrabolic.toml"
        config_path.write_text(
            "[field]\n"
            "band_left = 0.25\n"
            "band_center = 0.75\n"
            "band_right = 0.0\n"
            "edge_scale = 0.25\n"
            "\n[layout]\n"
            'tiled_scope = "full"\n'
        )
        self._wait_for_config("bands=0.250/0.750/0.000")
        try:
            self.ensure_client()
            address = self.client["address"]
            logical_w, logical_h = self.session.logical_size()
            width, height = int(round(logical_w * 0.79)), int(round(logical_h * 0.7))
            self.session.place(address, max(0, logical_w - width - 20), int(round(logical_h * 0.2)), width, height)
            self.settle(0.5)

            _client, scale = self._drag_to_x(address, 60)
            assert scale < 0.5, f"wide window did not shrink: scale={scale}"

            _client, _scale, drawn = self._drawn_box(address)
            assert drawn[0] <= 6, f"wide window did not pin its outer edge: left={drawn[0]:.1f}"
            assert drawn[0] + drawn[2] <= logical_w + 2, f"wide window overflows right: {drawn}"

            self._restore_client(address)
        finally:
            config_path.unlink(missing_ok=True)
            # The watcher is throttled to 500 ms; the next test must not start
            # from the wide-band config while the deletion is still pending.
            self.session.ultrabolic("reload")

    def _check_vertical_clip_case(self, address, x, y, win_w, win_h, logical_h, direction, clip_fraction, pixel_scale):
        """Drag the window past one vertical edge and measure a corner marker."""
        # Grab near the edge opposite the drag direction so the window can be
        # pushed almost fully out: grabbing the centre caps clipping at 50%.
        grab_fraction = 0.15 if direction == "bottom" else 0.85

        # The Super keybind can occasionally miss the press while the modifier
        # is still registering. Retry the whole gesture once if the window did
        # not move far enough to clip.
        for attempt in range(2):
            self.session.place(address, x, y, win_w, win_h)
            self.settle(0.3)

            client = self.window(address)
            scale = self.field(address)
            drawn = self.expected_content_box(client, scale, pixel_scale)
            logical_x = (drawn[0] + drawn[2] / 2.0) / pixel_scale
            logical_y = (drawn[1] + drawn[3] * grab_fraction) / pixel_scale

            drawn_height = win_h * scale
            clip_px = clip_fraction * drawn_height
            if direction == "bottom":
                target_y = logical_h + clip_px - (1.0 - grab_fraction) * drawn_height
            else:
                target_y = -clip_px + grab_fraction * drawn_height
            target_y = min(max(target_y, 1.0), logical_h - 2.0)

            super_proc = self.session.hold_super(7000)
            time.sleep(0.35)
            commands = [f"move {logical_x:.0f} {logical_y:.0f}", "press 272"]
            steps = 10
            for i in range(1, steps + 1):
                commands.append(f"move {logical_x:.0f} {logical_y + (target_y - logical_y) * i / steps:.0f}")

            try:
                self.session.pointer(*commands)
                self.settle(0.4)

                live_client = self.window(address)
                live_scale = self.field(address)
                image, _ = self.screenshot(f"drag-clip-{direction}-x{x}")
                live_drawn = self.expected_content_box(live_client, live_scale, pixel_scale)
                if direction == "bottom":
                    over = live_drawn[1] + live_drawn[3] - logical_h
                else:
                    over = -live_drawn[1]
            finally:
                self.session.pointer("release 272")
                self.session.stop_super(super_proc)
                self.settle(0.45)

            if over > 5.0:
                break
            print(f"  retrying x={x} {direction} clip={clip_fraction:.2f}: drag did not clip (over={over:.1f}px)")

        assert over > 5.0, f"window is not clipped past the {direction} edge (over={over:.1f}px)"

        marker_colour = PIXEL_TL if direction == "bottom" else PIXEL_BL
        marker = bbox_of(image, marker_colour, tolerance=24)
        assert marker is not None, "corner marker is missing"
        marker_w = marker[2] - marker[0] + 1
        marker_h = marker[3] - marker[1] + 1
        expected = 8.0 * live_scale * pixel_scale
        print(f"  x={x} {direction} clip={clip_fraction:.2f}: over={over:.0f} scale={live_scale:.2f} marker={marker_w}x{marker_h} expected={expected:.1f}")
        expect_close(marker_w, expected, 2.5, "marker width")
        expect_close(marker_h, expected, 2.5, "marker height (content must not stretch)")

    def test_widget_rule_removal_keeps_focus(self):
        self.ensure_client()
        address = self.client["address"]
        logical_w, logical_h = self.session.logical_size()
        if logical_w < 1000:
            raise SkipTest("needs room for the widget stash")
        self.session.place(address, 200, 200, 900, 400)
        self.settle()

        other = self.session.launch_client(
            200, 150, app_id="ultrabolic-focus-other", title="ultrabolic-focus-other", log_name="focus-other"
        )
        config = self.session.runtime.parent / "ultrabolic.toml"
        widget_command = f"{CLIENT} --width 220 --height 140 --app-id ultrabolic-widget --title ultrabolic-widget"
        config.write_text(
            "[widgets]\n"
            "enabled = true\n"
            "edge_threshold = 32\n"
            "detach_fraction = 0.05\n"
            "push_fraction = 0.01\n"
            "dwell_ms = 150\n"
            "\n"
            "[[widgets.rules]]\n"
            'match_app_id = "ultrabolic-test"\n'
            f'widget = "{widget_command}"\n'
            "width = 220\n"
            "height = 140\n"
        )
        try:
            self.session.ultrabolic("reload")
            self.settle(0.5)
            self._drag_to_x(address, logical_w - 1, hold=0.8)

            def widget_gone():
                return not any(client.get("class") == "ultrabolic-widget" for client in self.session.clients())

            wait_until(lambda: not widget_gone(), timeout=8, what="widget window")
            assert self.window(address).get("hidden") is True, "the original was not hidden"

            self.session.dispatch(f'hl.dsp.focus({{window="address:{other["address"]}"}})')
            self.settle(0.3)
            assert (self.session.hyprctl("activewindow") or {}).get("address") == other["address"], "could not focus the other window"

            config.unlink(missing_ok=True)
            self.session.ultrabolic("reload")

            wait_until(widget_gone, timeout=8, what="widget to close after the rule is removed")
            wait_until(lambda: self.window(address).get("hidden") is False, timeout=4, what="original to be restored")
            assert (self.session.hyprctl("activewindow") or {}).get("address") == other["address"], (
                "removing the rule stole focus"
            )

            # The drag that launched the widget left a scale override on the
            # hidden source. A restored window must sample the field again.
            self.session.place(address, 200, 200, 900, 400)
            self.settle(0.3)
            assert self.field(address) > 0.999, "a restored window kept the drag scale"
        finally:
            config.unlink(missing_ok=True)
            self.session.ultrabolic("reload")
            self.session.close_client(other)
            self._restore_client(address)

    def _find_class(self, class_name):
        for client in self.session.clients():
            if client.get("class") == class_name:
                return client
        return None

    def _assert_card(self, card, width, height, logical_w, logical_h, right=True):
        assert card is not None
        assert card["size"] == [width, height], f"card has the wrong size: {card}"
        w, h = card["size"]
        assert 0 < w <= logical_w and 0 < h <= logical_h, f"card has an invalid size: {card}"
        x, y = card["at"]
        assert -10000 < x < logical_w + 10000 and -10000 < y < logical_h + 10000, f"card is off-screen: {card}"
        outer = x + w if right else x
        edge = logical_w if right else 0
        assert abs(outer - edge) <= 8, f"card is not pinned to the edge: {card}"

    def _assert_on_screen(self, client, logical_w, logical_h):
        x, y = client["at"]
        w, h = client["size"]
        assert -w < x < logical_w and -h < y < logical_h, f"window is off-screen: {client['at']} size={client['size']}"

    def launch_terminal(self):
        for name, command in (
            ("foot", ["--app-id=ubt-terminal", "--title=ubt-terminal"]),
            ("kitty", ["--class", "ubt-terminal", "--title", "ubt-terminal"]),
        ):
            path = shutil.which(name)
            if not path:
                continue
            proc = subprocess.Popen(
                [path, *command, "sh", "-c", "sleep 300"],
                env=self.session.env(),
                stdout=subprocess.DEVNULL,
                stderr=subprocess.DEVNULL,
            )
            try:
                client = wait_until(lambda: self._find_class("ubt-terminal"), timeout=8, what=f"{name} window")
            except HarnessError:
                proc.terminate()
                continue
            return proc, client["address"]
        raise SkipTest("no foot or kitty available")

    def test_widget_real_card(self):
        """The real terminal card, matched by a real terminal window."""
        real_widget = REPO / "widgets/rust/target/release/terminal-gtk"
        if not real_widget.exists():
            raise SkipTest("terminal-gtk is not built")
        logical_w, logical_h = self.session.logical_size()
        if logical_w < 1000:
            raise SkipTest("needs room for the widget stash")

        terminal, address = self.launch_terminal()
        config = self.session.runtime.parent / "ultrabolic.toml"
        try:
            self.session.place(address, 200, 200, 900, 400)
            self.settle()
            config.write_text(
                "[widgets]\n"
                "enabled = true\n"
                "edge_threshold = 32\n"
                "detach_fraction = 0.05\n"
                "push_fraction = 0.01\n"
                "dwell_ms = 150\n"
                "\n"
                "[[widgets.rules]]\n"
                'match_app_id = "^ubt-terminal$"\n'
                f'widget = "{real_widget}"\n'
                "width = 160\n"
                "height = 110\n"
            )
            self.session.ultrabolic("reload")
            self.settle(0.5)
            self._drag_to_x(address, logical_w - 1, hold=0.8)

            def card():
                return self._find_class("org.ultrabolic.TerminalWidget")

            wait_until(card, timeout=12, what="terminal card")
            wait_until(lambda: (card() or {}).get("size") == [160, 110], timeout=6, what="terminal card base size")
            self._assert_card(card(), 160, 110, logical_w, logical_h)
            assert self.window(address).get("hidden") is True, "the original terminal was not hidden"

            config.unlink(missing_ok=True)
            self.session.ultrabolic("reload")
            wait_until(lambda: card() is None, timeout=8, what="terminal card to close")
            restored = wait_until(
                lambda: self.window(address) if self.window(address).get("hidden") is False else None,
                timeout=5,
                what="terminal to be restored",
            )
            self._assert_on_screen(restored, logical_w, logical_h)
        finally:
            config.unlink(missing_ok=True)
            self.session.ultrabolic("reload")
            terminal.terminate()
            try:
                terminal.wait(timeout=3)
            except subprocess.TimeoutExpired:
                terminal.kill()
            self.settle(0.3)

    def test_widget_music_card(self):
        """The real music card, matched by the synthetic test window."""
        music = REPO / "widgets/rust/target/release/music-gtk"
        if not music.exists():
            raise SkipTest("music-gtk is not built")
        self.ensure_client()
        address = self.client["address"]
        logical_w, logical_h = self.session.logical_size()
        if logical_w < 1000:
            raise SkipTest("needs room for the widget stash")
        self.session.place(address, 200, 200, 900, 400)
        self.settle()

        config = self.session.runtime.parent / "ultrabolic.toml"
        config.write_text(
            "[widgets]\n"
            "enabled = true\n"
            "edge_threshold = 32\n"
            "detach_fraction = 0.05\n"
            "push_fraction = 0.01\n"
            "dwell_ms = 150\n"
            "\n"
            "[[widgets.rules]]\n"
            'match_app_id = "^ultrabolic-test$"\n'
            f'widget = "{music} --demo"\n'
            "width = 240\n"
            "height = 150\n"
        )
        try:
            self.session.ultrabolic("reload")
            self.settle(0.5)
            self._drag_to_x(address, logical_w - 1, hold=0.8)

            def card():
                return self._find_class("org.ultrabolic.MusicWidget")

            wait_until(card, timeout=12, what="music card")
            wait_until(lambda: (card() or {}).get("size") == [240, 150], timeout=6, what="music card base size")
            self._assert_card(card(), 240, 150, logical_w, logical_h)
            assert self.window(address).get("hidden") is True, "the original was not hidden"

            config.unlink(missing_ok=True)
            self.session.ultrabolic("reload")
            wait_until(lambda: card() is None, timeout=8, what="music card to close")
            restored = wait_until(
                lambda: self.window(address) if self.window(address).get("hidden") is False else None,
                timeout=5,
                what="original to be restored",
            )
            self._assert_on_screen(restored, logical_w, logical_h)
        finally:
            config.unlink(missing_ok=True)
            self.session.ultrabolic("reload")
            self._restore_client(address)
            self.settle(0.3)

    def test_drag_vertical_clip_keeps_uniform_scale(self):
        """Field content must keep a uniform scale wherever the window is.

        Hyprland renders a transformed window into a source buffer that covers
        only the part of the window the monitor shows. The transformer has to
        map that visible slice onto the matching slice of the drawn box. If it
        stretches the slice over the whole drawn box instead, content grows
        vertically the further a window is dragged past the top/bottom edge.

        The sweep walks a 40 px grid across the monitor plus exact brackets
        around each stash/focus horizon, so it covers deep stash, both horizons,
        the focus band and the screen side edges. Vertical drags clip 40-75%
        past both edges at every position. Side edges cover both the product
        clamp (a drag pins the drawn box to the usable edge) and the renderer
        slice mapping (a direct placement ~180 px off-screen must not stretch).
        Fully visible windows are checked at every position as well. A square
        8x8 corner marker must stay square everywhere.
        """
        self.ensure_client()
        address = self.client["address"]
        logical_w, logical_h = self.session.logical_size()
        win_w, win_h = 400, 300
        y = 100

        # Yellow-band layout: wide stash bands and a narrow focus band, so the
        # sweep reaches deep into both stashes and both horizons. edge 0.6 keeps
        # the corner marker large enough to measure at the deepest position.
        band_left, band_center = 0.4, 0.2
        left_horizon = logical_w * band_left
        right_horizon = logical_w * (band_left + band_center)
        positions = list(range(0, logical_w - win_w + 1, 40))
        for x in (
            int(left_horizon) - 212,
            int(left_horizon) - 200,
            int(left_horizon) - 188,
            int(right_horizon) - 212,
            int(right_horizon) - 200,
            int(right_horizon) - 188,
        ):
            if 0 <= x <= logical_w - win_w and x not in positions:
                positions.append(x)
        positions.sort()
        fractions = (0.4, 0.55, 0.75)

        config_path = self.session.runtime.parent / "ultrabolic.toml"
        try:
            config_path.write_text(
                f"[field]\nband_left = {band_left}\nband_center = {band_center}\nband_right = {band_left}\nedge_scale = 0.6\n"
            )
            self._wait_for_config("edge=0.600")

            self.session.place(address, positions[0], y, win_w, win_h)
            self.settle(0.35)
            reference, _ = self.screenshot("drag-clip-reference")
            pixel_scale = reference.width / logical_w

            problems = []

            # Fully visible positions: middle, focus, horizons and side edges.
            for x in positions:
                try:
                    self._check_visible_case(address, x, y, win_w, win_h, pixel_scale)
                except (AssertionError, HarnessError) as exc:
                    problems.append(f"static x={x}: {exc}")
                    print(f"FAIL static x={x}: {exc}")

            # Side edges: a real drag must pin the drawn box to the usable edge
            # (the new clamp), and an externally placed window that really is
            # half off-screen must still map its visible slice without stretch.
            for side in ("left", "right"):
                try:
                    self._check_side_clamp_case(address, side, logical_w, pixel_scale)
                except (AssertionError, HarnessError) as exc:
                    problems.append(f"clamp {side}: {exc}")
                    print(f"FAIL clamp {side}: {exc}")

            for x in (-260, logical_w - 140):
                try:
                    self._check_side_slice_case(address, x, logical_w, y, win_w, win_h, pixel_scale)
                except (AssertionError, HarnessError) as exc:
                    problems.append(f"slice x={x}: {exc}")
                    print(f"FAIL slice x={x}: {exc}")

            for index, x in enumerate(positions):
                for direction in ("bottom", "top"):
                    fraction = fractions[(index + (1 if direction == "top" else 0)) % len(fractions)]
                    try:
                        self._check_vertical_clip_case(address, x, y, win_w, win_h, logical_h, direction, fraction, pixel_scale)
                    except (AssertionError, HarnessError) as exc:
                        problems.append(f"x={x} {direction} clip={fraction:.2f}: {exc}")
                        print(f"FAIL case x={x} {direction} clip={fraction:.2f}: {exc}")

            assert not problems, "clipping distorted the field content:\n" + "\n".join(problems)
        finally:
            config_path.unlink(missing_ok=True)
            deadline = time.monotonic() + 4.0
            while "edge=0.111" not in self.config_line():
                if time.monotonic() > deadline:
                    break
                self.session.poke_clients()
                time.sleep(0.15)
            self.session.place(address, 200, 200, 400, 300)
            self.settle(0.4)

    def test_unload(self):
        self.ensure_client()
        address = self.client["address"]
        self.place_in_right_stash(address, width=400, height=300)
        self.settle()
        assert self.field(address) < 0.9

        self.session.plugin_unload(self.plugin_path)
        self.settle()

        # The compositor must still answer, and the plugin must really be gone.
        self.session.hyprctl("version", as_json=False)
        plugins = self.session.hyprctl("plugin list", as_json=False)
        assert "ultrabolic" not in plugins, f"plugin still loaded after unload: {plugins}"

        image, _ = self.screenshot("unload")
        client = self.window(address)
        logical_w, logical_h = self.session.logical_size()
        pixel_scale = image.width / logical_w
        box = find_window_box(image)
        expect_box_close(
            box,
            (client["at"][0] * pixel_scale, client["at"][1] * pixel_scale, client["size"][0] * pixel_scale, client["size"][1] * pixel_scale),
            5.0,
            "unload content box",
        )

        # No grid left behind in a window-free stripe.
        stripe_y = client["at"][1] + client["size"][1] + 20
        stripe_h = max(1, logical_h - stripe_y - 10)
        stripe = image.crop((0, round(stripe_y * pixel_scale), round(min(logical_w, 400) * pixel_scale), round((stripe_y + stripe_h) * pixel_scale)))
        non_background = stripe.width * stripe.height - count_colour(stripe, TEST_BG, tolerance=4)
        assert non_background < 50, f"grid remains after unload ({non_background} pixels)"


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--no-build", action="store_true", help="skip building client and plugin")
    parser.add_argument("--keep", action="store_true", help="keep the nested compositor/runtime for debugging")
    parser.add_argument("--filter", default="", help="only run tests whose name contains one of these comma-separated strings")
    parser.add_argument("--transform", type=int, default=0, help="nested monitor transform (wl_output_transform)")
    parser.add_argument("--scale", default="1", help="nested monitor scale (e.g. 1 or 1.5)")
    args = parser.parse_args()

    if not args.no_build:
        build_all()

    if not PLUGIN.exists():
        raise SystemExit(f"plugin not built: {PLUGIN}")
    if not CLIENT.exists():
        raise SystemExit(f"test client not built: {CLIENT}")

    # `timeout` sends SIGTERM, whose default action skips the `finally` block
    # below. Turn it into SystemExit so the nested compositor and the private
    # host output are removed instead of becoming a phantom workspace in the
    # user's layout.
    def _graceful_exit(signum, _frame):
        raise SystemExit(128 + signum)

    for _signal in (signal.SIGTERM, signal.SIGHUP):
        signal.signal(_signal, _graceful_exit)

    session = HyprlandSession(keep=args.keep, transform=args.transform, scale=args.scale)
    failures = []
    skips = []
    try:
        session.start()
        plugin_runtime = session.runtime.parent / "ultrabolic.so"
        shutil.copy2(PLUGIN, plugin_runtime)
        session.plugin_load(plugin_runtime)
        wait_until(lambda: "ultrabolic:" in session.ultrabolic("config"), timeout=5, what="ultrabolic command")
        session.ultrabolic("on")
        # The plugin shows a load notification for 3 s; it would otherwise be
        # captured as a large opaque box at the top-right of the test output.
        time.sleep(3.4)

        tests = LiveTests(session, plugin_runtime)
        # Config parsing is required by every test; the config case itself
        # checks the default values once.
        tests.ensure_setup()
        cases = [
            ("config", tests.test_config),
            ("config-precedence", tests.test_config_file_precedence),
            ("config-bands", tests.test_config_band_ratios),
            ("scale", tests.test_scale_and_no_reflow),
            ("grid", tests.test_grid_capture),
            ("grid-orientation", tests.test_grid_orientation),
            ("off-restores", tests.test_off_restores),
            ("off-reservation", tests.test_off_drops_reservation),
            ("config-watch", tests.test_config_watch),
            ("pointer", tests.test_pointer_mapping),
            ("popup", tests.test_popup_anchor_stability),
            ("popup-nested", tests.test_popup_nested),
            ("popup-reserved", tests.test_popup_reserved_area),
            ("popup-over-floating", tests.test_popup_over_floating),
            ("menu-near-floating", tests.test_menu_near_floating),
            ("popup-csd", tests.test_popup_csd_anchor),
            ("window-capture", tests.test_window_capture_full_res),
            ("dead-area", tests.test_dead_area_fallthrough),
            ("exposed-lower", tests.test_exposed_lower_window_receives_click),
            ("exposed-two-dead", tests.test_exposed_lower_window_between_two_dead_areas),
            ("resize", tests.test_drawn_corner_resize),
            ("border-workspace", tests.test_drawn_border_ignores_hidden_workspace),
            ("super-click", tests.test_super_click_no_jump),
            ("fast-drag", tests.test_fast_drag_settles),
            ("drag-hotspot", tests.test_drag_keeps_off_centre_grab),
            ("drag-highlight", tests.test_drag_row_highlight),
            ("tiled-drag", tests.test_tiled_drag_keeps_geometry),
            ("widget-switch", tests.test_widget_switch),
            ("widget-focus", tests.test_widget_rule_removal_keeps_focus),
            ("widget-real", tests.test_widget_real_card),
            ("widget-music", tests.test_widget_music_card),
            ("drag-clip", tests.test_drag_vertical_clip_keeps_uniform_scale),
            ("layer-edge", tests.test_tiled_scope_keeps_layers_at_the_edge),
            ("clamp-reserved", tests.test_clamp_stops_at_reserved_edge),
            ("clamp-overflow", tests.test_clamp_drawn_box_does_not_overflow),
            ("clamp-wide-pin", tests.test_clamp_pins_wide_window),
            ("unload", tests.test_unload),
        ]

        filters = [part.strip() for part in (args.filter or "").split(",") if part.strip()]
        for name, fn in cases:
            if filters and not any(part in name for part in filters):
                continue
            try:
                tests.reset_case()
                fn()
            except SkipTest as exc:
                skips.append((name, exc))
                print(f"SKIP {name}: {exc}")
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
    if skips:
        print(f"\nall live tests passed ({len(skips)} skipped)")
    else:
        print("\nall live tests passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
