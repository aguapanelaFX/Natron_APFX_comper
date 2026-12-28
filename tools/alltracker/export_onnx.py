# Converts AllTracker (Harley et al., ICCV 2025, MIT) to the two ONNX files of the AI pack.
#   python export_onnx.py <clone of github.com/aharley/alltracker> <alltracker.pth> <output folder>
# Needs torch, torchvision, onnx, onnxscript, onnxruntime, numpy. Only to make the pack: SOLVFX needs none of it.
import sys
repo,weights,out=sys.argv[1:4]
sys.path.insert(0,repo)
import numpy as np,torch
torch.Tensor.cuda=lambda s,*a,**k:s
torch.set_grad_enabled(False)
import torchvision.models._api as _a
_a.WeightsEnum.get_state_dict=lambda self,*a,**k:None
_o=torch.nn.Module.load_state_dict
torch.nn.Module.load_state_dict=lambda self,sd,*a,**k:None if sd is None else _o(self,sd,*a,**k)
from nets.alltracker import Net
import torch.nn.functional as TF
def unfold(x,k,padding=1):
    # 3 x 3 neighbours by shifting: works at any size after the conversion
    n,c,h,w=x.shape;p=TF.pad(x,(1,1,1,1))
    return torch.stack([p[:,:,a:a+h,b:b+w] for a in range(3) for b in range(3)],2).reshape(n,c*9,-1)
TF.unfold=unfold
_i=TF.interpolate
def interp(x,*a,**k):
    # half the size by area: the mean of 2 x 2, the sizes are multiples of 64
    return TF.avg_pool2d(x,2) if k.get('mode')=='area' and k.get('scale_factor')==0.5 else _i(x,*a,**k)
TF.interpolate=interp
m=Net(16);m.load_state_dict(torch.load(weights,map_location='cpu',weights_only=True)['model'],strict=True);m.eval()
class Enc(torch.nn.Module):
    def __init__(s): super().__init__();s.cnn=m.cnn;s.dot=m.dot_conv
    def forward(s,rgb):
        mean=torch.tensor([.485,.456,.406]).reshape(1,3,1,1);std=torch.tensor([.229,.224,.225]).reshape(1,3,1,1)
        return s.dot(s.cnn((rgb/255.-mean)/std))
class Win(torch.nn.Module):
    def __init__(s): super().__init__();s.m=m
    def forward(s,anchor,maps,flow8,conf8):
        f,v,f8,v8,_=s.m.forward_window(anchor,maps[None],conf8,iters=4,flowfeat=None,flows8=flow8,is_training=False)
        c=torch.sigmoid(v[-1]);return f[-1],c[:,:1]*c[:,1:],f8,v8
H,W=320,512
torch.manual_seed(0);x=torch.rand(16,3,H//8,W//8);x=TF.interpolate(x,scale_factor=8,mode='bilinear')*255
e=Enc().eval();w=Win().eval();fm=e(x);z=torch.zeros(16,2,H//8,W//8);ref=w(fm[:1],fm,z,z)
names=dict(input_names=['anchor','maps','flow8','conf8'],output_names=['flow','conf','flow8o','conf8o'])
torch.onnx.export(e,(x[:2],),out+'/alltracker_encoder.onnx',input_names=['rgb'],output_names=['maps'],dynamic_axes={'rgb':{0:'n',2:'h',3:'w'},'maps':{0:'n',2:'h8',3:'w8'}},dynamo=False,opset_version=17,do_constant_folding=True)
D=torch.export.Dim;h8,w8=D('h8',min=20,max=200),D('w8',min=20,max=200);d={2:h8,3:w8}
torch.onnx.export(w,(fm[:1],fm,z,z),dynamic_shapes=(d,d,d,d),dynamo=True,opset_version=18,**names).save(out+'/alltracker_window.onnx')
# the same numbers as the original?
import onnxruntime as ort
E=ort.InferenceSession(out+'/alltracker_encoder.onnx',providers=['CPUExecutionProvider']);M=ort.InferenceSession(out+'/alltracker_window.onnx',providers=['CPUExecutionProvider'])
g=np.concatenate([E.run(None,{'rgb':x[i:i+4].numpy()})[0] for i in range(0,16,4)]);r=M.run(None,{'anchor':g[:1],'maps':g,'flow8':z.numpy(),'conf8':z.numpy()})
print('largest difference: movement %.5f pixels, trust %.6f'%(np.abs(r[0]-ref[0].numpy()).max(),np.abs(r[1]-ref[1].numpy()).max()))
