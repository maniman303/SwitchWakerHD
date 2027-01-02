import re, struct, sys

def parse_meta(path):
    f = open(path, 'rb')
    magic = f.readline().decode().strip()
    frames = []
    pos = f.tell()
    while True:
        line = f.readline()
        if not line: break
        s = line.decode().strip()
        if s.startswith('FRAME '):
            cur = {'surfs': {}, 'meta': {}}
            p = s.split(); cur['frame'] = int(p[1]); cur['step'] = int(p[2]); cur['pass'] = int(p[3]); cur['t'] = float(p[4])
            frames.append(cur)
            continue
        if s.startswith('ENDFRAME'):
            continue
        if s.startswith('SURF '):
            p = s.split()
            # SURF kind addr gw gh iw ih fmt imgfmt bytes [layer]
            addr = p[2]; gw = int(p[3]); gh = int(p[4]); iw = int(p[5]); ih = int(p[6]); fmt = p[7]; imgfmt = int(p[8]); nbytes = int(p[9])
            layer = int(p[10]) if len(p) > 10 else 0
            raw = f.read(nbytes)
            key = (addr, layer)
            cur['surfs'][key] = dict(kind=p[1], addr=addr, gw=gw, gh=gh, iw=iw, ih=ih, fmt=fmt, imgfmt=imgfmt, raw=raw, layer=layer)
            continue
        # metadata lines
        cur['meta'].setdefault('lines', []).append(s)
    return magic, frames

def parse_state_lines(lines):
    out = {}
    for s in lines:
        if s.startswith('STATE '):
            for tok in s.split()[1:]:
                k, v = tok.split('=')
                out[k] = int(v, 16) if k == 'layer' else int(v)
        elif s.startswith('CAM '):
            for tok in s.split()[1:]:
                k, v = tok.split('=')
                if ',' in v:
                    out[k] = tuple(float.fromhex(x) for x in v.split(','))
                else:
                    out[k] = float.fromhex(v)
        elif s.startswith('SPLITS '):
            out['splits'] = tuple(float.fromhex(x) for x in s.split()[1].split(','))
        elif s.startswith('FADES '):
            out['fades'] = tuple(float.fromhex(x) for x in s.split()[1].split(','))
        elif s.startswith('SMAT '):
            p = s.split()
            out['m%s' % p[1]] = tuple(float.fromhex(x) for x in p[2].split(','))
    return out

if __name__ == '__main__':
    path = sys.argv[1] if len(sys.argv) > 1 else 'build/shadowprobe2.bin'
    magic, frames = parse_meta(path)
    print(magic, 'frames', len(frames))
    for f in frames:
        st = parse_state_lines(f['meta']['lines'])
        print('FRAME', f['frame'], 'step', f['step'], 'pass', f['pass'], 't', f['t'])
        print('  state valid', st.get('valid'), 'layer', hex(st.get('layer', 0)), 'step', st.get('step'), 'pass', st.get('pass'))
        print('  cam eye', st.get('eye'), 'center', st.get('center'), 'up', st.get('up'))
        print('  splits', st.get('splits'), 'fades', st.get('fades'))
        for k in ('m0', 'm1', 'm2'):
            print('  ', k, st.get(k))
        for key, s in f['surfs'].items():
            print('  surf', key, s['kind'], '%dx%d' % (s['gw'], s['gh']), 'img %dx%d' % (s['iw'], s['ih']), 'fmt', s['fmt'], 'imgfmt', s['imgfmt'], 'bytes', len(s['raw']))
