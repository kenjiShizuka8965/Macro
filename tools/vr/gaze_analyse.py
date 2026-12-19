#!/usr/bin/env python3
"""Offline gaze filter tuning on vr_lab gaze-test CSVs: python3 tools/vr/gaze_analyse.py FILE.csv ...

Scores raw samples, 1-euro settings and constant-velocity Kalman settings (the GazeKalman model) with the same
metrics as core/vr/GazeTest (stare jitter s2s / sd, accuracy, pursuit error, median snap latency), averaged over the files."""
import sys
import csv,glob,math,statistics as st
def load(f):
    R=[]
    for r in csv.DictReader(open(f)):
        g=lambda k:float(r[k])
        o=(g('origin_x'),g('origin_y'),g('origin_z')); t=(g('target_x'),g('target_y'),g('target_z'))
        d=(t[0]-o[0],t[1]-o[1],t[2]-o[2]); n=math.sqrt(sum(x*x for x in d)); d=tuple(x/n for x in d)
        R.append(dict(t=g('time'),ph=int(r['phase']),raw=(g('raw_x'),g('raw_y'),g('raw_z')),tgt=d,org=o,T=t))
    return R
def ang(a,b):
    c=max(-1,min(1,sum(x*y for x,y in zip(a,b)))); return math.degrees(math.acos(c))
def norm(v):
    n=math.sqrt(sum(x*x for x in v)); return tuple(x/n for x in v)
class OE:
    def __init__(s,mc,beta,dc=1.0): s.mc,s.beta,s.dc=mc,beta,dc; s.x=None
    def a(s,c,dt): r=1/(2*math.pi*c); return 1/(1+r/dt)
    def f(s,x,t):
        if s.x is None: s.x=x; s.dx=(0,0,0); s.t=t; return x
        dt=max(t-s.t,1e-4); s.t=t
        dx=tuple((xi-pi)/dt for xi,pi in zip(x,s.x)); ad=s.a(s.dc,dt)
        s.dx=tuple(ad*d+(1-ad)*p for d,p in zip(dx,s.dx)); sp=math.sqrt(sum(d*d for d in s.dx))
        c=s.mc+s.beta*sp; a=s.a(c,dt); s.x=norm(tuple(a*xi+(1-a)*pi for xi,pi in zip(x,s.x))); return s.x
def score(R,filt):
    out=[]
    for r in R: out.append(filt(r['raw'],r['t']) if filt else r['raw'])
    # stare: 4..11 and 12..16
    s2s=[];sd=[];acc=[]
    for a,b in ((4,11),(12,16)):
        idx=[i for i,r in enumerate(R) if a<=r['t']<b]
        if len(idx)<3: continue
        m=norm(tuple(sum(out[i][k] for i in idx) for k in range(3)))
        sd+= [ang(out[i],m)**2 for i in idx]
        s2s+=[ang(out[i],out[j])**2 for i,j in zip(idx,idx[1:])]
        acc+=[ang(out[i],R[i]['tgt']) for i in idx]
    # pursuit error  (t>=35 .. 56) at lag 0
    pe=[ang(out[i],R[i]['tgt']) for i,r in enumerate(R) if 35<=r['t']<56]
    # snap latency: per jump
    lat=[]
    for j in range(12):
        t0=16+j*1.5; inside=None; land=None
        for i,r in enumerate(R):
            if not(t0<=r['t']<t0+1.5): continue
            e=ang(out[i],R[i]['tgt'])
            if e<3:
                if inside is None: inside=r['t']
                if land is None and r['t']-inside>=0.08: land=inside
            else: inside=None
        if land is not None: lat.append((land-t0)*1000)
    return dict(s2s=math.sqrt(st.mean(s2s)),sd=math.sqrt(st.mean(sd)),acc=st.mean(acc),pur=st.mean(pe),snap=st.median(lat) if lat else 0,n=len(lat))
files=sys.argv[1:] or sorted(glob.glob('*.csv'))
data=[load(f) for f in files]
print('raw:')
for f,R in zip(files,data): print(' ',f[-10:-4],{k:round(v,3) for k,v in score(R,None).items()})
best=[]
for mc in (0.3,0.7,1.5,3.0):
  for beta in (0.05,0.2,0.7,2.0,5.0):
    agg={}
    for R in data:
        o=OE(mc,beta); s=score(R,o.f)
        for k,v in s.items(): agg[k]=agg.get(k,0)+v/len(data)
    best.append((mc,beta,agg))
for mc,beta,a in best: print('oe mc %.1f beta %.2f'%(mc,beta),{k:round(v,3) for k,v in a.items()})

