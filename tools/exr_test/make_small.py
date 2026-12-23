import OpenImageIO as o, numpy as np
rng=np.random.default_rng(3)
def mk(fn,w,h,names,fmt,comp,x=0,y=0,tile=0,parts=1):
    sp=[]
    for p in range(parts):
        s=o.ImageSpec(w,h,len(names),fmt if isinstance(fmt,str) else "half"); s.channelnames=names
        if not isinstance(fmt,str): s.channelformats=tuple(o.TypeDesc(f) for f in fmt)
        s.x,s.y=x,y; s.full_x,s.full_y,s.full_width,s.full_height=0,0,w+20,h+9; s.attribute("compression",comp)
        if parts>1: s.attribute("oiio:subimagename",f"p{p}")
        if tile: s.tile_width=s.tile_height=tile
        sp.append(s)
    f=o.ImageOutput.create(fn); f.open(fn,tuple(sp)) if parts>1 else f.open(fn,sp[0])
    for p in range(parts):
        if p: f.open(fn,sp[p],"AppendSubimage")
        a=(np.cumsum(rng.normal(0,.05,(h,w,len(names))),1)).astype(np.float32); a[::7,::5]=np.nan; a[1::9,::4]=np.inf; a[2::9]*=1e-6; a[3::11]=-0.0; a[h//2]=rng.normal(0,3000,a[0].shape)
        f.write_image(a)
    f.close()
n9=["R","G","B","A","N.x","N.y","N.z","depth.Z","id.R"]
mk("s_half.exr",333,101,n9,"half","zip"); mk("s_zips.exr",333,101,n9,"half","zips",x=-13,y=7); mk("s_none.exr",64,33,n9,"half","none")
mk("s_float.exr",157,50,n9,"float","zip",x=5,y=-6); mk("s_mix.exr",211,77,n9,["half"]*7+["float","uint"],"zip"); mk("s_one.exr",1,1,["R"],"half","zip")
mk("s_multi.exr",123,40,n9,"half","zip",parts=3); mk("s_tile.exr",128,128,n9,"half","zip",tile=64); mk("s_piz.exr",128,70,n9,"half","piz"); mk("s_dwa.exr",128,70,n9,"half","dwaa"); mk("s_noise.exr",9,17,n9,"half","zip")
