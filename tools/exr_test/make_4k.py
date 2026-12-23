import OpenImageIO as o, numpy as np, sys
W,H=3840,2160
rng=np.random.default_rng(1)
y,x=np.mgrid[0:H,0:W].astype(np.float32)
def layer(k):
    b=0.5+0.4*np.sin(x/(90+13*k))*np.cos(y/(70+9*k))
    n=rng.normal(0,0.01,(H,W)).astype(np.float32)
    m=((x-W*(.3+.01*k))**2+(y-H*.5)**2)<(H*(.25+.008*k))**2
    a=(b+n)*m if k%2 else b+n*(k%3==0)
    return np.stack([a,a*.8,a*.6],-1).astype(np.float16)
N=30
ls=[layer(k) for k in range(N)]
alpha=np.clip(ls[1][...,:1]*4,0,1)
names=["R","G","B","A"]+[f"pass{k:02d}.{c}" for k in range(1,N) for c in "RGB"]
def spec(nch,nm,comp="zip"):
    s=o.ImageSpec(W,H,nch,"half"); s.channelnames=nm; s.attribute("compression",comp); return s
al=np.concatenate([ls[0],alpha]+ls[1:],-1)
for comp in("zip","zips"):
    f=o.ImageOutput.create("a.exr"); f.open(f"single_{comp}.exr",spec(len(names),names,comp)); f.write_image(al); f.close()
f=o.ImageOutput.create("a.exr"); f.open("rgba_zip.exr",spec(4,names[:4])); f.write_image(al[...,:4].copy()); f.close()
sp=[spec(4,names[:4])]+[spec(3,[f"pass{k:02d}.{c}" for c in "RGB"]) for k in range(1,N)]
for i,s in enumerate(sp): s.attribute("oiio:subimagename","rgba" if i==0 else f"pass{i:02d}")
f=o.ImageOutput.create("a.exr"); f.open("multi_zip.exr",tuple(sp))
f.write_image(al[...,:4].copy())
for i in range(1,N): f.open("multi_zip.exr",sp[i],"AppendSubimage"); f.write_image(ls[i])
f.close()
