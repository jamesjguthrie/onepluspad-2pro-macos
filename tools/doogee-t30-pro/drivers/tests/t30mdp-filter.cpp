// SPDX-License-Identifier: BSD-2-Clause-Patent
// The self-test's judgement against pictures made as a real scaler of that kind would: to brightness and colour (8 bits), colours 1-2-1 and halved, six-tap filter, colours doubled again, back
#include "../T30MdpTest.h"
#include <cstdio>
#include <cstdarg>
#include <cmath>
#include <vector>
#include <functional>
using namespace t30mdp;
constexpr int W=1920,H=1200,OW=2560,OH=1600;
struct Mem { std::vector<uint32_t> p=std::vector<uint32_t>(Layout::kReserved/4); uint32_t base() const {return 0xb3400000;} bool place(Place){return true;} uint32_t*page(uint32_t a){return &p[a/4];} void clean(uint32_t,uint32_t){} void put(uint32_t a,uint32_t v){p[a/4]=v;} uint32_t get(uint32_t a){return p[a/4];} uint64_t physical(uint32_t a){return a;} void cleanTables(){} bool farReady(){return true;} void cleanFar(uint32_t){} uint32_t*farPage(uint32_t){return nullptr;} uint64_t farPhysical(uint32_t){return 0;} void farSlot(uint32_t,uint32_t){} };
struct IoN { void note(const char*f,...) __printflike(2,3) { va_list a; va_start(a,f); printf("    "); vprintf(f,a); printf("\n"); va_end(a);} void settle(const char*,...){} uint32_t read(uint32_t){return 0;} void write(uint32_t,uint32_t){} uint64_t nanoseconds(){return 0;} void delay(uint32_t){} void nap(uint32_t){} void rest(uint32_t){} void extras(uint32_t){} void trust(){} };
static double lanczos3(double t){ if(t==0) return 1; if(fabs(t)>=3) return 0; const double p=M_PI*t; return 3*sin(p)*sin(p/3)/(p*p);} 
static double cubic(double t){t=fabs(t);return t<1?1.5*t*t*t-2.5*t*t+1:t<2?-.5*t*t*t+2.5*t*t-4*t+2:0;}
static double nearest(double t){return t>=-.5&&t<.5?1:0;}
static double linear(double t){t=fabs(t);return t<1?1-t:0;}
using F=std::vector<float>;
static F scale(const F&s,int w,int h,int ow,int oh,double offx,double offy,double(*k)(double),int shiftStrip){ F b(size_t(ow)*h),o(size_t(ow)*oh); const double fx=double(w)/ow, fy=double(h)/oh;
 for(int x=0;x<ow;x++){ double p=(x+.5)*fx-.5+offx; if(shiftStrip&&x*2560/ow>=512&&x*2560/ow<1024)p+=.5; int f=int(floor(p)); double wt[6],sum=0; for(int i=0;i<6;i++){wt[i]=k(p-(f-2+i));sum+=wt[i];} for(int y=0;y<h;y++){double v=0;for(int i=0;i<6;i++){int q=f-2+i;q=q<0?0:q>=w?w-1:q;v+=wt[i]/sum*s[size_t(y)*w+q];} b[size_t(y)*ow+x]=float(v);} }
 for(int y=0;y<oh;y++){ double p=(y+.5)*fy-.5+offy; int f=int(floor(p)); double wt[6],sum=0; for(int i=0;i<6;i++){wt[i]=k(p-(f-2+i));sum+=wt[i];} for(int x=0;x<ow;x++){double v=0;for(int i=0;i<6;i++){int q=f-2+i;q=q<0?0:q>=h?h-1:q;v+=wt[i]/sum*b[size_t(q)*ow+x];} o[size_t(y)*ow+x]=float(v<0?0:v>255?255:v);} } return o; }
int main(){ Mem m; IoN io; Unit<IoN> u(io); Desk<IoN,Mem> d(io,m,u); Test<IoN,Mem> t(io,m,u,d); const auto R=decltype(t)::kRamps; int failed=0;
 struct C{const char*n; double(*k)(double); double cx, lx; bool strip; int want;} cs[]={{"six taps, sharp",lanczos3,0,0,false,1},{"cubic",cubic,0,0,false,1},{"linear",linear,0,0,false,1},{"repeated pixels (the mean tells)",nearest,0,0,false,1},{"sharp, colours half a pixel aside",lanczos3,.25,0,false,1},{"brightness half a pixel aside",cubic,0,.5,false,0},{"a quarter aside",cubic,0,.25,false,0},{"one strip half a pixel aside",cubic,0,0,true,0}};
 for(auto&c:cs){ F Y(size_t(W)*H),U(size_t(W/2)*H),V=U; std::vector<float> u4(W),v4(W);
  for(int y=0;y<H;y++){ for(int x=0;x<W;x++){uint32_t p=R.pixel(x,y);double b=p&255,g=p>>8&255,r=p>>16&255; Y[size_t(y)*W+x]=float(lround(.299*r+.587*g+.114*b)); u4[x]=float(lround(-.1687*r-.3313*g+.5*b)+128); v4[x]=float(lround(.5*r-.4187*g-.0813*b)+128);} for(int x=0;x<W/2;x++){int a=2*x-1<0?0:2*x-1,bq=2*x,cq=2*x+1; U[size_t(y)*(W/2)+x]=float(lround((u4[a]+2*u4[bq]+u4[cq])/4)); V[size_t(y)*(W/2)+x]=float(lround((v4[a]+2*v4[bq]+v4[cq])/4));} }
  // colour samples sit on even columns: chroma position c corresponds to luma 2c
  F y2=scale(Y,W,H,OW,OH,c.lx,0,c.k,c.strip), u2=scale(U,W/2,H,OW/2,OH,.0+c.cx,0,c.k,c.strip), v2=scale(V,W/2,H,OW/2,OH,.0+c.cx,0,c.k,c.strip);
  for(uint32_t i=0;i<Layout::kSource/4;i++) m.p[i]=blank(i);
  for(int x=0;x<OW;x++)for(int y=0;y<OH;y++){ double Yv=lround(y2[size_t(y)*OW+x]); auto up=[&](const F&f){int a=x/2,b=(x&1)&&a+1<OW/2?a+1:a;return double(lround((f[size_t(y)*(OW/2)+a]+f[size_t(y)*(OW/2)+b])/2));}; double Uv=up(u2)-128,Vv=up(v2)-128; auto cl=[](double v){long q=lround(v);return uint32_t(q<0?0:q>255?255:q);}; uint32_t v=0xff000000|cl(Yv+1.402*Vv)<<16|cl(Yv-.34414*Uv-.71414*Vv)<<8|cl(Yv+1.772*Uv); m.p[(Layout::kTarget+uint32_t(x)*Layout::kTargetRow)/4+uint32_t(OH-1-y)]=v; }
  printf("%s\n",c.n); int got=t.judge("  "); bool ok=got==c.want; failed+=!ok; printf("  -> %s%s\n",got?"taken as right":"refused",ok?"":"   <-- NOT AS IT SHOULD BE"); }
 printf(failed?"%d FAILED\n":"ALL GOOD\n",failed); return failed!=0; }
