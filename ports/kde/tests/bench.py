#!/usr/bin/env python3
"""Benchmark the KWin effect in a private headless nested session.

Scenarios drive a continuously animating Wayland client at about 60 fps and
report the KWin process CPU time. This is a relative benchmark for the effect's render
paths, not a claim about a full Plasma desktop. FPS is vsync-capped in the nest;
`cpu_ms/frame` is derived from CPU time and paint passes and is the primary
frame-cost number.

    mise run kde:bench
    python3 ports/kde/tests/bench.py --duration 10 --filter scaled
"""

from __future__ import annotations

import argparse
import os
import shutil
import subprocess
import time
from pathlib import Path

REPO = Path(__file__).resolve().parents[3]
NEST = REPO / "ports/kde/dev/nest.sh"
BUILD = REPO / "build-kde"
STATE = Path(os.environ.get("ULTRABOLIC_BENCH_STATE", "/tmp/opencode/kde-bench-nest"))


def env() -> dict[str, str]:
    out = os.environ.copy()
    out["ULTRABOLIC_NEST_STATE"] = str(STATE)
    out["ULTRABOLIC_BUILD"] = str(BUILD)
    out.setdefault("NEST_WIDTH", "1920")
    out.setdefault("NEST_HEIGHT", "1080")
    return out


def run(command, *, check=True, quiet=True):
    if not quiet:
        print("+", " ".join(str(c) for c in command), flush=True)
    return subprocess.run([str(c) for c in command], env=env(), check=check,
                          stdout=subprocess.DEVNULL if quiet else None,
                          stderr=subprocess.DEVNULL if quiet else None)


def bus() -> str:
    return (STATE / "bus").read_text().strip()


def qdbus(interface: str, method: str, *args: str, check=True):
    command = ["qdbus6", "org.kde.KWin", interface, method, *args]
    e = env()
    e["DBUS_SESSION_BUS_ADDRESS"] = bus()
    return subprocess.run(command, env=e, check=check, capture_output=True, text=True)


def write_config(edge_scale: float, mode: str, mipmaps: bool = True):
    path = STATE / "config/ultrabolic/config.toml"
    path.write_text(
        "[field]\n"
        "band_left = 0.0\n"
        "band_center = 0.6666667\n"
        "band_right = 0.3333333\n"
        f"edge_scale = {edge_scale}\n"
        "\n[grid]\n"
        f'mode = "{mode}"\n'
        "\n[quality]\n"
        f"mipmaps = {'true' if mipmaps else 'false'}\n"
    )
    qdbus("/Ultrabolic", "org.kde.kwin.ultrabolic.reload")


def place(x: int, width: int = 1400, height: int = 800):
    script = STATE / "place-bench.js"
    script.write_text(
        "for (const w of workspace.windowList()) {\n"
        "  if (w.normalWindow) w.frameGeometry = { x: %d, y: 60, width: %d, height: %d };\n"
        "}\n" % (x, width, height)
    )
    run([NEST, "script", script])


def frame_count() -> int:
    out = qdbus("/Ultrabolic", "org.kde.kwin.ultrabolic.frameCount").stdout.strip()
    try:
        return int(out)
    except ValueError:
        return 0


def ticks(pid: int) -> int:
    try:
        fields = Path(f"/proc/{pid}/stat").read_text().split()
    except OSError:
        return 0
    return int(fields[13]) + int(fields[14])


def cpu_percent(before: int, after: int, elapsed: float) -> float:
    hz = os.sysconf("SC_CLK_TCK")
    return (after - before) / hz / elapsed * 100.0


