#!/usr/bin/env python3
"""Orbit bench on the console: load Outside grandma house like scene_bench2, start the thread profiler (flushed
once after the run by default), then hold the right stick for `seconds` while sampling the [dk] reports.

    tools/switch/scene_bench3.py                  # reload, settle, profile 30 s while orbiting the camera 30 s
    tools/switch/scene_bench3.py --seconds 20     # shorter run
    tools/switch/scene_bench3.py --no-reload      # the game is already running at the save

The profiler gets `profile <seconds> <flush_seconds>` (the second argument is optional on the console; default 1 s
keeps the old periodic flush). This script passes flush_seconds = seconds so the samples stay in memory during the
camera movement and are written once at the end, avoiding the SD-card stalls periodic flushes cause.
"""
import argparse
import re
import sys
import time
from pathlib import Path

import scene_bench as sb
import scene_bench2 as sb2

ROOT = Path(__file__).resolve().parents[2]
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


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--no-reload", action="store_true", help="the game is already running")
    ap.add_argument("--settle", type=float, default=15, help="seconds after the save/recipe before moving (default 15)")
    ap.add_argument("--seconds", type=float, default=30, help="camera movement and profile length (default 30)")
    ap.add_argument("--flush-seconds", type=float, default=None,
                    help="profiler flush interval in seconds (default: same as --seconds)")
    ap.add_argument("--stick-ms", default="905", help="right stick duration of scene_bench's entry recipe")
    ap.add_argument("--stick-x", type=float, default=0.5, help="held right-stick x while orbiting (default 0.5)")
    ap.add_argument("--stick-y", type=float, default=0.0, help="held right-stick y while orbiting (default 0.0)")
    ap.add_argument("--samples", default=str(ROOT / "build" / "bench3_orbit.samples"),
                    help="local path for the downloaded profile (default build/bench3_orbit.samples)")
    ap.add_argument("--profile-wait", type=float, default=180, help="seconds to wait for the profile to finish")
    args = ap.parse_args()

    if not args.no_reload:
        print("[bench3]", sb.dbg("reload").strip().splitlines()[-1])
    cur = sb.wait_live()
    if not cur:
        print("[bench3] the debug server never answered", file=sys.stderr)
        return 2
    print(f"[bench3] live: {cur.get('version')} stage={cur.get('stage')} frame={cur.get('frame')}")
    sb.run_steps(sb.RECIPE.format(stick=args.stick_ms))
    print("[bench3] waiting for the shader queue to drain")
    sb.wait_shaders()
    print(f"[bench3] settling {args.settle:.0f} s")
    time.sleep(args.settle)
    st = sb.info()
    print(f"[bench3] stage={st.get('stage')} frame={st.get('frame')}")

    flush_s = args.flush_seconds if args.flush_seconds is not None else args.seconds
    before = profile_files()
    out = sb.dbg("raw", "profile", f"{args.seconds:g}", f"{flush_s:g}")
    if "sampling" not in out:
        print("[bench3] profile failed:", out.strip(), file=sys.stderr)
        return 2
    print(f"[bench3] profiling {args.seconds:g} s (flush {flush_s:g} s) while the camera moves")

    rows = gpu_rows = []
    try:
        print(f"[bench3] holding right stick ({args.stick_x:g}, {args.stick_y:g})")
        sb.dbg("raw", "stick", "R", f"{args.stick_x:g}", f"{args.stick_y:g}")
        rows, gpu_rows = sb2.sample(args.seconds)
    finally:
        sb.dbg("release")
    print("[bench3] camera released")
    sb2.report(rows, gpu_rows, f"orbit {args.seconds:g} s")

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
