// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "../T30MdpScale.h"
#include <cstdio>
#include <utility>
#include <initializer_list>
#include <cmath>
using namespace t30mdp;
int main() { int bad=0;
  for (auto [in,out] : {std::pair<uint32_t,uint32_t>{1920,2560},{2048,2560},{2240,2560},{2560,2560}}) { uint32_t step=scaleStep(in,out); double worst=0; uint32_t most=0;
    for (uint32_t x=0;x<out;x+=512) { auto s=scaleStrip(x,512,in,out); double base=double(s.in)+(s.flags>>11&1?2:0)+double(int16_t(s.whole))+s.part/32768.0; if (s.inWidth>most) most=s.inWidth;
      for (uint32_t i=0;i<512;i++) { double p=base+i*(double)step/32768, want=(double(x)+i+.5)*in/out-.5; worst=fmax(worst,fabs(p-want)); long f=long(floor(p)); long l=long(s.in)+(s.flags>>11&1?2:0), r=long(s.in+s.inWidth)-1; if ((f-2<l&&s.in>0)||(f+3>r&&r<long(in)-1)) bad++; }
      if (in==1920) printf("x %u: in %u-%u (%u) flags %x whole %x part %x\n",x,s.in,s.in+s.inWidth-1,s.inWidth,s.flags,s.whole,s.part); }
    printf("%u>%u step %x, worst place error %.4f, widest input %u\n",in,out,step,worst,most); }
  printf("columns short of margin: %d\n",bad); return bad; }
