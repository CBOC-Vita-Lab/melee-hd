#ifndef SYSDOLPHIN_BASELIB_SKIN_WORKER_OPS_H
#define SYSDOLPHIN_BASELIB_SKIN_WORKER_OPS_H

/* Platform seam of the skin worker (docs/SKIN_WORKER.md).  Deliberately free of game headers so a platform layer
 * (platforms/vita-hd/src/skin_worker_vita.c) can fill it in without pulling the decomp's types in.
 *
 * The worker needs one thread that sleeps until woken.  Everything else (job ring, snapshots, fallbacks) is
 * platform-neutral and lives in skin_worker.c. */
#include <stdint.h>

typedef struct MeleeSkinThreadOps {
    /* Create and start the worker thread, which runs entry(arg) until entry returns.  0 on success. */
    int (*start)(void (*entry)(void* arg), void* arg);
    /* Worker side: block until wake() has been called more times than sleep() returned.  Return 0 to make the worker exit. */
    int (*sleep)(void);
    /* Game thread: let the worker run (counting, never lost). */
    void (*wake)(void);
    /* Monotonic microseconds, for the bounded waits of the game thread. */
    uint64_t (*now_us)(void);
} MeleeSkinThreadOps;

/* Register the platform's thread (call once, before the first frame).  Without a registration the host harness uses pthreads;
 * on a platform that has neither the worker stays off. */
void melee_skin_set_thread_ops(const MeleeSkinThreadOps* ops);
/* 0 = off, 1 = on, 2 = verify (compute both, use the original, compare bit for bit).  Overrides MELEE_SKIN_WORKER. */
void melee_skin_set_mode(int mode);
/* Where messages go (default stderr). */
void melee_skin_set_log(void (*sink)(const char* line));

#endif
