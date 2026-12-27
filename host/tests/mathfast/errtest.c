#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <math.h>
#include "pc_fasttrig.h"
float pc_sinf(float),pc_cosf(float); 
static uint64_t s=88172645463325252ULL; static uint64_t rnd(void){s^=s<<13;s^=s>>7;s^=s<<17;return s;}
static double ulps(float a,float ref){ if(ref==0) return fabs(a)>0?1e9:0; float u=nextafterf(fabsf(ref),INFINITY)-fabsf(ref); return fabs((double)a-(double)ref)/u; }
int main(){
  for(int fn=0;fn<2;fn++){ double maxabs=0,maxulp=0,sumabs=0,sumulp=0; long n=0; float wx=0;
    for(long i=0;i<60000000;i++){ float x; uint64_t r=rnd(); int m=r%4;
      if(m==0) x=(float)((int)(r>>8)%2000001-1000000)/1000000.0f*7.0f;   /* +-7 rad */
      else if(m==1) x=(float)((int)(r>>8)%2000001-1000000)/1000.0f;       /* +-1000 */
      else if(m==2) x=(float)((int)(r>>8)%2000001-1000000)*0.00001f;      /* +-10 */
      else x=(float)((int)(r>>8)%16384-8192)*1.0f+(float)((r>>40)&1023)/1024.0f; /* up to 8192 */
      if(fabsf(x)>=8192) continue;
      float a=pc_fast_sincos_core(x,fn); float e=fn?pc_cosf(x):pc_sinf(x);
      double ab=fabs((double)a-(double)e); double ul=ulps(a,e);
      if(ab>maxabs){maxabs=ab;wx=x;} if(ul>maxulp&&fabsf(e)>1e-3f) maxulp=ul; sumabs+=ab; sumulp+=ul; n++; }
    printf("%s: n=%ld max abs err %.3g (at x=%g) mean abs %.3g, max ulp (|ref|>1e-3) %.2f mean ulp %.3f\n",fn?"cosf":"sinf",n,maxabs,wx,sumabs/n,maxulp,sumulp/n); }
  return 0; }
