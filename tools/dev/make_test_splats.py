import struct, math, random
random.seed(1)
N=20000
props=["x","y","z","nx","ny","nz","f_dc_0","f_dc_1","f_dc_2"]+[f"f_rest_{i}" for i in range(9)]+["opacity","scale_0","scale_1","scale_2","rot_0","rot_1","rot_2","rot_3"]
hdr="ply\nformat binary_little_endian 1.0\nelement vertex %d\n"%N+"".join("property float %s\n"%p for p in props)+"end_header\n"
C0=0.28209479177387814
out=bytearray(hdr.encode())
for i in range(N):
    u=random.uniform(-1,1); t=random.uniform(0,2*math.pi); r=math.sqrt(1-u*u)
    x,y,z=r*math.cos(t),u,r*math.sin(t)
    col=[(x+1)/2,(-y+1)/2,(z+1)/2]
    dc=[(c-0.5)/C0 for c in col]
    rest=[0.0]*9
    rest[0*3+1]=0.6  # R channel, coefficient 1 (z): view-dependent red
    v=[x,y,z,0,0,0]+dc+rest+[3.0, math.log(0.03),math.log(0.03),math.log(0.01), 1,0,0,0]
    out+=struct.pack("<%df"%len(v),*v)
open("/tmp/splat/sphere.ply","wb").write(out)
# .splat version (no SH)
o=bytearray()
for i in range(N):
    u=random.uniform(-1,1); t=random.uniform(0,2*math.pi); r=math.sqrt(1-u*u)
    x,y,z=r*math.cos(t),u,r*math.sin(t)
    o+=struct.pack("<6f",x,y,z,0.03,0.03,0.03)+bytes([int((x+1)*127),int((-y+1)*127),int((z+1)*127),240,255,128,128,128])
open("/tmp/splat/sphere.splat","wb").write(o)
# .spz version 3 (Niantic; gzip), same splats as the .splat: compare the two renders
import gzip
pts=[struct.unpack_from("<3f",o,i*32) for i in range(N)]
cols=[o[i*32+24:i*32+27] for i in range(N)]
s=bytearray(b"NGSP")+struct.pack("<II",3,N)+bytes([0,12,0,0])
for p in pts:
    for a in p: s+=struct.pack("<i",int(round(a*4096)))[:3]
s+=bytes([240])*N
s+=b"".join(bytes(int(round(min(255,max(0,((c/255-0.5)/C0*0.15+0.5)*255)))) for c in cs) for cs in cols)
s+=bytes([int(round((math.log(0.03)+10)*16))])*(3*N)
s+=struct.pack("<I",3<<30)*N  # identity: largest = w
z=gzip.compress(bytes(s))
open("/tmp/splat/sphere.spz","wb").write(z)
print(len(out),len(o),len(z))
