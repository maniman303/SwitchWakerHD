#!/usr/bin/env python3
"""How long the action prompt's state lasts, from a WWHD_PLAYCTX_LOG trace.

The port's play context log (settings.ini [dev]: WWHD_PLAYCTX_LOG=1, runtime/src/mods/
play_context.cpp) writes one "[playctx] step=... A=.. attn=.. proc=.." line per change, read at the
start of a logic step. So each line is exactly the do status the frame *before* it was drawn from, and
the next line is what a press in that step is judged against: a window that ends in A=0C ("Roll") was a
prompt the player could not use, because pressing after it rolls.

Background: docs/prompt-action-mismatch.md.

usage: playctx_windows.py [LOG]      (default: the newest log of the Eden/console save, else stdin)
"""

import glob
import os
import re
import sys

# do statuses that carry an action word (docs/prompt-action-mismatch.md section 2.1)
WORDS = {
    '01': 'Look', '02': 'Speak', '04': 'Pick Up', '05': 'Climb', '06': 'Let Go', '07': 'Back',
    '08': 'Put Away', '09': 'Drop', '0A': 'Check', '0B': 'Open', '0C': 'Roll', '0E': 'Throw',
    '0F': 'Crouch', '10': 'Sidle', '11': 'Grab', '12': 'Jump', '13': 'Stop', '14': 'Set Sail',
    '19': 'Next', '1B': 'Pick Up', '1C': 'Climb', '1D': 'Get Out', '20': 'Take', '21': 'Info',
    '23': 'Fly', '24': 'Call', '26': 'Read', '27': 'Cancel', '2C': 'Cruise', '36': 'Defend',
}
ACTION = {k for k in WORDS if k not in ('0C',)}  # every word except the roll itself


def newest_log():
    roots = [
        os.path.expandvars(r'%APPDATA%\eden\sdmc\switch\wwhd\logs'),
        os.path.expanduser('~/Library/Application Support/eden/sdmc/switch/wwhd/logs'),
    ]
    for root in roots:
        logs = glob.glob(os.path.join(root, '*.log'))
        if logs:
            return max(logs, key=os.path.getmtime)
    return None


def lines(path):
    f = open(path, encoding='utf-8', errors='replace') if path else sys.stdin
    with f:
        for ln in f:
            if '[playctx]' not in ln or 'A=' not in ln:
                continue
            g = lambda n: (re.search(n + r'=(\S+)', ln) or [None, '?'])[1]
            yield dict(step=int(g('step')), a=g('A'), attn=g('attn'), proc=g('proc'))


def main():
    path = sys.argv[1] if len(sys.argv) > 1 else newest_log()
    rows = list(lines(path))
    if not rows:
        sys.exit('no [playctx] lines (is WWHD_PLAYCTX_LOG=1 set and the game in play?)')

    runs = []
    for r in rows:
        if runs and runs[-1]['a'] == r['a']:
            runs[-1]['last'] = r['step']
        else:
            runs.append(dict(a=r['a'], first=r['step'], last=r['step']))

    buckets = {'1-2': [], '3-10': [], '11+': []}
    for i, r in enumerate(runs):
        if r['a'] not in ACTION:
            continue
        n = r['last'] - r['first'] + 1
        nxt = runs[i + 1]['a'] if i + 1 < len(runs) else '-'
        key = '1-2' if n <= 2 else ('3-10' if n <= 10 else '11+')
        buckets[key].append((r['first'], n, r['a'], nxt))

    print('%s\n%d logic steps, %d action-status windows\n' % (path, rows[-1]['step'] - rows[0]['step'],
                                                            sum(len(v) for v in buckets.values())))
    for key in ('1-2', '3-10', '11+'):
        items = buckets[key]
        rolls = sum(1 for x in items if x[3] == '0C')
        print('%-5s steps: %2d windows, %2d ended in Roll (0C)' % (key, len(items), rolls))
    print('\nwindows of 1-10 steps (a press a few steps later is judged against the next status):')
    for key in ('1-2', '3-10'):
        for step, n, a, nxt in buckets[key]:
            print('  step %-6d %-2d steps  A=%s %-8s -> next A=%s %s' % (
                step, n, a, WORDS.get(a, '?'), nxt, WORDS.get(nxt, '')))

    flash = [x for x in buckets['1-2'] if x[3] == '0C']
    print('\nverdict: %d of %d one-or-two-step action prompts were followed immediately by Roll'
          % (len(flash), len(buckets['1-2'])))


if __name__ == '__main__':
    main()
