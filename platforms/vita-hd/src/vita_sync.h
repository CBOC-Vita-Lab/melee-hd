/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Mutex / semaphore / thread over the Vita kernel (role table placement) or pthreads (host tests).  Used by the disc layer only; the older
 * melee-Vita files keep their direct sceKernel calls. */
#ifndef MELEE_HD_VITA_SYNC_H
#define MELEE_HD_VITA_SYNC_H

#include "vita_cores.h"
#include <stdint.h>
#include <stdlib.h>

#ifdef __vita__
#include <psp2/kernel/threadmgr.h>
#ifdef SCE_KERNEL_ATTR_THREAD_PRIO
#define MELEE_SYNC_LWMUTEX_ATTR SCE_KERNEL_ATTR_THREAD_PRIO
#else
#define MELEE_SYNC_LWMUTEX_ATTR 0
#endif
typedef struct { SceKernelLwMutexWork w; int ready; } mt_mutex;
static inline void mt_mutex_init(mt_mutex* m)
{
    m->ready = sceKernelCreateLwMutex(&m->w, "melee_lw", MELEE_SYNC_LWMUTEX_ATTR, 0, NULL) >= 0 ? 1 : 0;
}
static inline void mt_mutex_destroy(mt_mutex* m)
{
    if (m->ready) {
        sceKernelDeleteLwMutex(&m->w);
        m->ready = 0;
    }
}
static inline void mt_mutex_lock(mt_mutex* m) { if (m->ready) sceKernelLockLwMutex(&m->w, 1, NULL); }
static inline void mt_mutex_unlock(mt_mutex* m) { if (m->ready) sceKernelUnlockLwMutex(&m->w, 1); }
typedef SceUID mt_sem;
static inline void mt_sem_init(mt_sem* s, int initial) { *s = sceKernelCreateSema("melee_sem", 0, initial, 1 << 20, NULL); }
static inline void mt_sem_destroy(mt_sem* s)
{
    if (*s >= 0) {
        sceKernelDeleteSema(*s);
        *s = -1;
    }
}
static inline void mt_sem_wait(mt_sem* s) { if (*s >= 0) sceKernelWaitSema(*s, 1, NULL); }
static inline void mt_sem_post(mt_sem* s) { if (*s >= 0) sceKernelSignalSema(*s, 1); }
typedef struct { MeleeRole role; void (*fn)(void*); void* arg; } mt_boot;
static int mt_entry(SceSize n, void* p)
{
    mt_boot b = *(mt_boot*) p;
    (void) n;
    melee_cores_place_self(b.role);
    b.fn(b.arg);
    return sceKernelExitDeleteThread(0);
}
static inline int mt_thread_start(const char* name, MeleeRole role, void (*fn)(void*), void* arg)
{
    mt_boot boot = { role, fn, arg };
    SceUID t = sceKernelCreateThread(name, mt_entry, melee_cores_priority(role), 64 * 1024, 0, melee_cores_mask(role), NULL);
    if (t < 0) return -1;
    if (sceKernelStartThread(t, sizeof(boot), &boot) < 0) {
        sceKernelDeleteThread(t);
        return -1;
    }
    return 0;
}
#else
#include <pthread.h>
#include <semaphore.h>
typedef struct { pthread_mutex_t m; int ready; } mt_mutex;
static inline void mt_mutex_init(mt_mutex* m) { m->ready = pthread_mutex_init(&m->m, NULL) == 0 ? 1 : 0; }
static inline void mt_mutex_destroy(mt_mutex* m)
{
    if (m->ready) {
        pthread_mutex_destroy(&m->m);
        m->ready = 0;
    }
}
static inline void mt_mutex_lock(mt_mutex* m) { if (m->ready) pthread_mutex_lock(&m->m); }
static inline void mt_mutex_unlock(mt_mutex* m) { if (m->ready) pthread_mutex_unlock(&m->m); }
typedef sem_t mt_sem;
static inline void mt_sem_init(mt_sem* s, int initial) { sem_init(s, 0, (unsigned) initial); }
static inline void mt_sem_destroy(mt_sem* s) { sem_destroy(s); }
static inline void mt_sem_wait(mt_sem* s) { sem_wait(s); }
static inline void mt_sem_post(mt_sem* s) { sem_post(s); }
typedef struct { void (*fn)(void*); void* arg; } mt_boot;
static void* mt_entry(void* p)
{
    mt_boot b = *(mt_boot*) p;
    free(p);
    b.fn(b.arg);
    return NULL;
}
static inline int mt_thread_start(const char* name, MeleeRole role, void (*fn)(void*), void* arg)
{
    pthread_t t;
    mt_boot* b = malloc(sizeof(*b));
    (void) name; (void) role;
    if (!b) return -1;
    b->fn = fn; b->arg = arg;
    if (pthread_create(&t, NULL, mt_entry, b) != 0) { free(b); return -1; }
    pthread_detach(t);
    return 0;
}
#endif

#endif
