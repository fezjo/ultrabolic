#!/usr/bin/env python3
"""Display-matrix tests for the Umbriel ultrabolic port.

Covers fractional output scale, a rotated output, and a two-output desktop.
Each case starts its own private headless Umbriel and checks the drawn box,
client geometry, grid, and pointer mapping on that output.

    mise run umbriel:displays
    python3 ports/umbriel/tests/displays.py --filter fractional --keep
"""

from __future__ import annotations

import argparse
import sys
import traceback
from pathlib import Path

HERE = Path(__file__).resolve().parent
REPO = HERE.parents[2]
sys.path.insert(0, str(HERE))

from run import (
    GRID_PIXEL,
    TEST_BG,
    UmbrielSession,
    count_colour,
    expect,
    expect_close,
    find_window_box,
    wait_until,
)


def logical_box(device_box, output_scale):
    return tuple(value / output_scale for value in device_box)


def check_output(session, app, output_name, x_fraction, pointer=True):
    data = session.output_data(output_name)
    out_scale = data.get("scale", 1.0)
    out_w = data["logical_size"]["width"]
    out_x = data["position"]["x"]
    out_y = data["position"]["y"]

    widget = session.window(app)
    expect(widget is not None, f"{app} missing")
    target_local = out_w * x_fraction - widget["w"] / 2.0
    target_global = out_x + target_local
    session.move_to(app, round(target_global))
    window = session.window(app)
    expect(window["output"] == output_name, f"window is on {window['output']}, want {output_name}")

    scale = session.scale_for(window, output_name)
    image = session.screenshot(f"{app}-{output_name}", output=output_name)
    device = find_window_box(image, background=TEST_BG, threshold=40)
    expect(device is not None, f"no window on {output_name}")
    found = logical_box(device, out_scale)
    want = session.expected_box({
        "x": window["x"] - out_x,
        "y": window["y"] - out_y,
        "w": window["w"],
        "h": window["h"],
    }, scale)
    for got, expected, name in zip(found, want, ("x", "y", "w", "h")):
        expect_close(got, expected, 4.0, f"{output_name} box.{name}")
    expect(window["w"] == 300 and window["h"] == 200, "client reflowed")

    if pointer:
        # Pointer travel is in logical desktop coordinates; the screenshot is
        # device-resolution for fractional scale.
        px_local = found[0] + found[2] * 0.3
        py_local = found[1] + found[3] * 0.5
        px = round(out_x + px_local)
        py = round(out_y + py_local)
        total = session.layout_extent()
        offset = session.event_offset(app)
        session.pointer([f"move {px} {py}", "sleep 150", "quit"], extent=total)
        events = session.new_events(app, offset)
        motions = [e for e in events if e.get("event") in ("enter", "motion")]
        print("  events", [(e.get("event"), round(e.get("x", 0), 1), round(e.get("y", 0), 1)) for e in motions])
        expect(motions, f"no pointer event on {output_name}: {events}")
        last = motions[-1]
        print(
            f"  pointer {output_name} found={found} window=({window['x']},{window['y']},{window['w']},{window['h']}) "
            f"click=({px_local:.1f},{py_local:.1f}) last=({last['x']:.1f},{last['y']:.1f}) scale={scale:.3f}"
        )
        expect_close(last["x"], (px_local - found[0]) / scale, 4.0, f"{output_name} pointer x")
        expect_close(last["y"], (py_local - found[1]) / scale, 4.0, f"{output_name} pointer y")

    return window, scale


def check_grid(session, output_name):
    data = session.output_data(output_name)
    width = data["logical_size"]["width"]
    image = session.screenshot(f"grid-{output_name}", output=output_name)
    stripe = image.crop((0, 0, min(250, width), image.height))
    pixels = count_colour(stripe, GRID_PIXEL, tolerance=3)
    expect(pixels > 50, f"grid missing on {output_name} ({pixels} pixels)")


def run_case(name, scale, transform, outputs, keep):
    state = Path(f"/tmp/ubt/umbriel-display-{name}")
    session = UmbrielSession(state, keep=keep, scale=scale, transform=transform, outputs=outputs)
    app = f"ultrabolic-{name}"
    try:
        session.start()
        expect(len(session.outputs_data) == outputs, f"{name}: {len(session.outputs_data)} outputs, want {outputs}")
        for output in session.outputs_data:
            check_grid(session, output["name"])

        session.spawn_client(app, width=300, height=200)
        session.float(app)
        session.resize(app, 300, 200)

        if outputs == 1:
            check_output(session, app, session.output_data()["name"], 0.85)
            check_output(session, app, session.output_data()["name"], 0.35)
        else:
            first = session.output_data()["name"]
            check_output(session, app, first, 0.8)
            session.focus(app)
            session.msg("window-move-to-output-next")
            second = next(o["name"] for o in session.outputs_data if o["name"] != first)
            wait_until(lambda: session.window(app)["output"] == second, what=f"window on {second}")
            check_output(session, app, second, 0.8)
            check_output(session, app, second, 0.4)
            # And back to the first output.
            session.msg("window-move-to-output-next")
            wait_until(lambda: session.window(app)["output"] == first, what=f"window back on {first}")
            check_output(session, app, first, 0.4)
    finally:
        if keep:
            print(f"kept {name}: socket={session.socket} display={session.display}")
        else:
            session.stop()


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--filter", default="")
    parser.add_argument("--keep", action="store_true")
    args = parser.parse_args()

    cases = [
        ("fractional", 1.5, "normal", 1),
        ("rotation", 1.0, "90", 1),
        ("multimonitor", 1.0, "normal", 2),
    ]
    failures = []
    for name, scale, transform, outputs in cases:
        if args.filter and args.filter not in name:
            continue
        try:
            run_case(name, scale, transform, outputs, args.keep)
        except Exception as exc:  # noqa: BLE001
            failures.append((name, exc))
            print(f"FAIL {name}: {exc}")
            traceback.print_exc()
        else:
            print(f"PASS {name}")

    if failures:
        print(f"\n{len(failures)} display case(s) failed")
        return 1
    print("\nall display-matrix tests passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
