#!/usr/bin/env python3
"""Automatic multi-spot scene bench on the console: reload, load the Outset save exactly like scene_bench.py, then
sample the outside-grandma-house save spot and warps 3, 111 and 112.

    tools/switch/scene_bench2.py                 # save spot, then warps 3, 111 and 112, sampling each
    tools/switch/scene_bench2.py --spots 3,111,112  # only the three warp spots

The save is loaded with the exact recipe of scene_bench.py (same waits and right-stick nudge), so the game starts at
the same save point, time of day and camera before the spots. The spots are outside grandma house (save), warp 111
WarpD, warp 112 Xboss0 and warp 3 Dragon Roost Island. Warp 3 is last because its arrival event refuses later warps.
"""
import argparse
import re
import statistics
import sys
import time
from pathlib import Path

import scene_bench as sb

ROOT = Path(__file__).resolve().parents[2]
SPOTS = [("save", "Outside grandma house"), (111, "WarpD"), (112, "Xboss0"),
         (3, "Dragon Roost Island")]  # warp 3 (arrival event) last: an active event refuses later warps

# [dk] 28.9 fps; GX2 per frame: 7007 draws, ...; render thread busy 717 ms/s (CPU 703 ms/s), ...; GPU behind at 100% of presents; ...
DK_RE = re.compile(r"\[dk\] ([\d.]+) fps; GX2 per frame: (\d+) draws.*?"
                   r"render thread busy ([\d.]+) ms/s \(CPU ([\d.]+) ms/s\).*?"
                   r"GPU behind at ([\d.]+)% of presents")
# optional profiler line: [dk] GPU passes: ... (GPU active 23.1 ms/frame, 70% of frame; ...)
GPU_RE = re.compile(r"\[dk\] GPU passes:.*?\(GPU active ([\d.]+) ms/frame, ([\d.]+)% of frame")


def parse_log(text):
    dk = [(float(m.group(1)), int(m.group(2)), float(m.group(3)), float(m.group(4)), float(m.group(5)))
          for m in DK_RE.finditer(text)]
    gpu = [(float(m.group(1)), float(m.group(2))) for m in GPU_RE.finditer(text)]
    return dk, gpu


def read_log(tmp):
    sb.dbg("lastlog", str(tmp))
    try:
        text = tmp.read_text(errors="replace")
    except OSError:
        return [], []
    return parse_log(text)


def sample(seconds):
    """the [dk] fps and optional GPU active lines that appear during `seconds`"""
    rows, gpu_rows = [], []
    start = time.time()
    tmp = ROOT / "build" / "bench2_lastlog.log"
    dk_seen, gpu_seen = (len(x) for x in read_log(tmp))
    while time.time() - start < seconds:
        dk, gpu = read_log(tmp)
        if len(dk) > dk_seen:
            rows.extend(dk[dk_seen:])
            dk_seen = len(dk)
        if len(gpu) > gpu_seen:
            gpu_rows.extend(gpu[gpu_seen:])
            gpu_seen = len(gpu)
        time.sleep(1)
    return rows, gpu_rows


def control_now():
    text = sb.dbg("raw", "bench", "status")
    m = re.search(r"^control (\d+)", text, re.M)
    return bool(m and m.group(1) == "1")


def wait_control(limit_s=30):
    end = time.time() + limit_s
    while time.time() < end:
        if control_now():
            return True
        time.sleep(1)
    return False


def warp_when_ready(w, limit_s=30):
    """a warp is refused while Link has no control; wait for control and retry"""
    if not wait_control(limit_s):
        print(f"[bench2] warp {w}: Link still has no control; continuing", flush=True)
    for _ in range(3):
        out = sb.dbg("warp", str(w))
        print("[bench2]", out.strip())
        if "warp refused" not in out:
            return True
        if not wait_control(limit_s):
            break
    return False


def report(rows, gpu_rows, label):
    if not rows:
        print(f"[bench2] {label}: no [dk] line seen")
        return None
    steady = rows[-10:]
    fps = [r[0] for r in steady]
    draws = [r[1] for r in steady]
    render_busy = [r[2] for r in steady]
    render_cpu = [r[3] for r in steady]
    behind = [r[4] for r in steady]
    med_fps = statistics.median(fps)
    med_draws = statistics.median(draws)
    us = 1e6 / (med_fps * med_draws) if med_fps and med_draws else 0.0
    extra = (f", GPU behind {statistics.median(behind):.0f}% of presents")
    if gpu_rows:
        gs = gpu_rows[-10:]
        extra += (f", GPU active {statistics.median(g[1] for g in gs):.1f}% "
                  f"({statistics.median(g[0] for g in gs):.1f} ms/frame)")
    print(f"[bench2] {label}: {med_fps:.2f} fps at {med_draws:.0f} draws, {us:.3f} us/draw, "
          f"render busy {statistics.median(render_busy):.0f} ms/s (CPU {statistics.median(render_cpu):.0f} ms/s)"
          f"{extra} (settled median of the last {len(steady)} reports: "
          + ", ".join(f"{f:.1f}" for f in fps) + ")")
    return dict(fps=med_fps, draws=med_draws, us_per_draw=us,
                render_busy_ms_s=statistics.median(render_busy),
                render_cpu_ms_s=statistics.median(render_cpu),
                gpu_behind_pct=statistics.median(behind),
                gpu_active_pct=statistics.median(g[1] for g in gpu_rows[-10:]) if gpu_rows else None,
                gpu_active_ms=statistics.median(g[0] for g in gpu_rows[-10:]) if gpu_rows else None)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--no-reload", action="store_true", help="the game is already running")
    ap.add_argument("--settle", type=float, default=15, help="seconds after the save/warp before sampling (default 15)")
    ap.add_argument("--warp-wait", type=float, default=12, help="seconds after a warp before shader/settle checks (default 12)")
    ap.add_argument("--sample", type=float, default=50, help="seconds of [dk] samples per spot (default 50)")
    ap.add_argument("--stick-ms", default="905", help="right stick duration of scene_bench's entry recipe")
    ap.add_argument("--spots", default=",".join(str(s[0]) for s in SPOTS),
                    help="spots to visit: save and/or warp numbers (default save,3,6,12)")
    args = ap.parse_args()

    spots = [s.strip() for s in args.spots.split(",") if s.strip()]
    names = {str(k): v for k, v in SPOTS}

    if not args.no_reload:
        print("[bench2]", sb.dbg("reload").strip().splitlines()[-1])
    cur = sb.wait_live()
    if not cur:
        print("[bench2] the debug server never answered", file=sys.stderr)
        return 2
    print(f"[bench2] live: {cur.get('version')} stage={cur.get('stage')} frame={cur.get('frame')}")
    sb.run_steps(sb.RECIPE.format(stick=args.stick_ms))
    print("[bench2] waiting for the shader queue to drain")
    sb.wait_shaders()
    print(f"[bench2] settling {args.settle:.0f} s")
    time.sleep(args.settle)

    ok = True
    for w in spots:
        name = names.get(w, f"warp {w}" if w != "save" else "Outside grandma house")
        if w == "save":
            print(f"[bench2] save: {name}")
            time.sleep(args.settle)
        else:
            print(f"[bench2] warp {w}: {name}")
            warp_when_ready(w)
            time.sleep(args.warp_wait)
            sb.wait_shaders()
            time.sleep(args.settle)
        st = sb.info()
        print(f"[bench2] stage={st.get('stage')} frame={st.get('frame')}")
        rows, gpu_rows = sample(args.sample)
        res = report(rows, gpu_rows, f"{'save' if w == 'save' else 'warp ' + w} {name}")
        if not res:
            ok = False
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
