/* randomized + edge-case bit comparison: original aurora mtx/vec (renamed ref_*) vs the new fast paths */
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <dolphin/mtx.h>
#define R(n) ref_##n
void ref_C_MTXConcat(const Mtx,const Mtx,Mtx); void ref_C_MTXCopy(const Mtx,Mtx); void ref_C_MTXIdentity(Mtx); void ref_C_MTXTrans(Mtx,f32,f32,f32);
void ref_C_MTXMultVecArray(const Mtx,const Vec*,Vec*,u32); void ref_C_MTXMultVecArraySR(const Mtx,const Vec*,Vec*,u32);
void ref_C_MTXConcatArray(const Mtx,const Mtx*,Mtx*,u32);
void ref_PSVECNormalize(const Vec*,Vec*); f32 ref_PSVECMag(const Vec*); f32 ref_PSVECSquareMag(const Vec*); f32 ref_PSVECDistance(const Vec*,const Vec*);
static uint64_t s[2]={0x9e3779b97f4a7c15ULL,0xbf58476d1ce4e5b9ULL};
static uint64_t rnd(void){uint64_t a=s[0],b=s[1];s[0]=b;a^=a<<23;s[1]=a^b^(a>>17)^(b>>26);return s[1]+b;}
static float fl(uint32_t u){float f;memcpy(&f,&u,4);return f;}
static const uint32_t sp[]={0,0x80000000,0x3f800000,0xbf800000,0x7f800000,0xff800000,0x7fc00000,0xffc00000,0x00000001,0x80000001,0x007fffff,0x807fffff,0x00800000,0x7f7fffff,0xff7fffff,0x3f000000,0x40000000,0x2b800000,0x2b7fffff,0x5d800000,0x5d7fffff,0xab800000,0xdd800000};
/* mode 0: moderate/normal values (fast path), 1: wild bit patterns, 2: specials mixed in, 3: tiny/huge values around the guard limits, 4: structured 0/+-1 */
static float pick(int mode){
  uint64_t r=rnd(); uint32_t u=(uint32_t)r;
  switch(mode){
  case 0: { uint32_t e=127-8+(r>>40)%16; return fl((u&0x807fffff)|(e<<23)); }
  case 1: return fl(u);
  case 2: return ((r>>36)&3)==0 ? fl(sp[(r>>40)%23]) : fl((u&0x807fffff)|((127-6+(r>>45)%12)<<23));
  case 3: { uint32_t e=(r>>50)&1 ? 87-2+(r>>40)%4 : 187-2+(r>>40)%4; return fl((u&0x807fffff)|(e<<23)); }
  case 4: { static const float t[]={0.f,-0.f,1.f,-1.f,0.5f,2.f}; return t[(r>>40)%6]; }
  default: { uint32_t e=127-60+(r>>40)%120; return fl((u&0x807fffff)|(e<<23)); }
  }
}
/* bit equality of float arrays; two NaNs count as equal (their sign/payload depends on the operand order GCC picked for a
 * commutative add, not on anything the source defines) */
