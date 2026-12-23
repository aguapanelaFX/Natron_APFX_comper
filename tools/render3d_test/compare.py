# compare.py a b            difference of two raw images;   compare.py png a out.png   view one
import sys, numpy as np
def rd(f):
    d=open(f,'rb').read(); w,h,c=np.frombuffer(d[:12],np.int32); return np.frombuffer(d[12:],np.float32).reshape(h,w,c)
if sys.argv[1]=='png':
    from PIL import Image
    a=rd(sys.argv[2])[::-1]; g=float(sys.argv[4]) if len(sys.argv)>4 else 1.
    a=np.clip(a[...,:3]*g if a.shape[2]>1 else np.repeat(a,3,2)*g,0,1)**(1/2.2); Image.fromarray((a*255).astype(np.uint8)).save(sys.argv[3])
else:
    a,b=rd(sys.argv[1]),rd(sys.argv[2]); d=np.abs(a-b); print(sys.argv[2].split('/')[-1],'max %.5f mean %.7f  >0.01: %.4f %%'%(d.max(),d.mean(),100*(d.max(2)>.01).mean()))
