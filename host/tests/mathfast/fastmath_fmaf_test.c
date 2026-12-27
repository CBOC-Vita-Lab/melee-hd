#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include "fastmath.h"
static uint64_t s[2]={0x123456789abcdefULL,0xfedcba987654321ULL};
static uint64_t rnd(void){uint64_t a=s[0],b=s[1];s[0]=b;a^=a<<23;s[1]=a^b^(a>>17)^(b>>26);return s[1]+b;}
static uint32_t bits(float f){uint32_t u;memcpy(&u,&f,4);return u;}
static float fl(uint32_t u){float f;memcpy(&f,&u,4);return f;}
static const uint32_t special[]={0,0x80000000,0x3f800000,0xbf800000,0x7f800000,0xff800000,0x7fc00000,0x00000001,0x80000001,0x007fffff,0x00800000,0x7f7fffff,0xff7fffff,0x3f000000,0x40000000,0x34000000,0x4b800000};
static float pick(int mode){
  uint64_t r=rnd(); uint32_t u=(uint32_t)r;
  switch(mode){
  case 0: return fl(u);                                   /* any bits */
  case 1: { uint32_t e=127-20+(r>>40)%40; return fl((u&0x807fffff)|(e<<23)); } /* moderate exponents */
  case 2: return fl(special[(r>>33)%17]);
  case 3: { uint32_t e=127-3+(r>>40)%7; return fl((u&0x807fffff)|(e<<23)); }
  default: { uint32_t e=127-40+(r>>40)%80; uint32_t m=u&0x7fffff; if((r>>50)&1) m&=0x7ff000; return fl((u&0x80000000)|(m)|(e<<23)); }
  }
}
int main(int argc,char**argv){
  long long N=argc>1?atoll(argv[1]):100000000LL; unsigned long long bad=0,fastn=0,nud=0;
  for(long long i=0;i<N;i++){
    int m=(int)(rnd()%7); float a=pick(m>4?4:m),b=pick(m>4?4:m),c=pick(m==6?3:(int)(rnd()%5));
    float want;
    int mode=i&3;
    if(mode==1){ /* c ~ -(a*b) perturbed: near cancellation */
      float p=a*b; uint32_t u=bits(-p)+(int)(rnd()%7)-3; c=fl(u);
    } else if(mode==2){ /* force midpoint: c = float nearest to -a*b plus half ulp in double terms */
      double p=(double)a*b; c=(float)(-p); 
    } else if(mode==3){ /* c a few exponents away from p */
      double p=(double)a*b; c=(float)(p*(1.0+ (double)((int)(rnd()%2001)-1000)/1000.0 *ldexp(1.0,-(int)(rnd()%30)))); if(rnd()&1)c=-c;
    }
    want=fmaf(a,b,c);
    float got=fm_fmaf(a,b,c);
    uint32_t gb=bits(got), wb=bits(want);
    int nanboth=(wb&0x7fffffff)>0x7f800000 && (gb&0x7fffffff)>0x7f800000;
    if(gb!=wb && !nanboth){ if(bad<10) printf("MISMATCH a=%08x b=%08x c=%08x got=%08x want=%08x\n",bits(a),bits(b),bits(c),gb,wb); bad++; }
  }
  printf("fma random N=%lld mismatches=%llu\n",N,bad);
  return bad!=0;
}
