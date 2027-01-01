// SPDX-License-Identifier: BSD-2-Clause-Patent
// swaptest MAX_MB WANT_SWAP_MB   fills memory with data that cannot be compressed until macOS has swapped out WANT MB, reads all of it back and compares.
// Gives the memory back at once if: no swap begins although memory is nearly gone, one step takes over 25 s, or 240 s are over.
// clang -arch arm64e -mcpu=cortex-a55+pauth -mmacosx-version-min=14.0 -O2 -Wall t30-swap.c -o swaptest && codesign -f -s - swaptest
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <unistd.h>
#include <pthread.h>
#include <stdatomic.h>
#include <time.h>
#include <sys/mman.h>
#include <sys/sysctl.h>
#include <mach/mach.h>
#define STEP (64ull<<20)
static _Atomic double beat; static double t0; static _Atomic int done;
static double now(void){struct timespec t;clock_gettime(CLOCK_MONOTONIC,&t);return t.tv_sec+t.tv_nsec/1e9;}
static uint64_t mix(uint64_t x){x+=0x9e3779b97f4a7c15ull;x=(x^x>>30)*0xbf58476d1ce4e5b9ull;x=(x^x>>27)*0x94d049bb133111ebull;return x^x>>31;}
static uint64_t swapped(uint64_t*total){struct xsw_usage u={0};size_t n=sizeof u;sysctlbyname("vm.swapusage",&u,&n,0,0);if(total)*total=u.xsu_total>>20;return u.xsu_used>>20;}
static int level(void){int v=-1;size_t n=sizeof v;sysctlbyname("kern.memorystatus_level",&v,&n,0,0);return v;}
static void vm(uint64_t*freemb,uint64_t*in,uint64_t*out){vm_statistics64_data_t s;mach_msg_type_number_t c=HOST_VM_INFO64_COUNT;host_statistics64(mach_host_self(),HOST_VM_INFO64,(host_info64_t)&s,&c);
 *freemb=(uint64_t)s.free_count*4096>>20;*in=s.swapins;*out=s.swapouts;}
static void*dog(void*a){while(!done){usleep(250000);double n=now();if(n-beat>25||n-t0>240){dprintf(1,"WATCHDOG: %s, memory given back\n",n-beat>25?"a step took over 25 s":"240 s over");_exit(3);}}return 0;}
int main(int c,char**v){
 setvbuf(stdout,0,_IOLBF,0);uint64_t max=strtoull(c>1?v[1]:"64",0,0)<<20,want=strtoull(c>2?v[2]:"512",0,0),n=0,tot,f,in,out,bad=0,used=0;t0=now();beat=t0;
 pthread_t p;pthread_create(&p,0,dog,0);uint64_t*m=mmap(0,max,PROT_READ|PROT_WRITE,MAP_ANON|MAP_PRIVATE,-1,0);if(m==MAP_FAILED){perror("mmap");return 2;}
 int stop=0,low=0;const char*why="maximum reached";
 while(n<max&&!stop){for(uint64_t i=n/8;i<(n+STEP)/8;i++)m[i]=mix(i);n+=STEP;beat=now();used=swapped(&tot);vm(&f,&in,&out);int l=level();
  if(n%(256ull<<20)==0||used)printf("%5.1f s filled %llu MB free %llu MB level %d swap used %llu of %llu MB, out %llu\n",now()-t0,n>>20,f,l,used,tot,out);
  if(used>=want){why="wanted swap reached";break;}
  if(l<20||f<200)usleep(200000);
  if(!tot&&f<90&&l<10){if(++low>=40){why="NO SWAP although memory is nearly gone";stop=1;}usleep(200000);}else low=0;}
 printf("stopped: %s, %llu MB filled in %.1f s\n",why,n>>20,now()-t0);
 vm(&f,&in,&out);uint64_t in0=in;double a=now();
 for(uint64_t o=0;o<n;o+=STEP){for(uint64_t i=o/8;i<(o+STEP)/8;i++)if(m[i]!=mix(i))bad++;beat=now();}
 vm(&f,&in,&out);used=swapped(&tot);printf("read back %llu MB in %.1f s: %llu wrong words; pages in %llu, out %llu in all; swap used %llu of %llu MB\n",n>>20,now()-a,bad,in-in0,out,used,tot);
 munmap(m,max);sleep(3);vm(&f,&in,&out);used=swapped(&tot);printf("after giving back: free %llu MB, level %d, swap used %llu of %llu MB\n",f,level(),used,tot);
 done=1;printf("RESULT %s\n",bad?"DATA WRONG":out&&in>in0?"SWAP WORKS":"NO SWAP SEEN");return bad?1:0;}
