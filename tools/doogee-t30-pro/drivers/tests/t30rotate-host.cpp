// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "../gop/NativeGopDisplay/T30Rotate.h"
#include <stdio.h>
#include <stdlib.h>
#include <vector>
static void old90(uint8_t *P, uint64_t prow, const uint8_t *S, uint64_t row, int W, int H, int x0,int x1,int y0,int y1){
  if (x1 > H) x1 = H; if (y1 > W) y1 = W;
  for (int py = x0; py < x1; py++) { uint32_t *dst=(uint32_t*)(P+uint64_t(py)*prow); const uint8_t *src=S+uint64_t(py)*4;
    for (int y = y1-1; y >= y0; y--) dst[W-1-y] = *(const uint32_t*)(src+uint64_t(y)*row); }
}
int main(){
  const int W=1600,H=2560; const uint64_t row=H*4, prow=W*4;
  std::vector<uint32_t> L(uint64_t(W)*H); for (auto &v:L) v=rand();
  std::vector<uint8_t> A(prow*H), B(prow*H);
  int bad=0;
  int cases[][4]={{0,2560,0,1600},{0,2560,0,267},{0,2560,267,534},{5,2559,3,1597},{17,18,1599,1600},{100,300,1000,1013}};
  for (auto &c:cases){ memset(A.data(),0xab,A.size()); memset(B.data(),0xab,B.size());
    old90(A.data(),prow,(uint8_t*)L.data(),row,W,H,c[0],c[1],c[2],c[3]);
    t30rot::rotate90Tiled(B.data(),prow,(uint8_t*)L.data(),row,W,c[0],c[1],c[2],c[3]);
    if (memcmp(A.data(),B.data(),A.size())) { printf("MISMATCH %d %d %d %d\n",c[0],c[1],c[2],c[3]); bad++; } }
  // 6 bands as the driver splits them
  for (int b=0;b<6;b++){int y0=b*1600/6,y1=(b+1)*1600/6; memset(A.data(),0,A.size()); memset(B.data(),0,B.size());
    old90(A.data(),prow,(uint8_t*)L.data(),row,W,H,0,2560,y0,y1); t30rot::rotate90Tiled(B.data(),prow,(uint8_t*)L.data(),row,W,0,2560,y0,y1);
    if (memcmp(A.data(),B.data(),A.size())) {printf("band %d mismatch\n",b); bad++;}}
  printf(bad?"FAIL\n":"ALL MATCH\n"); return bad;
}