def scenario(name: str, enabled: bool, edge: float, mode: str, x: int,
             mipmaps: bool, duration: float) -> dict:
    qdbus("/Ultrabolic", "org.kde.kwin.ultrabolic.setEnabled", "true" if enabled else "false")
    write_config(edge, mode, mipmaps)
    place(x)
    time.sleep(1.0)

    if name.startswith("scaled"):
        current = qdbus("/Ultrabolic", "org.kde.kwin.ultrabolic.state").stdout
        if "redirects=0" in current:
            raise RuntimeError(f"{name}: window was not scaled; placement failed ({current.strip()})")

    kwin_pid = int((STATE / "pid").read_text().strip())
    client_pid = 0
    clients = STATE / "clients"
    if clients.exists():
        ids = [int(line) for line in clients.read_text().splitlines() if line.strip().isdigit()]
        if ids:
            client_pid = ids[-1]

    kwin_before = ticks(kwin_pid)
    client_before = ticks(client_pid) if client_pid else 0
    frames_before = frame_count()
    started = time.monotonic()
    time.sleep(duration)
    elapsed = time.monotonic() - started
    kwin_after = ticks(kwin_pid)
    client_after = ticks(client_pid) if client_pid else 0
    frames_after = frame_count()

    result = {
        "name": name,
        "kwin_cpu": cpu_percent(kwin_before, kwin_after, elapsed),
        "client_cpu": cpu_percent(client_before, client_after, elapsed) if client_pid else 0.0,
        "fps": (frames_after - frames_before) / elapsed,
    }
    # CPU time per painted frame. The FPS number is vsync-capped in the nest;
    # this derived value is a frame-cost proxy that is not clamped by the
    # refresh rate.
    result["cpu_ms_per_frame"] = (
        (result["kwin_cpu"] / 100.0) / result["fps"] * 1000.0 if result["fps"] > 0 else 0.0
    )
    print(f"{name:14s} kwin_cpu={result['kwin_cpu']:6.1f}%  "
          f"client_cpu={result['client_cpu']:6.1f}%  fps={result['fps']:5.1f}  "
          f"cpu_ms/frame={result['cpu_ms_per_frame']:5.3f}", flush=True)
    return result


SCENARIOS = [
    # name, enabled, edge_scale, grid mode, x
    ("loaded-off", False, 1 / 9, "none", 100, True),
    ("grid-only", True, 1.0, "highlight", 100, True),
    ("scaled", True, 1 / 9, "none", 700, True),
    ("scaled-grid", True, 1 / 9, "highlight", 700, True),
    ("scaled-grid-nomip", True, 1 / 9, "highlight", 700, False),
]


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--duration", type=float, default=8.0)
    parser.add_argument("--repeat", type=int, default=2)
    parser.add_argument("--filter", default="")
    args = parser.parse_args()

    STATE.mkdir(parents=True, exist_ok=True)
    run([NEST, "down"], check=False)
    run([NEST, "up"], quiet=False)

    if shutil.which("es2gears_wayland"):
        client_command = [str(NEST), "run", "es2gears_wayland"]
    else:
        client_command = [str(NEST), "run", "foot", "-a", "ultrabolic-bench",
                          "-e", "sh", "-c", "while true; do date +%s%N; sleep 0.01; done"]
    client = subprocess.Popen(client_command, env=env(), stdin=subprocess.DEVNULL,
                              stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    time.sleep(1.2)

    rows = []
    try:
        for name, enabled, edge, mode, x, mipmaps in SCENARIOS:
            if args.filter and args.filter not in name:
                continue
            for _ in range(max(1, args.repeat)):
                rows.append(scenario(name, enabled, edge, mode, x, mipmaps, args.duration))
    finally:
        client.terminate()
        try:
            client.wait(timeout=2)
        except subprocess.TimeoutExpired:
            client.kill()
        run([NEST, "down"], check=False)

    if rows:
        baseline = next((r["kwin_cpu"] for r in rows if r["name"] == "loaded-off"), None)
        print("\nsummary (median of runs; lower is better)")
        for name in dict.fromkeys(r["name"] for r in rows):
            values = sorted(r["kwin_cpu"] for r in rows if r["name"] == name)
            middle = len(values) // 2
            if len(values) % 2:
                median = values[middle]
            else:
                median = (values[middle - 1] + values[middle]) / 2.0
            frame_values = sorted(r["cpu_ms_per_frame"] for r in rows if r["name"] == name)
            if len(frame_values) % 2:
                frame_median = frame_values[middle]
            else:
                frame_median = (frame_values[middle - 1] + frame_values[middle]) / 2.0
            delta = "" if baseline is None or name == "loaded-off" else f"  {median - baseline:+5.1f}pp"
            print(f"  {name:14s} {median:6.1f}%  {frame_median:5.3f} ms/frame{delta}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
