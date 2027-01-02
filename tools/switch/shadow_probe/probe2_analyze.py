import os, sys, math, struct
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from probe2_info import parse_meta, parse_state_lines

def vsub(a,b): return tuple(x-y for x,y in zip(a,b))
def vadd(a,b): return tuple(x+y for x,y in zip(a,b))
def vmul(a,s): return tuple(x*s for x in a)
def vdot(a,b): return sum(x*y for x,y in zip(a,b))
def vcross(a,b): return (a[1]*b[2]-a[2]*b[1], a[2]*b[0]-a[0]*b[2], a[0]*b[1]-a[1]*b[0])
def vnorm(a):
    l=math.sqrt(vdot(a,a)); return tuple(x/l for x in a)
def cam_basis(eye, center, up):
    f=vnorm(vsub(center,eye)); s=vnorm(vcross(f,up)); u=vcross(s,f); return s,u,f
def project(cam, P):
    eye=cam['eye']; center=cam['center']; up=cam['up']
    s,uu,f=cam_basis(eye,center,up)
    d=vsub(P,eye); x=vdot(d,s); y=vdot(d,uu); z=vdot(d,f)
    if z<=1e-6: return None
    t=math.tan(math.radians(cam['fov'])*0.5)
    nx=x/(z*cam['aspect']*t); ny=y/(z*t)
    return (0.5+0.5*nx)*1280.0, (1-(0.5+0.5*ny))*720.0, z
def unproject(cam, u, v, depth):
    eye=cam['eye']; center=cam['center']; up=cam['up']; near=cam['near']; far=cam['far']
    s,uu,f=cam_basis(eye,center,up)
    t=math.tan(math.radians(cam['fov'])*0.5)
    nx=(2*u-1)*cam['aspect']*t; ny=(1-2*v)*t
    zndc=2*depth-1; denom=(far+near)-zndc*(far-near)
    Z=2*far*near/denom if abs(denom)>1e-9 else 0
    return vadd(eye, vadd(vmul(s,nx*Z), vadd(vmul(uu,ny*Z), vmul(f,Z))))

def load_probe(path):
    magic, frames = parse_meta(path)
    for f in frames:
        st = parse_state_lines(f['meta']['lines'])
        f['state'] = st
    return frames

def map_uv(m, P):
    x,y,z=P
    return (m[0]*x+m[1]*y+m[2]*z+m[3], m[4]*x+m[5]*y+m[6]*z+m[7], m[8]*x+m[9]*y+m[10]*z+m[11])

def mask_bilinear(surf, mx, my):
    w=surf['iw']; h=surf['ih']; raw=surf['raw']
    x=mx-0.5; y=my-0.5; x0=int(math.floor(x)); y0=int(math.floor(y)); fx=x-x0; fy=y-y0
    def g(ix,iy):
        ix=max(0,min(w-1,ix)); iy=max(0,min(h-1,iy)); return raw[(iy*w+ix)*4+1]
    return ((g(x0,y0)*(1-fx)+g(x0+1,y0)*fx)*(1-fy)+(g(x0,y0+1)*(1-fx)+g(x0+1,y0+1)*fx)*fy)

def map_depth_at(surf, layer_img_w, u, v):
    # D16 stored in raw image w x h, content occupies [0, layer_img_w) in both axes
    w = surf['iw']; h = surf['ih']; raw = surf['raw']
    x = u * layer_img_w
    y = v * layer_img_w
    ix = max(0, min(layer_img_w-1, int(math.floor(x))))
    iy = max(0, min(layer_img_w-1, int(math.floor(y))))
    # row stride is full image width w
    val = raw[(iy * w + ix) * 2] | (raw[(iy * w + ix) * 2 + 1] << 8)
    return val

if __name__ == '__main__':
    frames = load_probe(sys.argv[1] if len(sys.argv)>1 else 'build/shadowprobe2.bin')
    print('frames', len(frames))
    # check Link projection and ground points
    Link=(-193706.0625,500.0,316878.625)
    for i,f in enumerate(frames):
        cam=f['state']; print('frame',i,'step',f['step'],'eye',cam['eye'],'Link screen',project(cam,Link))
    # collect ground points via depth buffer using camera, verify y=500
    pts=[]
    # use fixed grid around Link and accept if depth unprojects to y~500
    for gi in range(-60,61,2):
        for gj in range(-60,61,2):
            P=(-193700+gi*2.0,500.0,316850+gj*2.0)
            ok=True
            vis=[]
            for i,f in enumerate(frames):
                cam=f['state']; pr=project(cam,P)
                if not pr: ok=False; break
                sx,sy,z=pr
                if not (1<=sx<1278 and 1<=sy<718): ok=False; break
                dep=f['surfs'][('F500E000',0)]
                dw=dep['iw']; dh=dep['ih']
                di=(int(sy)*dw+int(sx))*4
                raw=dep['raw']
                d=struct.unpack_from('<f', raw, di)[0]
                W=unproject(cam, sx/1280.0, sy/720.0, d)
                if abs(W[0]-P[0])>4 or abs(W[2]-P[2])>4:  # ray hits ground at P? no, W should equal P only if P on visible surface
                    # Actually W is surface point under pixel; compare y
                    pass
                if abs(W[1]-500.0)>1.0: ok=False; break
                vis.append((i,sx,sy,d,W))
            if ok: pts.append((P,vis))
    print('ground points', len(pts))
    # report map depth and primary/final mask at some edge and lit points
    test_pts=[(-193660.0,316974.0),(-193660.0,316978.0),(-193680.0,316958.0),(-193700.0,316850.0)]
    for tp in test_pts:
        P=(tp[0],500.0,tp[1])
        print('P',P)
        for i,f in enumerate(frames):
            cam=f['state']; pr=project(cam,P)
            if not pr: continue
            sx,sy,z=pr
            dep=f['surfs'][('F500E000',0)]
            d=struct.unpack_from('<f',dep['raw'],(int(sy)*dep['iw']+int(sx))*4)[0]
            W=unproject(cam,sx/1280.0,sy/720.0,d)
            u,v,w=map_uv(f['state']['m1'],W)
            surf1=f['surfs'][('218FC800',1)]
            depthv=map_depth_at(surf1,1024,u,v)
            prim=f['surfs'][('F415B800',0)]
            fin=f['surfs'][('F4241800',0)]
            pm=mask_bilinear(prim,sx/2.0,sy/2.0)
            fm=mask_bilinear(fin,sx/2.0,sy/2.0)
            print('  f%d scr %.2f,%.2f W=(%.3f,%.3f,%.3f) uv=(%.6f,%.6f) z=%.6f mapD=%d (%.6f) maskP=%.1f maskF=%.1f' % (
                i,sx,sy,W[0],W[1],W[2],u,v,w,depthv,depthv/65535.0,pm,fm))
