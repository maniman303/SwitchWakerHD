#!/usr/bin/env python3
"""Orbit bench on the console: load the proper spot (tools/switch/perf_states/grandma.wwstate, the outside-grandma-
house save spot) by default, start the thread profiler (one flush after the run), hold the right stick fully tilted
(1.0, 0) for 20 s while recording every frame with "bench rec", and write the orbit data at 0.1 s intervals.

    tools/switch/scene_bench3.py                  # reload, load the grandma state, settle, record/profile 20 s orbit
    tools/switch/scene_bench3.py --seconds 60     # longer run
    tools/switch/scene_bench3.py --no-reload      # skip the restart, still load the grandma state
    tools/switch/scene_bench3.py --stick-x 0.5    # slower half-tilt orbit (default: 1.0, full tilt)
    tools/switch/scene_bench3.py --recipe         # legacy: reload + file-select recipe only (no portable state)

Data collection:
  - FPS/frame times come from the console's per-frame recording ("bench rec N", N = seconds * 30), sampled here at
    0.1 s intervals (mean frame time of the frames in each 100 ms window; the file has every 0.1 s row). No console
    log or status polling happens during the orbit.
  - Profiling: "profile <profile_s> <flush_s>" samples 7 threads every 1 ms. The profile runs 1 s past the orbit and
    flushes after that (unless --flush-seconds is given), so its single end write happens after camera release.
"""
import argparse
import re
import sys
import time
from pathlib import Path

import perf_test as pt
import scene_bench as sb
import wwhd_debug as dbg

ROOT = Path(__file__).resolve().parents[2]
STATES = ROOT / "tools" / "switch" / "perf_states"
PROFILE_RE = re.compile(r"\[profile\] (logs/prof_\d+\.samples):")


def profile_files():
    return set(PROFILE_RE.findall(sb.dbg("raw", "logtext")))


def wait_profile(done, timeout_s):
    deadline = time.time() + timeout_s
    while time.time() < deadline:
        now = set(PROFILE_RE.findall(sb.dbg("raw", "logtext")))
        new = now - done
        if new:
            return sorted(new)[-1]
        time.sleep(2)
    return None


def record_orbit(con, frames):
    """bench rec N: one row per presented frame during the orbit."""
    text = con.cmd("bench", "rec", str(frames), timeout=frames / 10 + 90)
    rows, no_control = [], 0
    for line in text.splitlines():
        if line.startswith("# no_control_checks"):
            no_control = int(line.split()[-1])
        elif line and not line.startswith("#"):
            p = [int(x) for x in line.split()]
            if len(p) >= 9:
                rows.append(p)
    return rows, no_control


def pct(v, q):
    if not v:
        return 0.0
    v = sorted(v)
    k = (len(v) - 1) * q / 100.0
    f = int(k)
    c = min(f + 1, len(v) - 1)
    return v[f] + (v[c] - v[f]) * (k - f)


