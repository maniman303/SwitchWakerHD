#!/usr/bin/env python3
"""One measured scene run on the console: reload, run the entry recipe, sample the frame rate.

The recipe is the fixed sequence that enters the Outset Quest Log and turns the camera a little to the right
(`wait 20` = seconds after the debug server answers):

    wait 20 | press A | wait 5 | press DOWN | wait 5 | press A | wait 5 | press A | wait 10 | stick R 0.5 0 300

    tools/switch/scene_bench.py run                 # the recipe, then 30 s of samples
    tools/switch/scene_bench.py run --profile       # + a 12 s profile of the game thread
    tools/switch/scene_bench.py steps "wait 20,press A,wait 5,press DOWN,wait 5,press A,wait 5,press A,wait 10,stick R 0.5 0 300"
    tools/switch/scene_bench.py state               # what the console shows now

Two builds are compared by running the same command before and after a change: the recipe puts the game at the same
save point with the same camera steps, so fps/draws are comparable (the free scene drifted by hundreds of draws
between restarts, which made earlier comparisons ambiguous).
"""
import argparse
import re
import statistics
import subprocess
import sys
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
PY = sys.executable
DEBUG = ROOT / "tools" / "switch" / "wwhd_debug.py"

RECIPE = "wait 20,press A,wait 5,press DOWN,wait 5,press A,wait 5,press A,wait 10,stick R 0.5 0 {stick}"


def dbg(*args, timeout=180):
    p = subprocess.run([PY, str(DEBUG), *args], capture_output=True, text=True, timeout=timeout)
    return (p.stdout or "") + (p.stderr or "")


def info():
    text = dbg("info")
    out = {}
    for key in ("version", "stage", "frame"):
        m = re.search(rf"^{key}\s+(\S+)", text, re.MULTILINE)
        if m:
            out[key] = m.group(1)
    return out


def wait_live(limit_s=180):
    """until the debug server answers (the game is up; the recipe's waits are relative to this)"""
    start = time.time()
    while time.time() - start < limit_s:
        s = info()
        if s.get("stage"):
            return s
        time.sleep(1)
    return {}


def run_steps(steps):
    for step in [s.strip() for s in steps.split(",") if s.strip()]:
        parts = step.split()
        cmd = parts[0].lower()
        if cmd == "wait":
            print(f"[bench] wait {parts[1]} s")
            time.sleep(float(parts[1]))
        elif cmd == "press":
            print(f"[bench] press {parts[1]}")
            dbg("press", parts[1], parts[2] if len(parts) > 2 else "200")
        elif cmd == "stick":
            print(f"[bench] stick {parts[1:]}")
            dbg("stick", *parts[1:])
        elif cmd == "release":
            dbg("release")
        else:
            print(f"[bench] unknown step {step!r}", file=sys.stderr)


def wait_shaders(limit_s=180):
    """until the last [dk] shaders line says nothing is queued or pending (the first pass translates, which drops the fps)"""
    tmp = ROOT / "build" / "bench_shaders.log"
    start = time.time()
    while time.time() - start < limit_s:
        dbg("lastlog", str(tmp))
        try:
            text = tmp.read_text(errors="replace")
        except OSError:
            text = ""
        lines = [l for l in text.splitlines() if "shaders:" in l]
        if lines:
            m = re.search(r"(\d+) queued.*?(\d+) pending now", lines[-1])
            if m and m.group(1) == "0" and m.group(2) == "0":
                return True
        time.sleep(3)
    print("[bench] shader queue did not drain", file=sys.stderr)
    return False


def sample(seconds):
    """the [dk] lines that appear during `seconds` (each is a 5 s report; only new ones are counted)"""
    rows = []
    start = time.time()
    tmp = ROOT / "build" / "bench_lastlog.log"
    prev_last = None
    while time.time() - start < seconds:
        dbg("lastlog", str(tmp))
        try:
            text = tmp.read_text(errors="replace")
        except OSError:
            text = ""
        found = [(float(m.group(1)), int(m.group(2)))
                 for m in re.finditer(r"\[dk\] ([\d.]+) fps; GX2 per frame: (\d+) draws", text)]
        if not found:
            time.sleep(1)
            continue
        # everything after the line we saw last time (the log keeps the tail, so lines can scroll off)
        start_at = 0
        if prev_last is not None:
            for i in range(len(found) - 1, -1, -1):
                if found[i] == prev_last:
                    start_at = i + 1
                    break
        rows.extend(found[start_at:])
        prev_last = found[-1]
        time.sleep(1)
    return rows


