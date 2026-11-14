#!/usr/bin/env python3
"""Performance benchmark for the Hyprland plugin.

This does not try to make the numbers look good. It measures the current build
so we can see where time actually goes before changing anything.

Each scenario reports the nested compositor's CPU time (one core = 100%) under
a continuously animating client. `ULTRABOLIC_TEST_RUNTIME` selects the private
runtime directory; the global live-suite lock still serializes runs.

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
    # name, plugin loaded, field enabled, grid mode, window x, borderangle, notes
    ("unloaded", False, False, None, 200, False, "plugin not loaded (compositor + client baseline)"),
    ("loaded-off", True, False, "none", 200, False, "plugin loaded, nothing drawn, nothing scaled"),
    ("grid-only", True, True, "highlight", 200, False, "grid drawn, window in the focus band at 1:1"),
    ("focus", True, True, "none", 200, False, "scaling on, 1:1, no grid"),
    ("scaled", True, True, "none", 850, False, "scaled, no grid"),
    ("scaled-grid", True, True, "highlight", 850, False, "scaled + grid"),
    ("borderangle", True, True, "none", 200, True, "1:1, looping border colour animation"),
    ("scaled-borderangle", True, True, "none", 850, True, "scaled, looping border colour animation"),
    ("scaled-borderangle-grid", True, True, "highlight", 850, True, "scaled + grid + border animation"),
]

BORDERANGLE_CONFIG = '\nhl.animation({ leaf = "borderangle", enabled = true, speed = 8, bezier = "linear", style = "loop" })\n'


def enable_borderangle(session: HyprlandSession):
    path = session.runtime.parent / "hyprland.lua"
    text = path.read_text()
    if "borderangle" in text:
        return
    updated = text.replace("animations = { enabled = false },", "animations = { enabled = true },")
    if updated == text:
        raise SystemExit("bench: harness config no longer contains 'animations = { enabled = false }'")
    path.write_text(updated + BORDERANGLE_CONFIG)
    session.hyprctl("reload", as_json=False)
    configs = session.hyprctl("animations") or []
    entries = [entry for group in configs for entry in group] if configs and isinstance(configs[0], list) else configs
    if not any(entry.get("name") == "borderangle" and entry.get("enabled") for entry in entries):
        raise SystemExit("bench: borderangle animation did not enable")


def launch_animating_client(session: HyprlandSession):
    if shutil.which("es2gears_wayland"):
        command = ["es2gears_wayland"]
    elif shutil.which("foot"):
        command = ["foot", "-a", "ultrabolic-bench", "-e", "sh", "-c", "while true; do date +%s%N; sleep 0.01; done"]
    else:
        raise SystemExit("bench: no animating client (install es2gears_wayland or foot)")

    before = {client["address"] for client in session.clients_json()}
    proc = subprocess.Popen(
        command,
        env=session.env(),
        stdin=subprocess.DEVNULL,
        stdout=subprocess.DEVNULL,
        stderr=subprocess.DEVNULL,
        start_new_session=True,
    )
    session.processes.append(proc)

    def mapped():
        for client in session.clients_json():
            if client["address"] not in before:
                return client
        return None

    client = wait_until(mapped, timeout=10, what="animating client")
    if proc.poll() is not None:
        raise SystemExit(f"bench: animating client exited with {proc.returncode}")
    return {**client, "process": proc}


def read_cpu_ticks(pid: int) -> int:
    try:
        fields = Path(f"/proc/{pid}/stat").read_text().split()
    except OSError:
        return 0
    # utime and stime are fields 14 and 15 (1-based), after comm/state.
    return int(fields[13]) + int(fields[14])


def write_config(session: HyprlandSession, grid_mode: str | None):
    path = session.runtime.parent / "ultrabolic.toml"
    mode = grid_mode or "none"
    path.write_text(f'[grid]\nmode = "{mode}"\n')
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
    next_host = started

    while True:
        now = time.monotonic()
        if now - started >= duration:
            break
        if now >= next_host:
            session._host_poke()
            next_host = now + 0.1
        time.sleep(0.002)

    elapsed = time.monotonic() - started
    ticks_after = read_cpu_ticks(pid)
    hz = os.sysconf("SC_CLK_TCK")
    cpu = (ticks_after - ticks_before) / hz / elapsed * 100.0

    print(f"{name:26s} cpu={cpu:6.1f}%  ({note})")
    return {"name": name, "cpu": cpu}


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

    runtime = Path(os.environ.get("ULTRABOLIC_TEST_RUNTIME", "/tmp/ubt/runtime"))
    plugin = runtime.parent / "ultrabolic.so"
    plugin.parent.mkdir(parents=True, exist_ok=True)
    shutil.copy2(PLUGIN, plugin)

    # Make SIGTERM unwind through `finally` so `stop()` removes the private
    # host output instead of leaving a phantom monitor and workspace.
    def _graceful_exit(signum, _frame):
        raise SystemExit(128 + signum)

    for _signal in (signal.SIGTERM, signal.SIGHUP):
        signal.signal(_signal, _graceful_exit)

    session = HyprlandSession(runtime=runtime, log_path=runtime.parent / "hyprland.log")
    results = []
    try:
        session.start()
        client = launch_animating_client(session)
        plugin_loaded = False
        borderangle_enabled = False

        for name, loaded, enabled, grid_mode, x, borderangle, note in SCENARIOS:
            if args.filter and args.filter not in name:
                continue
            if borderangle and not borderangle_enabled:
                # The gradient's loop starts when a window maps, so reload the
                # animation config and remap the client before measuring.
                enable_borderangle(session)
                session.close_client(client)
                client = launch_animating_client(session)
                borderangle_enabled = True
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
            print(f"  {row['name']:26s} {row['cpu']:6.1f}%{delta}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