def orbit_series(rows, seconds):
    """One row per 0.1 s window. Frame rows: dt_us render_us main_us gpu_us passes draws behind control res."""
    total_us = sum(r[0] for r in rows)
    t = 0
    bins = {}
    for r in rows:
        t += r[0]
        k = int((t - 1) // 100000) if t else 0  # 100 ms window the frame's present belongs to
        bins.setdefault(k, []).append(r)
    series = []
    for k in range(int(round(seconds * 10))):
        rr = bins.get(k, [])
        if rr:
            dt = [r[0] / 1000.0 for r in rr]
            mean_dt = sum(dt) / len(dt)
            series.append({
                "t_s": (k + 1) / 10.0,
                "frames": len(rr),
                "fps": 1000.0 / mean_dt,
                "mean_dt_ms": mean_dt,
                "max_dt_ms": max(dt),
                "mean_main_ms": sum(r[2] for r in rr) / len(rr) / 1000.0,
                "mean_render_ms": sum(r[1] for r in rr) / len(rr) / 1000.0,
                "mean_draws": sum(r[5] for r in rr) / len(rr),
            })
    return series, total_us


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--no-reload", action="store_true", help="the game is already running")
    ap.add_argument("--state", default="grandma",
                    help="portable state under tools/switch/perf_states to load (default: grandma, outside grandma house)")
    ap.add_argument("--recipe", action="store_true",
                    help="legacy: enter the save with the file-select recipe instead of loading the state")
    ap.add_argument("--settle", type=float, default=15, help="seconds after the save/recipe before moving (default 15)")
    ap.add_argument("--seconds", type=float, default=20, help="camera movement and profile length (default 20)")
    ap.add_argument("--flush-seconds", type=float, default=None,
                    help="profiler flush interval in seconds (default: 1 s after the profile window)")
    ap.add_argument("--stick-ms", default="905", help="right stick duration of scene_bench's entry recipe")
    ap.add_argument("--stick-x", type=float, default=1.0, help="held right-stick x while orbiting (default 1.0, full tilt)")
    ap.add_argument("--stick-y", type=float, default=0.0, help="held right-stick y while orbiting (default 0.0)")
    ap.add_argument("--samples", default=str(ROOT / "build" / "bench3_orbit.samples"),
                    help="local path for the downloaded profile (default build/bench3_orbit.samples)")
    ap.add_argument("--csv", default=str(ROOT / "build" / "bench3_orbit_0.1s.csv"),
                    help="0.1 s orbit data output (default build/bench3_orbit_0.1s.csv)")
    ap.add_argument("--profile-wait", type=float, default=180, help="seconds to wait for the profile to finish")
    args = ap.parse_args()

    con = pt.Console(dbg.default_host())
    if not args.no_reload:
        print("[bench3] restarting: the forwarder loads the NRO from the SD card again")
        con.try_cmd("reload", timeout=10)
        time.sleep(4)
        if not con.wait_up(150):
            print("[bench3] the game did not come back after reload", file=sys.stderr)
            return 2
    if con.try_cmd("bench", "status") is None:
        print("[bench3] the debug server has no bench command", file=sys.stderr)
        return 2
    pt.boot_to_gameplay(con, reload=False)
    st_boot = con.status()
    print(f"[bench3] in game: {st_boot.get('stage')} frame {st_boot.get('frame')}")
    if args.recipe:
        sb.run_steps(sb.RECIPE.format(stick=args.stick_ms))
    else:
        local = STATES / f"{args.state}.wwstate"
        if not local.exists():
            print(f"[bench3] no state {local}", file=sys.stderr)
            return 2
        pt.ensure_states(con, [args.state])
        s0 = con.status()
        arrivals = int(s0.get("arrivals", "0"))
        print(f"[bench3] loading spot state {args.state}")
        print("[bench3]", con.cmd("bench", "load", args.state).strip())
        deadline = time.time() + 90
        while time.time() < deadline:
            if int(con.status().get("arrivals", "0")) > arrivals:
                break
            time.sleep(1)
        else:
            print(f"[bench3] state {args.state} did not arrive", file=sys.stderr)
            return 2
        ctrl_deadline = time.time() + 60
        while time.time() < ctrl_deadline:
            if con.status().get("control", "0").startswith("1"):
                break
            time.sleep(1)
        else:
            print(f"[bench3] state {args.state} loaded but control did not return", file=sys.stderr)
            return 2
    print("[bench3] waiting for the shader queue to drain")
    sb.wait_shaders()
    print(f"[bench3] settling {args.settle:.0f} s")
    time.sleep(args.settle)
    st = sb.info()
    print(f"[bench3] stage={st.get('stage')} frame={st.get('frame')}")

    profile_s = args.seconds + 1.0  # camera released before the profile's single end flush
    flush_s = args.flush_seconds if args.flush_seconds is not None else profile_s + 1.0
    before = profile_files()
    out = sb.dbg("raw", "profile", f"{profile_s:g}", f"{flush_s:g}")
    if "sampling" not in out:
        print("[bench3] profile failed:", out.strip(), file=sys.stderr)
        return 2
    print(f"[bench3] profiling {profile_s:g} s (orbit {args.seconds:g} s, flush {flush_s:g} s) while the camera moves")

    frames = max(1, int(round(args.seconds * 30)))
    rows, no_control = [], 0
    try:
        print(f"[bench3] holding right stick ({args.stick_x:g}, {args.stick_y:g}), recording {frames} frames")
        sb.dbg("raw", "stick", "R", f"{args.stick_x:g}", f"{args.stick_y:g}")
        rows, no_control = record_orbit(con, frames)
    finally:
        sb.dbg("release")
    print("[bench3] camera released")

    local_csv = Path(args.csv)
    series, total_us = orbit_series(rows, args.seconds)
    if series:
        local_csv.parent.mkdir(parents=True, exist_ok=True)
        cols = ["t_s", "frames", "fps", "mean_dt_ms", "max_dt_ms", "mean_main_ms", "mean_render_ms", "mean_draws"]
        with open(local_csv, "w", encoding="utf-8", newline="") as f:
            f.write(",".join(cols) + "\n")
            for r in series:
                f.write(",".join(f"{r[c]:.3f}" if isinstance(r[c], float) else str(r[c]) for c in cols) + "\n")
    dts = [r[0] / 1000.0 for r in rows]
    fps_series = [r["fps"] for r in series]
    print(f"[bench3] orbit {len(rows)} frames / {total_us / 1e6:.3f} s = {len(rows) * 1e6 / total_us if total_us else 0:.3f} fps"
          f" (frame dt median {pct(dts, 50):.2f} p95 {pct(dts, 95):.2f} max {max(dts) if dts else 0:.2f} ms)"
          + (f"  NO CONTROL {no_control}" if no_control else ""))
    print(f"[bench3] 0.1 s samples: {len(series)}; fps min {min(fps_series) if fps_series else 0:.2f}"
          f" median {pct(fps_series, 50):.2f} max {max(fps_series) if fps_series else 0:.2f};"
          f" below 29.5: {sum(1 for x in fps_series if x < 29.5)}; csv {local_csv}")
    if series:
        worst = sorted(series, key=lambda r: r["fps"])[:5]
        print("[bench3] worst 0.1 s:", ", ".join(f"{r['t_s']:.1f}s {r['fps']:.2f}fps/{r['mean_dt_ms']:.2f}ms/{r['mean_draws']:.0f}d" for r in worst))

    print("[bench3] waiting for the profile flush")
    remote = wait_profile(before, args.profile_wait)
    if not remote:
        print("[bench3] profile did not finish before the timeout", file=sys.stderr)
        return 1
    local = Path(args.samples)
    local.parent.mkdir(parents=True, exist_ok=True)
    print(f"[bench3] downloading {remote} -> {local}")
    sb.dbg("get", remote, str(local), timeout=600)
    if not local.exists() or local.stat().st_size == 0:
        print("[bench3] profile download failed", file=sys.stderr)
        return 1
    print(f"[bench3] profile saved: {local}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
