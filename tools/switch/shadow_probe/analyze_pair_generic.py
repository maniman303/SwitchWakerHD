import os, sys, math, struct, array, collections
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from probe2_info import parse_meta
from probe_new import parse_states
from probe2_analyze import project, unproject, cam_basis, vsub, vdot, map_uv

path=sys.argv[1]; label=sys.argv[2]
magic,frames=parse_meta(path)
for f in frames:
    sts=parse_states(f['meta']['lines']); f['st']=next(s for s in sts if s.get('step')==f['step']-1)
    f['cam']=dict(near=f['st']['near'],far=f['st']['far'],fov=f['st']['fov'],aspect=f['st']['aspect'],eye=f['st']['eye'],center=f['st']['center'],up=f['st']['up'])
    f['maps']=[]
    for l in range(3):
        key=('218FC800',l)
        if key in f['surfs']:
            a=array.array('H'); a.frombytes(f['surfs'][key]['raw']); f['maps'].append(a)
        else:
            f['maps'].append(None)
print(label,'frames',[(f['frame'],f['step'],f['st']['step']) for f in frames])
for f in frames:
    s=f['st']; print(' state',s['step'],'eye',tuple(round(x,1) for x in s['eye']),'splits',tuple(round(x,1) for x in s['splits']))
# map compare aligned
for l,size in [(0,2048),(1,1024),(2,1024)]:
    A=frames[0]['maps'][l]; B=frames[1]['maps'][l]
    if A is None or B is None:
        print(' map L%d missing in probe (32 MiB capture block)'%l)
        continue
    ma=frames[0]['st']['m%d'%l]; mb=frames[1]['st']['m%d'%l]
    dx=round((mb[3]-ma[3])*size); dy=round((mb[7]-ma[7])*size); dz=round((mb[11]-ma[11])*65535)
    N=size; n=0;same=0;big=0;bgm=0;add=0;rem=0;sumd=0
    for y in range(1,N-1,2):
        yb=y+dy
        if not(0<=yb<N): continue
        for x in range(1,N-1,2):
            xb=x+dx
            if not(0<=xb<N): continue
            av=A[y*2048+x]; bv=B[yb*2048+xb]
            if av==65535 or bv==65535:
                if av!=bv: bgm+=1
                continue
            n+=1; d=(bv-dz)-av; ad=abs(d); sumd+=ad
            if ad==0: same+=1
            elif ad<=3: pass
            else:
                big+=1
                if d<0: add+=1
                else: rem+=1
    print(' map L%d shift %d,%d dz %d n %d same %d big %d add %d rem %d bgm %d mean %.2f'%(l,dx,dy,dz,n,same,big,add,rem,bgm,sumd/max(n,1)))
# fixed points
mask_keys=[('F42C2000',0),('F415B800',0),('F4241800',0)]
def sample_tex(surf,u,v):
    w=surf['iw'];h=surf['ih'];raw=surf['raw'];x=u*w-0.5;y=v*h-0.5
    x0=int(math.floor(x));y0=int(math.floor(y));fx=x-x0;fy=y-y0
    def g(ix,iy):
        ix=max(0,min(w-1,ix));iy=max(0,min(h-1,iy));return raw[(iy*w+ix)*4+1]/255.0
    return ((g(x0,y0)*(1-fx)+g(x0+1,y0)*fx)*(1-fy)+(g(x0,y0+1)*(1-fx)+g(x0+1,y0+1)*fx)*fy)*255.0
def depth_bilinear(f,sx,sy):
    d=f['surfs'][('F500E000',0)];w=d['iw'];h=d['ih'];raw=d['raw'];x=sx-0.5;y=sy-0.5
    x0=int(math.floor(x));y0=int(math.floor(y));fx=x-x0;fy=y-y0
    def g(ix,iy):
        ix=max(0,min(w-1,ix));iy=max(0,min(h-1,iy));return struct.unpack_from('<f',raw,(iy*w+ix)*4)[0]
    return ((g(x0,y0)*(1-fx)+g(x0+1,y0)*fx)*(1-fy)+(g(x0,y0+1)*(1-fx)+g(x0+1,y0+1)*fx)*fy)
