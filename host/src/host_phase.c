/* Host-only game-thread phase timer: CPU time of the simulation tick (HSD_GObj_RunProcs) and of the draw walk
 * (HSD_GObj_80390FC0), linked with -Wl,--wrap on those two functions. Thread CPU time, so a loaded machine does
 * not inflate it. Summary at exit: MELEE_HOST_PHASE=1 prints it (the first 120 pictures are skipped). */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

void __real_HSD_GObj_RunProcs(void);
void __real_HSD_GObj_80390FC0(void);
void host_tour_tick(void);

#define MAXN 20000
static float s_upd[MAXN], s_drw[MAXN];
static unsigned s_nu, s_nd, s_reg;
static double s_ut, s_dt;

static double cpu_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts);
    return ts.tv_sec * 1e3 + ts.tv_nsec / 1e6;
}
static int cmpf(const void* a, const void* b) { float x = *(const float*)a, y = *(const float*)b; return x < y ? -1 : x > y; }
static void stat(const char* n, float* v, unsigned cnt, unsigned skip, unsigned perpic) {
    (void)perpic;
    if (cnt <= skip + 2) return;
    unsigned m = cnt - skip;
    float* c = malloc(m * sizeof(float));
    memcpy(c, v + skip, m * sizeof(float));
    qsort(c, m, sizeof(float), cmpf);
    double s = 0;
    for (unsigned i = 0; i < m; i++) s += c[i];
    fprintf(stderr, "phase: %-6s n=%u mean %.4f ms  p50 %.4f  p95 %.4f  max %.4f\n", n, m, s / m, c[m / 2], c[(unsigned)(m * 0.95)], c[m - 1]);
    free(c);
}
static void summary(void) {
    if (!getenv("MELEE_HOST_PHASE")) return;
    stat("update", s_upd, s_nu, s_nu > 240 ? 120 : 0, 0);
    stat("draw", s_drw, s_nd, s_nd > 240 ? 120 : 0, 0);
    unsigned k = s_nd > 240 ? 120 : 0;
    if (s_nd > k + 2 && s_nu > k + 2) {
        double a = 0, b = 0;
        for (unsigned i = k; i < s_nu; i++) a += s_upd[i];
        for (unsigned i = k; i < s_nd; i++) b += s_drw[i];
        fprintf(stderr, "phase: game thread (update/tick + draw/picture) = %.4f + %.4f ms; ticks %u pictures %u\n",
                a / (s_nu - k), b / (s_nd - k), s_nu, s_nd);
    }
}
static void reg(void) { if (!s_reg) { s_reg = 1; atexit(summary); } }

void __wrap_HSD_GObj_RunProcs(void) {
    reg();
    double t = cpu_ms();
    __real_HSD_GObj_RunProcs();
    if (s_nu < MAXN) s_upd[s_nu++] = (float)(cpu_ms() - t);
    host_tour_tick();   /* host_tour.c: the shader harvest's guide (off unless its variables are set) */
}
void __wrap_HSD_GObj_80390FC0(void) {
    reg();
    double t = cpu_ms();
    __real_HSD_GObj_80390FC0();
    if (s_nd < MAXN) s_drw[s_nd++] = (float)(cpu_ms() - t);
}
