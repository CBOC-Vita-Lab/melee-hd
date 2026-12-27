/* Optional micro benchmark of the concat variants (see mtx_fast.h), for a device run: nothing calls it by default.
 *   char buf[512]; melee_mtx_bench(now_us, buf, sizeof buf);   now_us: monotonic microseconds
 * The report gives ns per concat for the original code, the scalar-hoisted code (MELEE_MTX_FAST=1), NEON guarded (2) and NEON
 * unguarded (3), on inputs that are typical joint matrices, and whether every variant produced the same bits. */
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#if defined(__arm__) && defined(__ARM_NEON)
#define MELEE_MTX_BENCH 1
#include "mtx_fast.h"
#include <dolphin/mtx.h>
#include "../../../../../src/pc/libm/pc_fasttrig.h"
extern float pc_sinf(float);
extern float pc_cosf(float);

#define NMTX 64
static float s_a[NMTX][3][4], s_b[NMTX][3][4], s_o[3][4];

static void orig_concat(const float (*a)[4], const float (*b)[4], float (*ab)[4]) { /* copy of C_MTXConcat's body */
  float mTmp[3][4];
  float(*m)[4];
  if (ab == a || ab == b) m = mTmp; else m = ab;
  m[0][0] = 0 + a[0][2] * b[2][0] + ((a[0][0] * b[0][0]) + (a[0][1] * b[1][0]));
  m[0][1] = 0 + a[0][2] * b[2][1] + ((a[0][0] * b[0][1]) + (a[0][1] * b[1][1]));
  m[0][2] = 0 + a[0][2] * b[2][2] + ((a[0][0] * b[0][2]) + (a[0][1] * b[1][2]));
  m[0][3] = a[0][3] + (a[0][2] * b[2][3] + (a[0][0] * b[0][3] + (a[0][1] * b[1][3])));
  m[1][0] = 0 + a[1][2] * b[2][0] + ((a[1][0] * b[0][0]) + (a[1][1] * b[1][0]));
  m[1][1] = 0 + a[1][2] * b[2][1] + ((a[1][0] * b[0][1]) + (a[1][1] * b[1][1]));
  m[1][2] = 0 + a[1][2] * b[2][2] + ((a[1][0] * b[0][2]) + (a[1][1] * b[1][2]));
  m[1][3] = a[1][3] + (a[1][2] * b[2][3] + (a[1][0] * b[0][3] + (a[1][1] * b[1][3])));
  m[2][0] = 0 + a[2][2] * b[2][0] + ((a[2][0] * b[0][0]) + (a[2][1] * b[1][0]));
  m[2][1] = 0 + a[2][2] * b[2][1] + ((a[2][0] * b[0][1]) + (a[2][1] * b[1][1]));
  m[2][2] = 0 + a[2][2] * b[2][2] + ((a[2][0] * b[0][2]) + (a[2][1] * b[1][2]));
  m[2][3] = a[2][3] + (a[2][2] * b[2][3] + (a[2][0] * b[0][3] + (a[2][1] * b[1][3])));
  if (m == mTmp) memcpy(ab, mTmp, sizeof mTmp);
}
static void v1(const float (*a)[4], const float (*b)[4], float (*o)[4]) { mtxs_concat(a, b, o); }
static void v2(const float (*a)[4], const float (*b)[4], float (*o)[4]) { if (!mtxn_concat(a, b, o, 1)) mtxs_concat(a, b, o); }
static void v3(const float (*a)[4], const float (*b)[4], float (*o)[4]) { mtxn_concat(a, b, o, 0); }
typedef void (*fn_t)(const float (*)[4], const float (*)[4], float (*)[4]);

static uint32_t run(fn_t f, uint64_t (*now_us)(void), int reps, uint32_t* ns_per) {
  uint64_t t0, t1;
  uint32_t h = 0;
  int i, r;
  memcpy(s_o, s_a[0], sizeof s_o);
  t0 = now_us();
  for (r = 0; r < reps; r++) {
    for (i = 0; i < NMTX; i++) f(s_a[i], s_b[i], s_o);
  }
  t1 = now_us();
  for (i = 0; i < 12; i++) h = h * 31u + ((const uint32_t*)s_o)[i];
  *ns_per = (uint32_t)(((t1 - t0) * 1000ull) / ((uint64_t)reps * NMTX));
  return h;
}

int melee_mtx_bench(uint64_t (*now_us)(void), char* out, int n) {
  static const fn_t fns[4] = {orig_concat, v1, v2, v3};
  static const char* const nm[4] = {"orig", "scalar(1)", "neon-guard(2)", "neon-raw(3)"};
  uint32_t ns[4], h[4];
  int i, j, k, len = 0;
  uint32_t x = 12345u;
  for (i = 0; i < NMTX; i++) {
    for (j = 0; j < 3; j++) {
      for (k = 0; k < 4; k++) {
        x = x * 1664525u + 1013904223u;
        s_a[i][j][k] = ((int)(x >> 8) % 2001 - 1000) / 997.0f;
        x = x * 1664525u + 1013904223u;
        s_b[i][j][k] = ((int)(x >> 8) % 2001 - 1000) / 991.0f;
      }
    }
  }
  for (i = 0; i < 4; i++) h[i] = run(fns[i], now_us, 2000, &ns[i]);
  for (i = 0; i < 4; i++) {
    len += snprintf(out + len, (size_t)(n - len), "%s %u ns%s; ", nm[i], (unsigned)ns[i], h[i] == h[0] ? "" : " MISMATCH");
    if (len >= n) break;
  }
  {
    float xs[64], acc = 0.0f;
    uint64_t t0, t1, t2, t3;
    int r;
    for (i = 0; i < 64; i++) {
      x = x * 1664525u + 1013904223u;
      xs[i] = ((int)(x >> 8) % 2001 - 1000) / 160.0f; /* +-6.25 rad */
    }
    t0 = now_us();
    for (r = 0; r < 2000; r++) for (i = 0; i < 64; i++) acc += pc_sinf(xs[i]) + pc_cosf(xs[i]);
    t1 = now_us();
    for (r = 0; r < 2000; r++) for (i = 0; i < 64; i++) acc += pc_fast_sincos_core(xs[i], 0) + pc_fast_sincos_core(xs[i], 1);
    t2 = now_us();
    t3 = (uint64_t)(acc != 12345.678f);
    len += snprintf(out + len, (size_t)(n - len), "sin+cos pair: pc_sinf/pc_cosf %u ns, cephes float %u ns%s", (unsigned)(((t1 - t0) * 1000ull) / (2000 * 64)),
                    (unsigned)(((t2 - t1) * 1000ull) / (2000 * 64)), t3 ? "" : "!");
  }
  return len;
}
#else
int melee_mtx_bench(uint64_t (*now_us)(void), char* out, int n) {
  (void)now_us; (void)out; (void)n;
  return 0;
}
#endif