def layer_for(st,cam,W):
    s,uu,fw=cam_basis(cam['eye'],cam['center'],cam['up']);vz=vdot(vsub(W,cam['eye']),fw);sp=st['splits']
    if vz<sp[1]: return 0
    if vz<sp[2]: return 1
    if vz<sp[3]: return 2
    return -1
def map_model(f,l,u,v,z):
    if not (0<=u<1 and 0<=v<1): return None
    N=2048 if l==0 else 1024; mp=f['maps'][l]
    if mp is None: return None
    w=2048
    x=u*N-0.5; y=v*N-0.5; x0=int(math.floor(x)); y0=int(math.floor(y)); fx=x-x0; fy=y-y0
    def g(ix,iy):
        ix=max(0,min(N-1,ix)); iy=max(0,min(N-1,iy)); return mp[iy*w+ix]
    md=((g(x0,y0)*(1-fx)+g(x0+1,y0)*fx)*(1-fy)+(g(x0,y0+1)*(1-fx)+g(x0+1,y0+1)*fx)*fy)/65535.0
    return md >= z-0.001
recs=[]
for j in range(0,720,4):
    for i in range(0,1280,4):
        sx=i+0.5;sy=j+0.5;d=struct.unpack_from('<f',frames[0]['surfs'][('F500E000',0)]['raw'],(j*1280+i)*4)[0]
        if d<=0 or d>=0.999999: continue
        W=unproject(frames[0]['cam'],sx/1280,sy/720,d)
        pr=project(frames[1]['cam'],W)
        if not pr: continue
        sxi,syi,z=pr
        if not(1<=sxi<1279 and 1<=syi<719): continue
        di=depth_bilinear(frames[1],sxi,syi)
        Wi=unproject(frames[1]['cam'],sxi/1280,syi/720,di)
        if math.dist(W,Wi)>max(0.25,z*0.0005): continue
        scr=[(sx,sy),(sxi,syi)]
        vals={};layers=[];maps=[]
        for fi in [0,1]:
            st=frames[fi]['st']; l=layer_for(st,frames[fi]['cam'],W); layers.append(l)
            vals[fi]={k:sample_tex(frames[fi]['surfs'][k],scr[fi][0]/1280,scr[fi][1]/720) for k in mask_keys}
            if l>=0:
                u,v,mz=map_uv(st['m%d'%l],W); maps.append(map_model(frames[fi],l,u,v,mz))
            else: maps.append(None)
        recs.append((W,layers,vals,maps))
print(' fixed pts',len(recs),'layer patterns',collections.Counter(tuple(r[1]) for r in recs))
for key in mask_keys:
    for lim in [None,0,1,2]:
        arr=[r for r in recs if lim is None or r[1][0]==lim]
        if not arr: continue
        for edge in [False,True]:
            sub=[r for r in arr if (not edge or (3<max(r[2][0][key],r[2][1][key]) and min(r[2][0][key],r[2][1][key])<252))]
            if not sub: continue
            d=[abs(r[2][1][key]-r[2][0][key]) for r in sub]
            print('  mask',key,'lim',lim,'edge',edge,'n',len(sub),'mean %.2f max %.1f >3 %d'%(sum(d)/len(d),max(d),sum(1 for v in d if v>3)))
    flips=[r for r in recs if (r[2][0][key]>127)!=(r[2][1][key]>127)]
    mapf=[r for r in recs if r[3][0] is not None and r[3][1] is not None and r[3][0]!=r[3][1]]
    print('  flip',key,'signflips',len(flips),'mapflips',len(mapf),'layerpat',collections.Counter((r[1][0],r[1][1]) for r in flips))
    if flips:
        bins=collections.Counter((int(r[0][0]//100),int(r[0][2]//100)) for r in flips)
        print('   top bins',bins.most_common(10))
