#!/usr/bin/env python3
"""Performance benchmark for the Umbriel ultrabolic port.

A continuously damaged test-pattern window (60 redraw requests/s) runs in a
private headless Umbriel. For each scenario the compositor's CPU time is read
from /proc, one core = 100%. Numbers are machine-specific; use them for
before/after comparisons, not as an absolute budget.

    mise run umbriel:bench
    python3 ports/umbriel/tests/bench.py --duration 8 --repeats 2
"""

from __future__ import annotations

import argparse
import os
import signal
import statistics
import subprocess
import sys
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))

from run import UmbrielSession

SCENARIOS = [
    # name, field enabled, grid, window x, redraw
    ("off", False, "none", 200, True),
    ("grid-1to1", True, "highlight", 200, True),
    ("1to1-no-grid", True, "none", 200, True),
    ("scaled-grid", True, "highlight", 980, True),
    ("scaled-no-grid", True, "none", 980, True),
    ("idle-off", False, "none", 200, False),
]


def read_ticks(pid: int) -> int:
    try:
        fields = Path(f"/proc/{pid}/stat").read_text().split()
    except OSError:
        return 0
    return int(fields[13]) + int(fields[14])


def measure(session, app, name, enabled, grid, x, redraw, duration):
    session.write_config(grid_mode=grid, field_enabled=enabled)
    session.move_to(app, x)
    time.sleep(0.8)
    pid = session.proc.pid
    client_pid = session.window(app)["pid"]

    # Headless has no presentation loop of its own: a one-pixel screencopy is
    # the smallest request that builds a full scene frame. It also releases the
    # client buffer so the next SIGUSR1 redraw can be committed.
    capture = ["grim", "-g", "0,0 1x1", str(session.state / "frame.png")]
    capture_env = session.client_env()

    ticks_before = read_ticks(pid)
    started = time.monotonic()
    frames = 0
    while True:
        now = time.monotonic()
        if now - started >= duration:
            break
        if redraw:
            try:
                os.kill(client_pid, signal.SIGUSR1)
            except ProcessLookupError:
                break
            subprocess.run(
                capture,
                check=False,
                env=capture_env,
                stdout=subprocess.DEVNULL,
                stderr=subprocess.DEVNULL,
            )
            frames += 1
        else:
            time.sleep(0.05)
    elapsed = time.monotonic() - started
    ticks_after = read_ticks(pid)
    hz = os.sysconf("SC_CLK_TCK")
    cpu = (ticks_after - ticks_before) / hz / elapsed * 100.0
    fps = frames / elapsed
    ms = 10.0 * cpu / fps if fps > 0 else 0.0
    print(f"  {name:16s} cpu={cpu:6.1f}%  frames={fps:5.1f}/s  frame_cost={ms:5.2f}ms")
    return (cpu, fps, ms)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--duration", type=float, default=6.0)
    parser.add_argument("--repeats", type=int, default=2)
    parser.add_argument("--filter", default="")
    parser.add_argument("--keep", action="store_true")
    args = parser.parse_args()

    state = Path("/tmp/ubt/umbriel-bench")
    session = UmbrielSession(state, keep=args.keep)
    results = {}
    app = "ultrabolic-bench"
    try:
        session.start()
        session.spawn_client(app, width=400, height=240)
        session.float(app)
        session.resize(app, 400, 240)
        # Keep the benchmark process on one core; the client may use another.
        try:
            os.sched_setaffinity(session.proc.pid, {2})
        except (AttributeError, OSError):
            pass

        for name, enabled, grid, x, redraw in SCENARIOS:
            if args.filter and args.filter not in name:
                continue
            samples = []
            for _ in range(max(1, args.repeats)):
                samples.append(measure(session, app, name, enabled, grid, x, redraw, args.duration))
            cpu = statistics.median(s[0] for s in samples)
            fps = statistics.median(s[1] for s in samples)
            ms = statistics.median(s[2] for s in samples)
            results[name] = (cpu, fps, ms)
    finally:
        if args.keep:
            print(f"kept benchmark session: socket={session.socket} display={session.display}")
        else:
            session.stop()

    if results:
        print("\nsummary (CPU on one core; lower is better):")
        for name, (cpu, fps, ms) in sorted(results.items(), key=lambda item: item[1][2]):
            print(f"  {name:16s} {cpu:6.1f}%  {fps:5.1f} frames/s  {ms:5.2f} ms/frame")
        if "off" in results and "scaled-grid" in results:
            print(f"\nscaled+grid over off: {results['scaled-grid'][2] - results['off'][2]:+.2f} ms/frame")
        if "scaled-grid" in results and "scaled-no-grid" in results:
            print(f"grid over scaled window: {results['scaled-grid'][2] - results['scaled-no-grid'][2]:+.2f} ms/frame")
        if "scaled-no-grid" in results and "1to1-no-grid" in results:
            print(f"scaling over 1:1 window: {results['scaled-no-grid'][2] - results['1to1-no-grid'][2]:+.2f} ms/frame")
    return 0


if __name__ == "__main__":
    sys.exit(main())
