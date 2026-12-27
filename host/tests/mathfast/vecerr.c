#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <math.h>
#include <dolphin/mtx.h>
void ref_PSVECNormalize(const Vec*,Vec*); f32 ref_PSVECMag(const Vec*); f32 ref_PSVECDistance(const Vec*,const Vec*);
static uint64_t s=88172645463325252ULL; static uint64_t rnd(void){s^=s<<13;s^=s>>7;s^=s<<17;return s;}
static double ulps(float a,float ref){ if(ref==0) return a==0?0:1e9; float u=nextafterf(fabsf(ref),INFINITY)-fabsf(ref); return fabs((double)a-(double)ref)/u; }
static float rf(void){ uint64_t r=rnd(); int e=(int)(r%21)-10; return ldexpf(((int)((r>>8)%2000001)-1000000)/1000000.0f, e); }
int main(){ double mxn=0,sn=0,mxm=0,sm=0,mxd=0,sd=0; long n=0,nn=0;
  for(long i=0;i<20000000;i++){ Vec v={rf(),rf(),rf()},w={rf(),rf(),rf()},a,b; if(v.x==0&&v.y==0&&v.z==0) continue;
    ref_PSVECNormalize(&v,&a); PSVECNormalize(&v,&b); float*p=&a.x,*q=&b.x; for(int k=0;k<3;k++){ double u=ulps(q[k],p[k]); if(u>mxn)mxn=u; sn+=u; nn++; }
    float m1=ref_PSVECMag(&v),m2=PSVECMag(&v); double u=ulps(m2,m1); if(u>mxm)mxm=u; sm+=u;
    float d1=ref_PSVECDistance(&v,&w),d2=PSVECDistance(&v,&w); u=ulps(d2,d1); if(u>mxd)mxd=u; sd+=u; n++; }
  printf("PSVECNormalize components: max %.2f ulp mean %.3f ulp\nPSVECMag: max %.2f ulp mean %.3f ulp\nPSVECDistance: max %.2f ulp mean %.3f ulp\n",mxn,sn/nn,mxm,sm/n,mxd,sd/n); return 0; }
