/* The loading screen's progress (weighted steps, percentage, compile overlay) and the "not getting anywhere" watch, on a simulated clock. */
#include "bootui_ctl.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static double T;
static unsigned nshow;
static int btn, aborted, files_done, files_total = 24;
static int steps_logged, stuck_logged, slow_logged;
static double now_s(void) { return T; }
static void show(const uint32_t* px) { (void) px; ++nshow; }
static int buttons(void) { int b = btn; btn = 0; return b; }
static void sl(unsigned ms) { T += ms / 1000.0; bootui_ctl_tick(); }
static void pw(void) {}
static void fatal(int on) { (void) on; }
static float cf(void) { return -1.f; }
static void lg(const char* l)
{
    if (getenv("V")) printf("  %s\n", l);
    if (strstr(l, "[boot-t]")) ++steps_logged;
    if (strstr(l, "STUCK")) ++stuck_logged;
    if (strstr(l, "no progress for")) ++slow_logged;
}
static void counts(int* d, int* t) { *d = files_done; *t = files_total; }
static void abort_boot(const char* why) { (void) why; ++aborted; }
static BootUiOps ops = { now_s, show, buttons, sl, pw, fatal, cf, lg, counts, abort_boot };

static void run(double secs) { const double end = T + secs; while (T < end) { bootui_ctl_tick(); T += 0.033; } }

