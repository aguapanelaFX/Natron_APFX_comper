#include "SolvfxExr.h"
#include <OpenImageIO/imageio.h>
#include <chrono>
#include <thread>
using namespace OIIO;
static double now(){return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count()*1000;}
// bottom-up interleaved like the host image
static bool fast(const std::string&f,int sub,const std::vector<std::string>&nm,const ImageSpec&s,std::vector<float>&o,int xa,int xb,int ya,int yb){
  int n=nm.size(); size_t w=xb-xa; SolvfxExr::Target t; t.pixels=o.data()+(size_t)(yb-ya-1)*w*n; t.lineBytes=-(ptrdiff_t)(w*n*4); t.pixelFloats=n; t.x1=xa;t.x2=xb;t.y1=ya;t.y2=yb;
  return SolvfxExr::readChannels(f,sub,nm,s.x,s.y,s.width,s.height,t);}
int main(int c,char**v){
  std::string mode=v[1];
  for(int a=2;a<c;++a){ auto in=ImageInput::open(v[a]); if(!in){printf("%s cannot open\n",v[a]);continue;}
    std::vector<ImageSpec> sp; ImageSpec s; for(int k=0;in->seek_subimage(k,0);++k) sp.push_back(in->spec());
    if(mode=="speed"){
      std::vector<std::pair<int,int>> L; if(sp.size()>1) L={{0,4},{5,3},{9,3}}; else if(sp[0].nchannels>31) L={{0,4},{16,3},{28,3}}; else L={{0,4}};
      std::vector<float> o((size_t)sp[0].width*sp[0].height*4);
      double b1=1e9; for(int r=0;r<3;++r){SolvfxExr::Cache::instance().clear(); double t=now(); int sub=0; std::vector<std::string> nm(sp[sub].channelnames.begin(),sp[sub].channelnames.begin()+4); if(!fast(v[a],sub,nm,sp[sub],o,0,3840,0,2160))puts("unsupported"); b1=std::min(b1,now()-t);}
      printf("%-18s one layer %5.0f ms",v[a],b1);
      // comp with 3 layers: 1st frame learns, 2nd (touched copy) uses it
      for(int fr=0;fr<2;++fr){ std::string link="fr."+std::to_string(1001+fr)+".exr"; remove(link.c_str()); if(symlink(v[a],link.c_str()))return 1; double t=now();
        for(auto&l:L){int sub=sp.size()>1?l.first:0,c0=sp.size()>1?0:l.first; std::vector<std::string> nm(sp[sub].channelnames.begin()+c0,sp[sub].channelnames.begin()+c0+l.second); if(!fast(link,sub,nm,sp[sub],o,0,3840,0,2160))puts("unsupported");}
        printf("  %zu layers, frame %d: %5.0f ms",L.size(),fr+1,now()-t);}
      puts(""); continue; }
    long bad=0,un=0,tests=0;
    for(int round=0;round<2;++round) for(size_t sub=0;sub<sp.size();++sub){ auto&S=sp[sub];
      for(int c0=0;c0<S.nchannels;c0+=3){ int n=std::min(4,S.nchannels-c0); std::vector<std::string> nm(S.channelnames.begin()+c0,S.channelnames.begin()+c0+n);
        int xa=S.x,xb=S.x+S.width,ya=S.y,yb=S.y+S.height; if(c0%2){xa+=S.width/5;xb-=S.width/7;ya+=S.height/3;yb-=S.height/6;} if(xa>=xb||ya>=yb)continue;
        std::vector<float> o((size_t)(xb-xa)*(yb-ya)*n,-7), r((size_t)S.width*S.height*n);
        ++tests; if(!fast(v[a],sub,nm,S,o,xa,xb,ya,yb)){++un;continue;}
        in->read_image(sub,0,c0,c0+n,TypeDesc::FLOAT,r.data());
        for(int y=ya;y<yb;++y)for(int x=xa;x<xb;++x)for(int k=0;k<n;++k){ float A=o[((size_t)(yb-1-y)*(xb-xa)+(x-xa))*n+k],B=r[((size_t)(y-S.y)*S.width+(x-S.x))*n+k]; if(memcmp(&A,&B,4)&&!(A!=A&&B!=B))++bad;}
      }}
    printf("%-26s %3ld reads, %ld by fallback, %ld wrong values\n",v[a],tests,un,bad);
  } }
