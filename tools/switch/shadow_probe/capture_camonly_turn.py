#!/usr/bin/env python3
"""Capture a fixed camera-turn shadowprobe on the console (the deterministic A/B capture).

Loads the Outset bench state, settles 8 s, holds the right stick for 0.35 s and captures two
consecutive frames with `shadowprobe capture 2 1`. Run from the repo root or anywhere; writes
build/probe_camonly_<tag>.bin and leaves the console with the stick released and diagnostics off.

  tools/switch/shadow_probe/capture_camonly_turn.py TAG [shadowdiag-name] [--wind 0|1]
    TAG              probe filename suffix (required)
    shadowdiag-name  e.g. normal, noblur, nofootprint, biasconst, nocrossfade (optional)
    --wind 0|1       default 1: the temporary "Disable wind" diagnostic on (frozen foliage)
"""
import argparse
import os
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
TOOLS = os.path.dirname(HERE)
ROOT = os.path.dirname(os.path.dirname(TOOLS))
sys.path.insert(0, TOOLS)
from wwhd_debug import Conn, default_host  # noqa: E402

DIAGS = ['normal', 'noblur', 'nofootprint', 'biasconst', 'nocrossfade']


def main():
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('tag')
    ap.add_argument('diag', nargs='?', default='')
    ap.add_argument('--wind', choices=('0', '1'), default='1')
    ap.add_argument('--host', default=default_host())
    ap.add_argument('--port', type=int, default=6543)
    ap.add_argument('--settle', type=float, default=8.0)
    a = ap.parse_args()

    os.makedirs(os.path.join(ROOT, 'build'), exist_ok=True)
    c = Conn(a.host, a.port, timeout=120)
    try:
        for name in DIAGS:
            c.command('shadowdiag', name, '0')
        if a.diag:
            c.command('shadowdiag', a.diag, '1')
        c.command('wind', a.wind)
        c.command('stick', 'R', '0', '0')
        time.sleep(0.5)
        c.command('bench', 'load', 'outset_flicker_clean')
        time.sleep(a.settle)
        c.command('stick', 'R', '-0.8', '-0.2')
        time.sleep(0.35)
        print(c.command('shadowprobe', 'capture', '2', '1').decode().strip())
        time.sleep(0.15)
        c.command('stick', 'R', '0', '0')
        time.sleep(0.5)
        data = c.command('get', 'shadowprobe.bin')
        path = os.path.join(ROOT, 'build', 'probe_camonly_' + a.tag + '.bin')
        with open(path, 'wb') as f:
            f.write(data)
        print('fetched', a.tag, len(data), '->', path)
    finally:
        for name in DIAGS:
            c.command('shadowdiag', name, '0')
        c.close()


if __name__ == '__main__':
    main()
