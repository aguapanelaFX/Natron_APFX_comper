#include "Engine/SolvfxHalf.h"
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <random>
#include <vector>
int main(){ using namespace SolvfxHalf; int bad=0; auto ck=[&](const char*n,bool ok){ printf("%-40s %s\n",n,ok?"ok":"FAILED"); bad+=!ok; };
 std::mt19937 g(1); std::vector<uint16_t> h(65536),h2(65536); std::vector<float> f(65536),f2(65536); for(int i=0;i<65536;++i)h[i]=i; unpack(h.data(),f.data(),65536); bool e=false; bool r=pack(f.data(),h2.data(),65536,&e); unpack(h2.data(),f2.data(),65536); int d=0; for(int i=0;i<65536;++i){ uint32_t a,b; memcpy(&a,&f[i],4); memcpy(&b,&f2[i],4); d+= a!=b && (a&0x7fffffff)<0x7f800000; } ck("every half value comes back",r&&!d);
 std::uniform_real_distribution<float> u(-8,15.9f); std::vector<float> x(1000003),y(x.size()); for(auto&v:x)v=std::pow(2.f,u(g))*(g()&1?1:-1); std::vector<uint16_t> q(x.size()); r=pack(x.data(),q.data(),x.size(),&e); for(int t:{1,4}){ std::fill(y.begin(),y.end(),9.f); unpack(q.data(),y.data(),x.size(),t); double w=0; for(size_t i=0;i<x.size();++i) w=std::max(w,(double)std::fabs(y[i]/x[i]-1)); ck("rounded within 0.05 %",r&&!e&&w<=1/2048.); }
 for(float b:{70000.f,-65505.f,1e-20f,3e30f,1e-40f}){ auto z=x; z[z.size()-2]=b; char n[64]; sprintf(n,"refuses %g",b); ck(n,!pack(z.data(),q.data(),z.size(),&e)); }
 { auto z=x; z[5]=INFINITY; z[6]=NAN; z[7]=0; z[8]=-0.f; ck("inf, nan, zeros pass",pack(z.data(),q.data(),z.size(),&e)); unpack(q.data(),y.data(),z.size()); uint32_t a,b; memcpy(&a,&y[5],4); memcpy(&b,&y[6],4); ck("inf and nan stay",a==0x7f800000&&(b&0x7fffffff)>0x7f800000); }
 { size_t n=4096ull*2160*4; std::vector<float> a(n,.37f),b(n); std::vector<uint16_t> c(n); auto t0=std::chrono::steady_clock::now(); pack(a.data(),c.data(),n,&e); auto t1=std::chrono::steady_clock::now(); unpack(c.data(),b.data(),n,4); auto t2=std::chrono::steady_clock::now(); printf("4K rgba: pack %.0f ms, unpack %.0f ms\n",std::chrono::duration<double,std::milli>(t1-t0).count(),std::chrono::duration<double,std::milli>(t2-t1).count()); }
 return bad; }
