#!/usr/bin/env python3
"""Performance benchmark for the Hyprland plugin.

This does not try to make the numbers look good. It measures the current build
so we can see where time actually goes before changing anything.

The workload is a continuously damaged test-pattern window (about 60 commits/s)
inside the nested test compositor. For each scenario we report the nested
compositor's CPU time (one core = 100%) and the client frame rate.

    mise run hypr:bench
    python3 ports/hyprland/tests/bench.py --duration 10 --filter scaled
"""

from __future__ import annotations

import argparse
import os
import re
import shutil
import signal
import subprocess
import time
from pathlib import Path

from harness import CLIENT, CLIENT_DIR, PLUGIN, REPO, HyprlandSession, wait_until


def run(command, cwd=None):
    print("+", " ".join(str(c) for c in command))
    subprocess.run(command, cwd=cwd, check=True)


SCENARIOS = [
    # name, plugin loaded, field enabled, grid mode, window x, notes
    ("unloaded", False, False, None, 200, "plugin not loaded (compositor + client baseline)"),
    ("loaded-off", True, False, "none", 200, "plugin loaded, nothing drawn, nothing scaled"),
    ("grid-only", True, False, "highlight", 200, "grid drawn, scaling off"),
    ("focus", True, True, "none", 200, "scaling on, 1:1, no grid"),
    ("scaled", True, True, "none", 850, "scaled, no grid"),
    ("scaled-grid", True, True, "highlight", 850, "scaled + grid"),
]


def read_cpu_ticks(pid: int) -> int:
    try:
        fields = Path(f"/proc/{pid}/stat").read_text().split()
    except OSError:
        return 0
    # utime and stime are fields 14 and 15 (1-based), after comm/state.
    return int(fields[13]) + int(fields[14])


def write_config(session: HyprlandSession, grid_mode: str):
    path = session.runtime.parent / "ultrabolic.toml"
    if grid_mode == "default":
        path.unlink(missing_ok=True)
    else:
        path.write_text(f'[grid]\nmode = "{grid_mode}"\n')
    session.ultrabolic("reload")


def bench_one(session: HyprlandSession, client, name, loaded, enabled, grid_mode, x, note, duration):
    if loaded:
        write_config(session, grid_mode)
        session.ultrabolic("on" if enabled else "off")
    session.place(client["address"], x, 200, 400, 300)
    time.sleep(0.6)

    pid = session.proc.pid if session.proc else 0
    ticks_before = read_cpu_ticks(pid)
    started = time.monotonic()
    frames = 0
    next_client = started
    next_host = started

    while True:
        now = time.monotonic()
        if now - started >= duration:
            break
        if now >= next_client:
            session.poke_clients(settle=False)
            frames += 1
            next_client = now + 1.0 / 60.0
        if now >= next_host:
            session._host_poke()
            next_host = now + 0.1
        time.sleep(0.002)

    elapsed = time.monotonic() - started
    ticks_after = read_cpu_ticks(pid)
    hz = os.sysconf("SC_CLK_TCK")
    cpu = (ticks_after - ticks_before) / hz / elapsed * 100.0

    print(f"{name:18s} cpu={cpu:6.1f}%  frame_commits={frames / elapsed:5.1f}/s  ({note})")
    return {"name": name, "cpu": cpu, "fps": frames / elapsed}


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--duration", type=float, default=8.0, help="seconds per scenario")
    parser.add_argument("--filter", default="", help="only run scenarios containing this text")
    parser.add_argument("--no-build", action="store_true")
    args = parser.parse_args()

    if not args.no_build:
        run(["make", "-C", str(CLIENT_DIR), "-j"])
        run(["cmake", "-S", str(REPO / "ports" / "hyprland"), "-B", str(REPO / "ports" / "hyprland" / "build"), "-DCMAKE_BUILD_TYPE=Release"])
        run(["cmake", "--build", str(REPO / "ports" / "hyprland" / "build"), "-j"])

    plugin = Path("/tmp/ubt/ultrabolic.so")
    plugin.parent.mkdir(parents=True, exist_ok=True)
    shutil.copy2(PLUGIN, plugin)

    session = HyprlandSession()
    results = []
    try:
        session.start()
        client = session.launch_client(400, 300, log_name="bench")
        plugin_loaded = False

        for name, loaded, enabled, grid_mode, x, note in SCENARIOS:
            if args.filter and args.filter not in name:
                continue
            if loaded and not plugin_loaded:
                session.plugin_load(plugin)
                wait_until(lambda: "ultrabolic:" in session.ultrabolic("config"), timeout=5, what="ultrabolic command")
                time.sleep(3.4)  # let the load notification expire
                plugin_loaded = True
            results.append(bench_one(session, client, name, loaded, enabled, grid_mode, x, note, args.duration))
    finally:
        # Restore the default config for the next run.
        try:
            (session.runtime.parent / "ultrabolic.toml").unlink(missing_ok=True)
        except Exception:
            pass
        session.stop()

    if results:
        baseline = next((r["cpu"] for r in results if r["name"] == "unloaded"), None)
        print("\nsummary (lower CPU is better; delta vs plugin-unloaded baseline):")
        for row in sorted(results, key=lambda r: r["cpu"]):
            delta = "" if baseline is None or row["name"] == "unloaded" else f"  {row['cpu'] - baseline:+5.1f}pp"
            print(f"  {row['name']:18s} {row['cpu']:6.1f}%{delta}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