static int same(const void*a,const void*b,size_t n){const uint32_t*x=a,*y=b; for(size_t i=0;i<n/4;i++){ if(x[i]!=y[i] && !(((x[i]&0x7fffffff)>0x7f800000)&&((y[i]&0x7fffffff)>0x7f800000))) return 0; } return 1;}
static int isnan_bits(float f){uint32_t u;memcpy(&u,&f,4);return (u&0x7fffffff)>0x7f800000;}
/* compare treating all NaNs as equal only when NEITHER guard-eligible: report separately */
static unsigned long long bad[16], cnt[16];
int main(int argc,char**argv){
  long long N=argc>1?atoll(argv[1]):1000000;
  for(long long it=0;it<N;it++){
    int mode=(int)(rnd()%6); int mb=(rnd()%4==0)?(int)(rnd()%6):mode;
    Mtx a,b,o1,o2; for(int i=0;i<3;i++)for(int j=0;j<4;j++){a[i][j]=pick(mode);b[i][j]=pick(mb);}
    /* concat, distinct out */
    memset(o1,0x55,sizeof o1);memset(o2,0x55,sizeof o2);
    ref_C_MTXConcat(a,b,o1); C_MTXConcat(a,b,o2); cnt[0]++; if(!same(o1,o2,sizeof o1)) bad[0]++;
    /* aliasing out==a, out==b */
    { Mtx x1,x2,y1,y2; memcpy(x1,a,sizeof a);memcpy(x2,a,sizeof a); ref_C_MTXConcat(x1,b,x1); C_MTXConcat(x2,b,x2); cnt[1]++; if(!same(x1,x2,sizeof x1)) bad[1]++;
      memcpy(y1,b,sizeof b);memcpy(y2,b,sizeof b); ref_C_MTXConcat(a,y1,y1); C_MTXConcat(a,y2,y2); cnt[2]++; if(!same(y1,y2,sizeof y1)) bad[2]++; }
    /* multvec arrays */
    { unsigned n=1+(unsigned)(rnd()%7); Vec sv[8],d1[8],d2[8]; for(unsigned i=0;i<n;i++){sv[i].x=pick(mb);sv[i].y=pick(mb);sv[i].z=pick(mb);}
      memset(d1,0x55,sizeof d1);memset(d2,0x55,sizeof d2);
      ref_C_MTXMultVecArray(a,sv,d1,n); C_MTXMultVecArray(a,sv,d2,n); cnt[3]++; if(!same(d1,d2,sizeof d1)) bad[3]++;
      memset(d1,0x55,sizeof d1);memset(d2,0x55,sizeof d2);
      ref_C_MTXMultVecArraySR(a,sv,d1,n); C_MTXMultVecArraySR(a,sv,d2,n); cnt[4]++; if(!same(d1,d2,sizeof d1)) bad[4]++;
      Vec e1[8],e2[8]; memcpy(e1,sv,sizeof sv);memcpy(e2,sv,sizeof sv); ref_C_MTXMultVecArray(a,e1,e1,n); C_MTXMultVecArray(a,e2,e2,n); cnt[5]++; if(!same(e1,e2,sizeof e1)) bad[5]++; }
    /* copy/identity/trans */
    { Mtx c1,c2; memset(c1,0x55,sizeof c1);memset(c2,0x55,sizeof c2); ref_C_MTXCopy(a,c1); C_MTXCopy(a,c2); cnt[6]++; if(!same(c1,c2,sizeof c1)) bad[6]++;
      ref_C_MTXIdentity(c1); C_MTXIdentity(c2); cnt[7]++; if(!same(c1,c2,sizeof c1)) bad[7]++;
      float x=pick(mode),y=pick(mode),z=pick(mode); ref_C_MTXTrans(c1,x,y,z); C_MTXTrans(c2,x,y,z); cnt[8]++; if(!same(c1,c2,sizeof c1)) bad[8]++; }
    /* vec */
    { Vec v,n1,n2; v.x=pick(mode);v.y=pick(mode);v.z=pick(mode); if(mode==0||mode==5){ } 
      float m1=ref_PSVECMag(&v), m2=PSVECMag(&v); cnt[9]++; if(!same(&m1,&m2,4) && !(isnan_bits(m1)&&isnan_bits(m2))) bad[9]++;
      float q1=ref_PSVECSquareMag(&v), q2=PSVECSquareMag(&v); cnt[10]++; if(!same(&q1,&q2,4)&& !(isnan_bits(q1)&&isnan_bits(q2))) bad[10]++;
      if(v.x!=0||v.y!=0||v.z!=0){ ref_PSVECNormalize(&v,&n1); PSVECNormalize(&v,&n2); cnt[11]++; if(!same(&n1,&n2,12)){ int bothnan=1; float*p=(float*)&n1,*q=(float*)&n2; for(int i=0;i<3;i++) if(!(same(p+i,q+i,4)||(isnan_bits(p[i])&&isnan_bits(q[i])))) bothnan=0; if(!bothnan) bad[11]++; } }
      Vec w; w.x=pick(mode);w.y=pick(mode);w.z=pick(mode); float d1=ref_PSVECDistance(&v,&w), d2=PSVECDistance(&v,&w); cnt[12]++; if(!same(&d1,&d2,4)&& !(isnan_bits(d1)&&isnan_bits(d2))) bad[12]++; }
  }
  const char*nm[]={"Concat","Concat out=a","Concat out=b","MultVecArray","MultVecArraySR","MultVecArray inplace","Copy","Identity","Trans","PSVECMag","PSVECSquareMag","PSVECNormalize","PSVECDistance"};
  int fail=0; for(int i=0;i<13;i++){ printf("%-22s tests %10llu mismatches %llu\n",nm[i],cnt[i],bad[i]); fail|=bad[i]!=0; }
  return fail;
}
