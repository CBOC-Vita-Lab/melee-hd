/* SPDX-License-Identifier: GPL-3.0-or-later */
/* vita_log.c (test build): buffered lines reach the file in order, also past the buffer size and from two threads; an error is on the card at once;
 * a file that stops taking writes (the console's sleep) is opened again with nothing lost.  usage: built by run_tests.sh with MELEE_HD_ROOT in /tmp. */
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "vita_log.h"
#include "vita_paths.h"
#include "vita_run_end.h"

static int s_fail;
int melee_vita_test_log_write_fail(void) { if (s_fail == 0) return 0; --s_fail; return 1; }

#define CHECK(x) do { if (!(x)) { printf("FAIL line %d: %s\n", __LINE__, #x); exit(1); } } while (0)
#define N 4000

static void* writer(void* arg)
{
    for (int i = 0; i < N; ++i) melee_vita_log_info("%c line %05d ....................................", *(const char*) arg, i);
    return NULL;
}

static int count(const char* what)
{
    static char line[1024];
    FILE* f = fopen(MELEE_HD_LOG, "rb");
    int n = 0;
    CHECK(f != NULL);
    while (fgets(line, sizeof line, f)) if (strstr(line, what)) ++n;
    fclose(f);
    return n;
}

int main(void)
{
    pthread_t a, b;
    int next_a = 0, next_b = 0, i;
    char line[1024];
    FILE* f;
    CHECK(system("rm -rf '" MELEE_HD_ROOT "' && mkdir -p '" MELEE_HD_ROOT "'") == 0);
    CHECK(melee_vita_log_start() == 0);
    melee_vita_log_info("buffered");
    CHECK(count("buffered") == 0);
    melee_vita_log_err("boom");
    CHECK(count("buffered") == 1 && count("[ERR] boom") == 1);
    CHECK(pthread_create(&a, NULL, writer, "A") == 0 && pthread_create(&b, NULL, writer, "B") == 0);
    for (i = 0; i < 200; ++i) melee_vita_log_flush();
    pthread_join(a, NULL);
    pthread_join(b, NULL);
    melee_vita_log_flush();
    CHECK((f = fopen(MELEE_HD_LOG, "rb")) != NULL);
    while (fgets(line, sizeof line, f)) {
        int k;
        if (sscanf(line, "A line %d", &k) == 1) CHECK(k == next_a++);
        else if (sscanf(line, "B line %d", &k) == 1) CHECK(k == next_b++);
    }
    fclose(f);
    CHECK(next_a == N && next_b == N);
    s_fail = 1;
    melee_vita_log_warn("after the wake");
    CHECK(count("after the wake") == 1 && count("A line") == N);
    melee_vita_log_info("last words");
    melee_vita_log_stop();
    CHECK(count("last words") == 1);
    /* A run closed from the home screen leaves only the "to the background" line: the next start says so.  One that came back does not. */
    CHECK(melee_vita_log_start() == 0);
    melee_vita_log_boot(MELEE_LOG_AWAY " (free memory: 1 KiB)");
    melee_vita_log_stop();
    CHECK(melee_vita_log_start() == 0);
    CHECK(count("was closed while in the background") == 1);
    melee_vita_log_boot(MELEE_LOG_AWAY);
    melee_vita_log_boot(MELEE_LOG_BACK " after 5 s");
    melee_vita_log_stop();
    CHECK(melee_vita_log_start() == 0);
    CHECK(count("was closed while in the background") == 0);
    melee_vita_log_boot(MELEE_LOG_AWAY);
    melee_vita_log_boot(MELEE_LOG_KEPT " 50 turns after it went away");
    melee_vita_log_stop();
    CHECK(melee_vita_log_start() == 0);
    CHECK(count("was closed while in the background") == 0);
    melee_vita_log_stop();
    CHECK(system("rm -rf '" MELEE_HD_ROOT "'") == 0);
    printf("log: buffered in order, errors at once, reopened after a dead file: OK\n");
    return 0;
}