int main(void)
{
    BootUiConfig c;
    float v;
    setvbuf(stdout, NULL, _IONBF, 0);
    /* 1. the weights: shares of a typical start add up, the compile step has none of its own */
    {
        float sum = 0.f;
        int s;
        for (s = 0; s < BUI_STAGE_COUNT; ++s) sum += bootui_stage_weight(s);
        assert(sum > 4.f && sum < 14.f);
        assert(bootui_stage_weight(BUI_STAGE_SHADERS) == 0.f);
        for (s = 0; s < BUI_STAGE_COUNT; ++s) assert(bootui_stage_label(s) && bootui_stage_label(s)[0]);
    }
    /* 2. a normal start: the bar never goes back, no step is wider than its share, the file count lifts it, the end is 100 % */
    {
        BootUiProgress p;
        double t = 0.0;
        float prev = 0.f;
        int st;
        bootui_progress_init(&p, t);
        for (st = 1; st < BUI_STAGE_COUNT; ++st) {
            const double len = st == BUI_STAGE_FILES ? 3.0 : bootui_stage_weight(st - 1);
            double u;
            for (u = 0; u < len; u += 0.033) { t += 0.033; v = bootui_progress_value(&p, t); assert(v >= prev - 1e-6f && v <= 1.f); prev = v; }
            bootui_progress_stage(&p, t, st);
            if (st == BUI_STAGE_FILES) { bootui_progress_fraction(&p, t, 0.5f); }
        }
        v = bootui_progress_value(&p, t);
        assert(v > 0.6f);                         /* most of the bar is done when the last step starts */
        bootui_progress_finish(&p, t);
        for (st = 0; st < 40; ++st) { t += 0.033; prev = bootui_progress_value(&p, t); }
        assert(prev == 1.f);
    }
    /* 3. a compile: the bar follows the count, stays under 97 %, never goes back, and resumes when the compile stops */
    {
        BootUiProgress p;
        double t = 0.0;
        float prev = 0.f;
        unsigned n;
        bootui_progress_init(&p, t);
        bootui_progress_stage(&p, t, BUI_STAGE_GAME);
        for (n = 1; n <= 450; ++n) {
            int k;
            if (n == 1) bootui_progress_compiling(&p, t);
            bootui_progress_fraction(&p, t, (float) n / (float) (n + 225u + 1u) * 1.2f);
            for (k = 0; k < 6; ++k) { t += 0.033; v = bootui_progress_value(&p, t); assert(v >= prev - 1e-6f && v < 0.98f); prev = v; }
        }
        assert(prev > 0.5f);
        bootui_progress_compile_done(&p, t);
        bootui_progress_stage(&p, t, BUI_STAGE_FILES);
        for (n = 0; n < 200; ++n) { t += 0.033; v = bootui_progress_value(&p, t); assert(v >= prev - 1e-6f); prev = v; }
    }
    /* 4. the controller: step lines in the log, the files detail, a clean start */
    bootui_ctl_defaults(&c);
    T = 0.5; bootui_ctl_init(&ops, &c);
    run(1); bootui_ctl_stage(BUI_STAGE_DISC); run(1); bootui_ctl_stage(BUI_STAGE_GRAPHICS); run(1); bootui_ctl_stage(BUI_STAGE_PACK); run(1);
    bootui_ctl_stage(BUI_STAGE_GAME); run(1); bootui_ctl_stage(BUI_STAGE_FILES);
    for (files_done = 0; files_done <= files_total; ++files_done) run(0.1);
    assert(steps_logged >= 5);
    assert(stuck_logged == 0 && slow_logged == 0);
    bootui_ctl_game_ready(); { int i; for (i = 0; i < 150; ++i) { (void) bootui_ctl_present_filter(); bootui_ctl_tick(); T += 0.033; } }
    assert(!bootui_ctl_owned());
    bootui_ctl_shutdown();
    /* 5. nothing moves for minutes: a note at 45 s, the stuck screen at 240 s; "keep waiting" goes on, the clock starts again; Exit ends the process */
    steps_logged = stuck_logged = slow_logged = 0; files_done = 0;
    bootui_ctl_defaults(&c);
    T = 100.0; bootui_ctl_init(&ops, &c);
    bootui_ctl_stage(BUI_STAGE_GAME);
    run(60); assert(slow_logged == 1 && stuck_logged == 0);
    run(190); assert(stuck_logged == 1);            /* t = 250 s without progress */
    btn = 1; run(1.0); btn = 1; run(0.5);           /* cross: keep waiting (after the screen's own 0.5 s of grace) */
    assert(aborted == 0 && bootui_ctl_owned());
    run(100); assert(stuck_logged == 1);            /* the clock restarted */
    run(150); assert(stuck_logged == 2);
    btn = 2; run(1.0); btn = 2; run(0.5);           /* circle: exit */
    assert(aborted == 1);
    bootui_ctl_shutdown();
    /* 6. progress keeps the watch quiet: a slow compile that does move is never "stuck" */
    stuck_logged = slow_logged = 0;
    bootui_ctl_defaults(&c);
    T = 500.0; bootui_ctl_init(&ops, &c);
    bootui_ctl_stage(BUI_STAGE_GAME);
    { unsigned n; for (n = 1; n <= 40; ++n) { bootui_ctl_shader_compiled(n); run(20.0); } }   /* 800 s, a shader every 20 s */
    assert(stuck_logged == 0 && slow_logged == 0);
    bootui_ctl_shutdown();
    /* 7. time in the background (the process clock jumps between two turns of the screen thread) is not "no progress" */
    stuck_logged = slow_logged = 0;
    bootui_ctl_defaults(&c);
    T = 2000.0; bootui_ctl_init(&ops, &c);
    bootui_ctl_stage(BUI_STAGE_GAME);
    run(20); T += 900.0; run(20);
    assert(stuck_logged == 0 && slow_logged == 0);
    run(220); assert(stuck_logged == 1);            /* 240 s of running without progress still counts */
    /* 8. ... and it does not answer an error screen for the player (the default of one that cannot continue is Exit) */
    aborted = 0;
    T += 5000.0; run(1.0); assert(aborted == 0 && bootui_ctl_owned());
    T += 5000.0; run(1.0); assert(aborted == 0 && bootui_ctl_owned());
    btn = 1; run(1.0); assert(aborted == 0);
    bootui_ctl_shutdown();
    printf("bootui load test ok (%u pictures)\n", nshow);
    return 0;
}
