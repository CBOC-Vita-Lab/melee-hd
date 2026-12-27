/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Vita side of the skin worker (docs/SKIN_WORKER.md in the repository root; the worker itself is platform neutral:
 * src/sysdolphin/baselib/skin_worker.c).  This file only gives it a thread on the role table's core, a counting semaphore and a
 * clock, and reads the switches. */
#include "skin_worker_ops.h"
#include "vita_cores.h"
#include "vita_log.h"
#include "vita_options.h"

#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>
#include <stdlib.h>

/* Weak: a game archive built with MELEE_NO_SKIN_WORKER simply has none of these. */
extern void melee_skin_set_thread_ops(const MeleeSkinThreadOps*) __attribute__((weak));
extern void melee_skin_set_mode(int) __attribute__((weak));
extern void melee_skin_set_plink_mask(unsigned) __attribute__((weak));
extern void melee_skin_set_log(void (*)(const char*)) __attribute__((weak));

static SceUID s_thread = -1;
static SceUID s_sema = -1;
static void (*s_entry)(void*);
static void* s_arg;

static int skin_thread_main(SceSize args, void* argp)
{
    (void) args;
    (void) argp;
    /* Role SKIN: cores 1+2 (helpers) by default, core 3 only with core3_skin=1 and a proven fourth core. */
    melee_cores_place_self(MELEE_ROLE_SKIN);
    s_entry(s_arg);
    return sceKernelExitDeleteThread(0);
}

static int skin_start(void (*entry)(void*), void* arg)
{
    s_entry = entry;
    s_arg = arg;
    s_sema = sceKernelCreateSema("melee skin", 0, 0, 8, NULL);
    if (s_sema < 0) return -1;
    s_thread = sceKernelCreateThread("melee skin", skin_thread_main, melee_cores_priority(MELEE_ROLE_SKIN), 64 * 1024, 0,
                                     melee_cores_mask(MELEE_ROLE_SKIN), NULL);
    if (s_thread < 0) {
        sceKernelDeleteSema(s_sema);
        s_sema = -1;
        return -1;
    }
    if (sceKernelStartThread(s_thread, 0, NULL) < 0) {
        sceKernelDeleteThread(s_thread);
        s_thread = -1;
        sceKernelDeleteSema(s_sema);
        s_sema = -1;
        return -1;
    }
    return 0;
}

static int skin_sleep(void)
{
    return sceKernelWaitSema(s_sema, 1, NULL) >= 0;
}

static void skin_wake(void)
{
    sceKernelSignalSema(s_sema, 1);
}

static uint64_t skin_now_us(void)
{
    return sceKernelGetProcessTimeWide();
}

static void skin_log_line(const char* line)
{
    melee_vita_log_info("%s", line);
}

/* Once, from platform init after melee_options_load() and melee_cores_init().  config.txt (or the environment in host tests):
 *   MELEE_SKIN_WORKER=0|1|2   off (default) | on | verify (compute both, use the original, log mismatches)
 *   MELEE_SKIN_PLINKS=<hex>   which GObj p_links to pre-blend, default 100 (fighters = p_link 8); 300 adds items
 *   core3_skin=1              let the worker ask for the fourth core (default: shares cores 1+2) */
void melee_hd_skin_init(void)
{
    static const MeleeSkinThreadOps ops = { skin_start, skin_sleep, skin_wake, skin_now_us };
    const char* plinks;
    if (melee_skin_set_thread_ops == NULL) return;
    melee_skin_set_thread_ops(&ops);
    melee_skin_set_log(skin_log_line);
    melee_skin_set_mode(melee_cfg_int("MELEE_SKIN_WORKER", 0));
    plinks = melee_cfg_get("MELEE_SKIN_PLINKS");
    if (plinks != NULL) melee_skin_set_plink_mask((unsigned) strtoul(plinks, NULL, 16));
    melee_vita_log_info("[SKIN] mode %d (MELEE_SKIN_WORKER)", melee_cfg_int("MELEE_SKIN_WORKER", 0));
}
