import os, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from probe2_info import parse_meta

def parse_states(lines):
    states = {}
    for s in lines:
        p = s.split()
        if not p: continue
        tag = p[0]
        if tag == 'STATE':
            si = int(p[1]); d = {}
            for tok in p[2:]:
                k, v = tok.split('=')
                if k == 'layer': d[k] = int(v, 16)
                elif k in ('step', 'pass', 'valid', 'mapPx', 'basePx', 'nearPx'): d[k] = int(v)
                else: d[k] = int(v)
            states[si] = d
        elif tag == 'CAM':
            si = int(p[1]); d = states.setdefault(si, {})
            for tok in p[2:]:
                k, v = tok.split('=')
                if ',' in v: d[k] = tuple(float.fromhex(x) for x in v.split(','))
                else: d[k] = float.fromhex(v)
        elif tag == 'SPLITS':
            si = int(p[1]); states.setdefault(si, {})['splits'] = tuple(float.fromhex(x) for x in p[2].split(','))
        elif tag == 'FADES':
            si = int(p[1]); states.setdefault(si, {})['fades'] = tuple(float.fromhex(x) for x in p[2].split(','))
        elif tag == 'SMAT':
            si = int(p[1]); layer = int(p[2]); states.setdefault(si, {})['m%d' % layer] = tuple(float.fromhex(x) for x in p[3].split(','))
    return [states[k] for k in sorted(states)]

def load_new(path):
    magic, frames = parse_meta(path)
    for f in frames:
        f['states'] = parse_states(f['meta']['lines'])
    return frames

if __name__ == '__main__':
    path = sys.argv[1] if len(sys.argv) > 1 else 'build/new_base.bin'
    frames = load_new(path)
    for fi, f in enumerate(frames):
        print('FRAME', fi, 'frame', f['frame'], 'capstep', f['step'], 'pass', f['pass'], 'states', len(f['states']))
        for si, st in enumerate(f['states'][:4]):
            print('  st%d step=%s pass=%s eye=%s' % (si, st.get('step'), st.get('pass'), st.get('eye')))