def report(rows, label):
    if not rows:
        print(f"[bench] {label}: no [dk] line seen")
        return None
    steady = rows[-10:]  # the settled state only: the first reports are shader translation, not the scene
    fps = [r[0] for r in steady]
    draws = [r[1] for r in steady]
    med_fps = statistics.median(fps)
    med_draws = statistics.median(draws)
    us = 1e6 / (med_fps * med_draws) if med_fps and med_draws else 0.0
    print(f"[bench] {label}: {med_fps:.2f} fps at {med_draws:.0f} draws, {us:.3f} us/draw "
          f"(settled median of the last {len(steady)} reports: " + ", ".join(f"{f:.1f}" for f in fps) + ")")
    return dict(fps=med_fps, draws=med_draws, us_per_draw=us)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)

    st = sub.add_parser("state", help="what the console shows now")
    st.add_argument("--wait", type=float, default=0)

    stp = sub.add_parser("steps", help="just run a recipe (no reload, no sampling)")
    stp.add_argument("recipe", nargs="?", default=RECIPE)

    run = sub.add_parser("run", help="reload, run the recipe, sample")
    run.add_argument("--steps", default=RECIPE, help="the entry recipe, comma separated")
    run.add_argument("--stick-ms", default="905", help="right stick duration of the entry recipe")
    run.add_argument("--settle", type=float, default=15, help="seconds after the recipe before sampling")
    run.add_argument("--sample", type=float, default=30, help="seconds of [dk] samples")
    run.add_argument("--no-reload", action="store_true", help="the game is already running")
    run.add_argument("--profile", action="store_true", help="a 12 s profile of the game thread afterwards")
    run.add_argument("--cmd", action="append", default=[], help="debug-server command to send before the recipe (repeatable)")
    run.add_argument("--label", default="scene")

    args = ap.parse_args()
    if args.cmd == "state":
        if args.wait:
            time.sleep(args.wait)
        print(dbg("info").strip())
        return 0
    if args.cmd == "steps":
        run_steps(args.recipe)
        return 0

    if not args.no_reload:
        print("[bench]", dbg("reload").strip().splitlines()[-1])
    cur = wait_live()
    if not cur:
        print("[bench] the debug server never answered", file=sys.stderr)
        return 2
    print(f"[bench] live: {cur.get('version')} stage={cur.get('stage')} frame={cur.get('frame')}")
    for cmd in args.cmd:
        parts = cmd.split()
        print("[bench] cmd", cmd)
        dbg("raw", *parts, timeout=60)
    run_steps(args.steps.format(stick=args.stick_ms))
    print("[bench] waiting for the shader queue to drain")
    wait_shaders()
    print(f"[bench] settling {args.settle:.0f} s")
    time.sleep(args.settle)
    after = info()
    print(f"[bench] stage={after.get('stage')} frame={after.get('frame')}")
    result = report(sample(args.sample), args.label)
    log = dbg("lastlog")
    for line in log.splitlines()[-400:]:
        if "MEM2 write-backs" in line:
            print("[mem]", line.strip())
            break
    if args.profile:
        print("[bench] profiling 12 s")
        before = dbg("raw", "logtext")
        old = set(re.findall(r"\[profile\] logs/(prof_[0-9]+\.samples):", before))
        dbg("raw", "profile", "12")
        remote = None
        deadline = time.time() + 45
        while time.time() < deadline:
            time.sleep(2)
            text = dbg("raw", "logtext")
            new = [m for m in re.findall(r"\[profile\] logs/(prof_[0-9]+\.samples):", text) if m not in old]
            if new:
                remote = new[-1]
                break
        if remote:
            local = ROOT / "build" / f"bench_{args.label}.samples"
            dbg("get", f"logs/{remote}", str(local), timeout=300)
            print(subprocess.run([PY, str(ROOT / "tools" / "switch" / "main_profile.py"), str(local),
                                  "--thread", "game", "--top", "12",
                                  "--elf", str(ROOT / "build" / "switch-dk" / "wwhd.elf")],
                                 capture_output=True, text=True).stdout)
        else:
            print("[bench] profile output not found in the log", file=sys.stderr)
    return 0 if result else 1


if __name__ == "__main__":
    sys.exit(main())