class KF:
    """Constant-velocity Kalman per axis (yaw / pitch, degrees), innovation gate resets on saccades."""
    def __init__(s,q,r,gate,vdecay=0.0): s.q,s.r,s.gate,s.vd=q,r,gate,vdecay; s.st=None
    def f(s,x,t):
        yaw=math.degrees(math.atan2(x[0],-x[2])); pit=math.degrees(math.asin(max(-1,min(1,x[1]))))
        z=(yaw,pit)
        if s.st is None:
            s.st=[[z[i],0.0,[[s.r*s.r,0],[0,400.0]]] for i in range(2)]; s.t=t; return x
        dt=max(t-s.t,1e-4); s.t=t
        out=[];reset=False
        for i in range(2):
            p,v,P=s.st[i]
            v*= (1.0 - s.vd)
            p=p+v*dt
            q=s.q
            P=[[P[0][0]+dt*(P[1][0]+P[0][1])+dt*dt*P[1][1]+q*dt**4/4, P[0][1]+dt*P[1][1]+q*dt**3/2],
               [P[1][0]+dt*P[1][1]+q*dt**3/2, P[1][1]+q*dt*dt]]
            y=z[i]-p; S=P[0][0]+s.r*s.r
            if abs(y)>s.gate*math.sqrt(S): reset=True
            s.st[i]=[p,v,P,y,S]
        if reset:
            for i in range(2): s.st[i]=[z[i],0.0,[[s.r*s.r,0],[0,400.0]]]
            out=z
        else:
            for i in range(2):
                p,v,P,y,S=s.st[i]
                K0=P[0][0]/S;K1=P[1][0]/S
                p+=K0*y; v+=K1*y
                P=[[(1-K0)*P[0][0],(1-K0)*P[0][1]],[P[1][0]-K1*P[0][0],P[1][1]-K1*P[0][1]]]
                s.st[i]=[p,v,P]; out.append(p)
        yw,pt=math.radians(out[0]),math.radians(out[1])
        return (math.sin(yw)*math.cos(pt),math.sin(pt),-math.cos(yw)*math.cos(pt))
print('kalman:')
for q in (200,1000,5000,20000):
  for gate in (3,4,6):
    agg={}
    for R in data:
        k=KF(q,0.45,gate); s=score(R,k.f)
        for kk,v in s.items(): agg[kk]=agg.get(kk,0)+v/len(data)
    print(' q %5d gate %d'%(q,gate),{k:round(v,3) for k,v in agg.items()})
print('kalman2:')
for q in (20,100,300):
  for gate in (6,8,10):
    for r in (0.3,0.45,0.7):
      agg={}
      for R in data:
        k=KF(q,r,gate); s=score(R,k.f)
        for kk,v in s.items(): agg[kk]=agg.get(kk,0)+v/len(data)
      print(' q %4d gate %2d r %.2f'%(q,gate,r),{k:round(v,3) for k,v in agg.items()})
class KF3:
    def __init__(s,q,r,gate): s.q,s.r,s.gate=q*(math.pi/180)**2,r*math.pi/180,gate; s.st=None
    def f(s,x,t):
        if s.st is None: s.st=[[x[i],0.0,[[s.r**2,0],[0,1.0]]] for i in range(3)]; s.t=t; return x
        dt=max(t-s.t,1e-4); s.t=t; reset=False; pred=[]
        for i in range(3):
            p,v,P=s.st[i]; p+=v*dt; q=s.q
            P=[[P[0][0]+dt*(P[1][0]+P[0][1])+dt*dt*P[1][1]+q*dt**4/4, P[0][1]+dt*P[1][1]+q*dt**3/2],[P[1][0]+dt*P[1][1]+q*dt**3/2, P[1][1]+q*dt*dt]]
            y=x[i]-p;S=P[0][0]+s.r**2
            if abs(y)>s.gate*math.sqrt(S): reset=True
            pred.append((p,v,P,y,S))
        if reset:
            s.st=[[x[i],0.0,[[s.r**2,0],[0,1.0]]] for i in range(3)]; return x
        out=[]
        for i,(p,v,P,y,S) in enumerate(pred):
            K0=P[0][0]/S;K1=P[1][0]/S;p+=K0*y;v+=K1*y
            P=[[(1-K0)*P[0][0],(1-K0)*P[0][1]],[P[1][0]-K1*P[0][0],P[1][1]-K1*P[0][1]]]
            s.st[i]=[p,v,P];out.append(p)
        return norm(out)
print('kf3 discrete:')
for q,gate,r in ((300,6,0.7),(100,8,0.45),(1000,6,0.7),(3000,6,0.7),(1000,8,0.6)):
    agg={}
    for R in data:
        k=KF3(q,r,gate); s=score(R,k.f)
        for kk,v in s.items(): agg[kk]=agg.get(kk,0)+v/len(data)
    print(' q %4d gate %d r %.2f'%(q,gate,r),{k:round(v,3) for k,v in agg.items()})
