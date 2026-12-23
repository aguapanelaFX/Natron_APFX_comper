#include "SolvfxExr.h"
#include <OpenImageIO/imageio.h>
#include <random>
#include <thread>
using namespace OIIO;
static bool rd(const std::string&f,int sub,std::vector<std::string> nm,const ImageSpec&s,std::vector<float>&o){size_t w=s.width;int n=nm.size();o.assign(w*s.height*n,0);SolvfxExr::Target t;t.pixels=o.data()+(size_t)(s.height-1)*w*n;t.lineBytes=-(ptrdiff_t)(w*n*4);t.pixelFloats=n;t.x1=s.x;t.x2=s.x+s.width;t.y1=s.y;t.y2=s.y+s.height;return SolvfxExr::readChannels(f,sub,nm,s.x,s.y,s.width,s.height,t);}
int main(int c,char**v){int N=atoi(v[1]);std::mt19937 g(5);long ok=0,no=0;
 for(int a=2;a<c;++a){auto in=ImageInput::open(v[a]);ImageSpec s=in->spec();std::vector<std::string>nm(s.channelnames.begin(),s.channelnames.begin()+std::min(3,s.nchannels));in.reset();
  FILE*f=fopen(v[a],"rb");std::vector<unsigned char>d(1<<24);d.resize(fread(d.data(),1,d.size(),f));fclose(f);std::vector<float>o;
  for(int i=0;i<N;++i){auto e=d;int k=1+g()%6;for(int j=0;j<k;++j)e[(g()%3?g()%std::min<size_t>(e.size(),1500):g()%e.size())]=g();if(g()%5==0)e.resize(g()%e.size());f=fopen("fz.exr","wb");fwrite(e.data(),1,e.size(),f);fclose(f);rd("fz.exr",0,nm,s,o)?++ok:++no;}}
 printf("damaged files: %ld read, %ld refused, no crash\n",ok,no);
 // threads: 8 at once on 12 frames x 3 layers, compared with a single read
 auto in=ImageInput::open(v[2]);ImageSpec s=in->spec();std::vector<std::string>L[3];for(int i=0;i<3;++i)L[i]={s.channelnames[i*2],s.channelnames[i*2+1]};std::vector<float>ref[3];for(int i=0;i<3;++i)rd(v[2],0,L[i],s,ref[i]);
 for(int f=0;f<12;++f){std::string l="th."+std::to_string(f)+".exr";remove(l.c_str());if(symlink(v[2],l.c_str()))return 1;}
 std::atomic<long>bad(0);std::vector<std::thread>t;for(int k=0;k<8;++k)t.emplace_back([&,k]{std::mt19937 r(k);std::vector<float>o;for(int i=0;i<150;++i){int f=r()%12,l=r()%3;if(!rd("th."+std::to_string(f)+".exr",0,L[l],s,o)||memcmp(o.data(),ref[l].data(),o.size()*4))++bad;if(i%40==0&&k==0)SolvfxExr::Cache::instance().clear();}});for(auto&x:t)x.join();printf("8 threads: %ld wrong\n",bad.load());}
