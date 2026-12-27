#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <dolphin/ppc_math.h>
#include "fastmath.h"
static float ref_rs(float x){return ppc_rsqrte(x);}
static float new_rs(float x){int ok; float r=fm_ppc_rsqrte_fast(x,&ok); return ok?r:ppc_rsqrte(x);}
static uint32_t bits(float f){uint32_t u;memcpy(&u,&f,4);return u;}
static float fl(uint32_t u){float f;memcpy(&f,&u,4);return f;}
int main(int argc,char**argv){
  uint32_t lo=0, hi=0xffffffffu;
  if(argc>2){lo=strtoul(argv[1],0,0);hi=strtoul(argv[2],0,0);}
  unsigned long long bad=0, fast=0, n=0;
  for(uint64_t i=lo;i<=hi;i++){
    float x=fl((uint32_t)i); int ok; float a=fm_ppc_rsqrte_fast(x,&ok); if(!ok) continue; fast++;
    float b=ref_rs(x);
    if(bits(a)!=bits(b)){ if(bad<10) printf("MISMATCH x=%08x new=%08x ref=%08x\n",(unsigned)i,bits(a),bits(b)); bad++; }
  }
  printf("range %08x..%08x fast-path inputs %llu mismatches %llu\n",lo,hi,fast,bad);
  return bad!=0;
}
