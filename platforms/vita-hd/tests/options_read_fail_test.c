/* SPDX-License-Identifier: GPL-3.0-or-later */
/* options.c with a card that does not give settings.bin: nothing is written over it, and it is used once it reads again (card_read_fail_test.c). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include "bootui.h"
#include "bootui_vita.h"

static int test_ask(int err, const char* detail, int can_continue) { (void) err; (void) detail; (void) can_continue; return 1; }
#define melee_bootui_error test_ask
#include "../src/options.c"

static const char* s_fail;
static int s_fail_left;
int melee_vita_test_read_fail(const char* path)
{
    if (s_fail == NULL || s_fail_left == 0 || strstr(path, s_fail) == NULL) return 0;
    if (s_fail_left > 0) --s_fail_left;
    return 1;
}
void melee_vita_test_sleep(unsigned ms) { (void) ms; }

#define CHECK(x) do { if (!(x)) { printf("FAIL line %d: %s\n", __LINE__, #x); exit(1); } } while (0)

static int start(void (*fn)(void))
{
    int st = 0;
    const pid_t pid = fork();
    if (pid == 0) { fn(); exit(0); }
    CHECK(pid > 0 && waitpid(pid, &st, 0) == pid && WIFEXITED(st));
    return WEXITSTATUS(st);
}
static void set_zoom(int z)
{
    MeleeOptions o = *melee_options_get();
    o.camera_zoom = z;
    melee_options_set(&o);
}
static void write_two(void)
{
    MeleeOptions o = *melee_options_get();
    o.camera_zoom = 110;
    o.cache_mb = 32;
    melee_options_set(&o);
    o.camera_zoom = 120;
    o.cache_mb = 24;
    melee_options_set(&o);
}   /* .bak holds 110 / 32 MiB, live holds 120 / 24 MiB */
static void one_bad_open(void) { s_fail = "settings.bin"; s_fail_left = 1; CHECK(melee_options_get()->camera_zoom == 120 && melee_options_cache_mb() == 24); }
static void never(void)
{
    s_fail = "settings.bin"; s_fail_left = -1;
    CHECK(melee_options_get()->camera_zoom == 100 && melee_options_cache_mb() == 48);
    melee_options_report();
    set_zoom(90);
    set_zoom(95);
}
static void heals(void)
{
    s_fail = "settings.bin"; s_fail_left = -1;
    CHECK(melee_options_get()->camera_zoom == 100 && melee_options_cache_mb() == 48);
    s_fail_left = 0;
    melee_options_report();
    /* RISK 7: both settings and cache_mb recover cleanly after boot Try-Again */
    CHECK(melee_options_get()->camera_zoom == 120 && melee_options_cache_mb() == 24);
}
static void heals_with_config_txt(void)
{
    FILE* f;
    s_fail = "settings.bin"; s_fail_left = -1;
    CHECK(melee_options_get()->camera_zoom == 100 && melee_options_cache_mb() == 48);
    /* Card recovers and config.txt (with cache_mb=20) becomes readable before Try-Again */
    f = fopen(MELEE_OPTIONS_CONFIG_PATH, "w");
    CHECK(f != NULL);
    fputs("cache_mb=20\n", f);
    fclose(f);
    s_fail_left = 0;
    melee_options_report();
    CHECK(melee_options_get()->camera_zoom == 120 && melee_options_cache_mb() == 20);
}
static void check_newest(void) { CHECK(melee_options_get()->camera_zoom == 120 && melee_options_cache_mb() == 24); }

int main(void)
{
    CHECK(system("rm -rf '" MELEE_HD_ROOT "' && mkdir -p '" MELEE_HD_ROOT "'") == 0);
    CHECK(start(write_two) == 0);
    CHECK(start(one_bad_open) == 0);
    CHECK(start(never) == 0 && start(check_newest) == 0);
    CHECK(start(heals) == 0);
    CHECK(start(heals_with_config_txt) == 0);
    CHECK(system("rm -rf '" MELEE_HD_ROOT "'") == 0);
    printf("options: an unreadable settings file is left as it is (incl. RISK 7 cache_mb recovery): OK\n");
    return 0;
}
