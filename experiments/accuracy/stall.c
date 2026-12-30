/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Watches the clock for 15 seconds, to see how often the system stops a busy program. */
#include <stdio.h>
#include <time.h>
#include <stdint.h>
#ifdef _WIN32
#include <windows.h>
static int64_t ns(void){static LARGE_INTEGER f;LARGE_INTEGER t;if(!f.QuadPart)QueryPerformanceFrequency(&f);QueryPerformanceCounter(&t);return (int64_t)((double)t.QuadPart*1e9/(double)f.QuadPart);}
#else
static int64_t ns(void){struct timespec t;clock_gettime(CLOCK_MONOTONIC,&t);return t.tv_sec*1000000000ll+t.tv_nsec;}
#endif
int main(void){
  int64_t start=ns(),last=start,now,most=0,lost=0;int n[4]={0};
  while((now=ns())-start<15000000000ll){int64_t g=now-last;last=now;if(g>most)most=g;if(g>200000){lost+=g;n[0]++;n[1]+=g>1000000;n[2]+=g>3000000;n[3]+=g>10000000;}}
  printf("15 s: stopped >0.2 ms %d times, >1 ms %d, >3 ms %d, >10 ms %d; longest %.2f ms; %.3f%% of the time\n",n[0],n[1],n[2],n[3],most/1e6,100.0*lost/15e9);}
