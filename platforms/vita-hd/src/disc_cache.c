/* SPDX-License-Identifier: GPL-3.0-or-later */
/* In-RAM file cache over the disc layer.  New for Melee HD.  Reference: melee-pc src/pc/file_cache.cpp (whole-file LRU with a pinned set and a
 * prewarm thread); differences: byte budget (not a % of system RAM), keyed by disc offset (the game's own addressing), lock held only for the
 * copy, loaded by one worker on the DVD role (core 3 only with core3_dvd=1), and explicit match / menu preload entry points. */
#include "vita_disc.h"
#include "vita_io.h"
#include "vita_options.h"
#include "vita_sync.h"

#include <stdatomic.h>
#ifndef __vita__
#include <time.h>
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

/* bootui_vita.c: the loading screen after the boot says what a long wait is for (weak: the host tests link without it) */
void melee_bootui_step_text(const char* text) __attribute__((weak));
/* disc.c: foreground SDIO yield gate and background read path (weak: safe if linked standalone) */
int melee_disc_fg_active(void) __attribute__((weak));
int32_t melee_disc_read_bg(void* out, uint32_t len, uint32_t offset) __attribute__((weak));

/* What a file the game is waiting for means to a player ("Preparing stage...").  Only the big ones, so the words do not flicker. */
static const char* friendly_step(const char* path, uint32_t size)
{
    const char* n = strrchr(path, '/');
    n = n ? n + 1 : path;
    if (size < (256u << 10)) return NULL;
    if (n[0] == 'G' && n[1] == 'r') return "Preparing stage...";
    if (n[0] == 'P' && n[1] == 'l' && strncmp(n, "PlCo", 4) != 0) return "Loading fighters...";
    if (n[0] == 'M' && n[1] == 'n') return "Loading menu...";
    if (n[0] == 'M' && n[1] == 'v') return "Loading movie...";
    return NULL;
}

#ifdef __vita__
#include <malloc.h>
extern unsigned int _newlib_heap_size_user;
#endif

#define MAX_SLOTS 256
#define QUEUE_CAP 64
#define CHUNK (128u * 1024u)         /* steady-state chunk size once DVDInit() is live (shares SDIO cleanly with foreground reads) */
#define CHUNK_EARLY (512u * 1024u)   /* large sequential reads before DVDInit() starts (during vglInit's ~1.9 s idle-SDIO window) */
#define HEAP_RESERVE (24ull << 20)   /* the cache never takes the last 24 MiB of the libc heap: the game, vgx and the skin worker need it */
#ifdef __vita__
#define HEAP_PROBE_INTERVAL_US (1500ull * 1000ull)   /* re-walk the newlib heap at most once per 1.5 s */
#define HEAP_PROBE_RETRY_US    (100ull * 1000ull)    /* worker-only refresh floor when headroom looks tight */
#endif

/* A cached file's bytes.  Readers copy OUT of the lock: they hold a reference, an eviction while they copy only marks the block dead and the last
 * reader frees it.  (A multi-MiB memcpy under the one lock used to stall the game's DVD thread, the worker and the stats.) */
typedef struct { uint8_t* data; uint32_t size; uint32_t refs; int dead; } Blk;
typedef struct { uint32_t offset, size; Blk* blk; int pinned; uint64_t last_use; } Slot;
typedef struct { char path[96]; int pinned; } Job;

static Slot s_slot[MAX_SLOTS];
static int s_slot_count;
static atomic_int s_slot_count_pub;
static uint64_t s_budget, s_used, s_clock;
static uint32_t s_chunk = CHUNK;
static int s_chunk_override;
static atomic_int s_dvd_live;
static mt_mutex s_lock;
static mt_sem s_sem;
static int s_sync_ready;
static Job s_queue[QUEUE_CAP];
static int s_qhead, s_qcount;
static atomic_int s_busy;
static _Atomic int s_ready;
static int s_worker_started, s_menus_queued;
static MeleeDiscCacheStats s_stats;
static uint64_t (*s_heap_probe)(void);
#ifdef __vita__
static atomic_uint s_heap_free_cached;
static atomic_ullong s_heap_free_us;
#endif
static uint64_t s_mark_us, s_mark_hit_bytes, s_mark_miss_bytes;
static uint32_t s_mark_hits, s_mark_misses;
static MeleeDiscIoStats s_mark_io;

/* Synchronous boot audio files loaded sequentially by lbaudio_ax.c during boot: queued unpinned at the front so they warm during vglInit. */
static const char* const k_boot_audio_files[] = {
    "main.ssm", "smash2.sem", "nr_name.ssm", "pokemon.ssm", "end.ssm", "nr_title.ssm",
};

/* Pinned menu/common files in real boot access order.  localized = 1 appends ".usd" on US discs (usa.ini present) or ".dat" on JP discs,
 * avoiding loading ~8.5 MiB of unused opposite-locale archives. */
static const struct { const char* name; int localized; } k_menu_files[] = {
    { "LbRb.dat",     0 },
    { "EfMnData.dat", 0 },
    { "EfCoData.dat", 0 },
    { "ItCo",         1 },   /* (the English game loads ItCo.usd, not ItCo.dat) */
    { "IfAll",        1 },
    { "LbMcGame",     1 },
    { "NtMemAc",      1 },
    { "PlCo.dat",     0 },
    { "SdMenu",       1 },
    { "MnMaAll",      1 },
    { "MnSlChr",      1 },
    { "MnSlMap",      1 },
    { "MnExtAll",     1 },
    { "SdSlChr",      1 },
    { "SdIntro.dat",  0 },
    { "GmPause",      1 },
    { "IfCoGet.dat",  0 },
    { "LbBf.dat",     0 },
};

void melee_disc_cache_set_dvd_live(int live)
{
    atomic_store_explicit(&s_dvd_live, live ? 1 : 0, memory_order_release);
}

#ifdef __vita__
static uint64_t heap_free_refresh(void)
{
    const struct mallinfo mi = mallinfo();
    const unsigned int used = (unsigned int) mi.uordblks;
    const unsigned int avail = used < _newlib_heap_size_user ? _newlib_heap_size_user - used : 0u;
    atomic_store(&s_heap_free_cached, avail);
    atomic_store(&s_heap_free_us, (unsigned long long) mio_now_us());
    return (uint64_t) avail;
}
#endif

static void heap_free_note_alloc(uint32_t size)
{
#ifdef __vita__
    unsigned int cur;
    if (atomic_load(&s_heap_free_us) == 0ull) return;
    cur = atomic_load(&s_heap_free_cached);
    for (;;) {
        const unsigned int next = cur > (unsigned int) size ? cur - (unsigned int) size : 0u;
        if (atomic_compare_exchange_weak(&s_heap_free_cached, &cur, next)) break;
    }
#else
    (void) size;
#endif
}

static void heap_free_note_free(uint32_t size)
{
#ifdef __vita__
    unsigned int cur;
    const unsigned int cap = _newlib_heap_size_user;
    if (atomic_load(&s_heap_free_us) == 0ull) return;
    cur = atomic_load(&s_heap_free_cached);
    for (;;) {
        const unsigned int next = ((uint64_t) cur + (uint64_t) size) < (uint64_t) cap
                                      ? cur + (unsigned int) size
                                      : cap;
        if (atomic_compare_exchange_weak(&s_heap_free_cached, &cur, next)) break;
    }
#else
    (void) size;
#endif
}

/* Free bytes of the libc heap (the heap the disc cache lives in, 160 MiB on the Vita), or UINT64_MAX when unknown (host).
 * Throttles mallinfo() on Vita so repeated probes do not walk the 160 MiB newlib heap on every file. */
static uint64_t heap_free(void)
{
    if (s_heap_probe) return s_heap_probe();
#ifdef __vita__
    {
        const uint64_t now = mio_now_us();
        const uint64_t last = (uint64_t) atomic_load(&s_heap_free_us);
        if (last != 0u && now >= last && (now - last) < HEAP_PROBE_INTERVAL_US)
            return (uint64_t) atomic_load(&s_heap_free_cached);
        return heap_free_refresh();
    }
#else
    return UINT64_MAX;
#endif
}

/* Core 0 fast-path probe: uses the cached heap free estimate so mid-match put_file() never walks the 160 MiB heap. */
static uint64_t heap_free_no_walk(void)
{
    if (s_heap_probe) return s_heap_probe();
#ifdef __vita__
    if (atomic_load(&s_heap_free_us) != 0ull)
        return (uint64_t) atomic_load(&s_heap_free_cached);
    return heap_free_refresh();
#else
    return UINT64_MAX;
#endif
}

static uint64_t headroom_from(uint64_t f)
{
    return f == UINT64_MAX ? UINT64_MAX : (f > HEAP_RESERVE ? f - HEAP_RESERVE : 0);
}

void melee_disc_cache_set_heap_probe(uint64_t (*probe)(void)) { s_heap_probe = probe; }

uint64_t melee_disc_cache_headroom_limit(void)
{
    return headroom_from(heap_free());
}

static void blk_destroy(Blk* b)
{
    if (!b) return;
    heap_free_note_free(b->size);
    free(b->data);
    free(b);
}

/* drop one reference's worth of ownership of a block that left the table (lock held, or no other thread can see it) */
static void blk_drop(Blk* b)
{
    if (!b) return;
    if (b->refs == 0) blk_destroy(b); else b->dead = 1;
}

static void blk_release(Blk* b)        /* reader done (lock NOT held) */
{
    int last;
    mt_mutex_lock(&s_lock);
    last = --b->refs == 0 && b->dead;
    mt_mutex_unlock(&s_lock);
    if (last) blk_destroy(b);
}

static inline int cache_is_ready(void)
{
    return atomic_load_explicit(&s_ready, memory_order_acquire) != 0;
}

static void busy_dec(void)
{
    int cur = atomic_load_explicit(&s_busy, memory_order_acquire);
    while (cur > 0) {
        if (atomic_compare_exchange_weak_explicit(&s_busy, &cur, cur - 1,
                                                  memory_order_acq_rel,
                                                  memory_order_acquire))
            break;
    }
}

void melee_disc_cache_init(uint64_t budget_bytes)
{
    if (cache_is_ready()) return;
    if (!s_sync_ready) {
        mt_mutex_init(&s_lock);
        mt_sem_init(&s_sem, 0);
        s_sync_ready = 1;
    }
    s_budget = budget_bytes ? budget_bytes : ((uint64_t) melee_options_cache_mb() << 20);
    {
        const char* cfg_kb = melee_cfg_get("MELEE_DISC_CHUNK_KB");
        const int kb = melee_cfg_int("MELEE_DISC_CHUNK_KB", (int) (CHUNK >> 10));
        s_chunk_override = (cfg_kb != NULL && cfg_kb[0] != '\0');
        s_chunk = kb >= 64 && kb <= 8192 ? (uint32_t) kb << 10 : CHUNK;
    }
    atomic_store_explicit(&s_dvd_live, 0, memory_order_release);
    s_used = s_clock = 0;
    s_mark_us = mio_now_us();
    s_mark_hits = s_mark_misses = 0; s_mark_hit_bytes = s_mark_miss_bytes = 0;
    memset(&s_mark_io, 0, sizeof(s_mark_io));
    s_slot_count = s_qhead = s_qcount = 0;
    atomic_store_explicit(&s_slot_count_pub, 0, memory_order_release);
    memset(&s_stats, 0, sizeof(s_stats));
    s_stats.budget = s_budget;
    atomic_store_explicit(&s_busy, 0, memory_order_release);
#ifdef __vita__
    atomic_store(&s_heap_free_us, 0ull);
    atomic_store(&s_heap_free_cached, 0u);
    if (!s_heap_probe) (void) heap_free_refresh();
#endif
    s_menus_queued = 0;
    atomic_store_explicit(&s_ready, 1, memory_order_release);
}

static atomic_int s_worker_alive;   /* 1 from the worker's start to its exit */

static void sleep_ms(unsigned ms)
{
#ifdef __vita__
    sceKernelDelayThread(ms * 1000u);
#else
    struct timespec ts = { 0, (long) ms * 1000000L };
    nanosleep(&ts, NULL);
#endif
}

void melee_disc_cache_shutdown(void)
{
    int i;
    int worker_still_alive;
    if (!cache_is_ready()) return;
    /* Stop the worker first and wait for it: melee_disc_unmount frees the file tables right after this, and a preload still reading
     * (melee_disc_read) or inserting its block would use them, or the freed slots, afterwards. */
    mt_mutex_lock(&s_lock);
    atomic_store_explicit(&s_ready, 0, memory_order_release);   /* the worker exits on its next wake: it checks cache_is_ready(); a load in progress gives up at its next chunk */
    s_qcount = 0;
    mt_mutex_unlock(&s_lock);
    if (s_worker_started) {
        int waited = 0;
        mt_sem_post(&s_sem);
        while (atomic_load_explicit(&s_worker_alive, memory_order_acquire) && waited < 10000) { sleep_ms(2); waited += 2; }
        if (atomic_load_explicit(&s_worker_alive, memory_order_acquire)) melee_disc_log("cache: the preload worker did not stop within 10 s");
    }
    worker_still_alive = atomic_load_explicit(&s_worker_alive, memory_order_acquire);
    s_worker_started = 0;
    mt_mutex_lock(&s_lock);
    for (i = 0; i < s_slot_count; ++i) blk_drop(s_slot[i].blk);
    s_slot_count = 0;
    atomic_store_explicit(&s_slot_count_pub, 0, memory_order_release);
    s_used = 0;
    mt_mutex_unlock(&s_lock);
    if (!worker_still_alive) {
        atomic_store_explicit(&s_busy, 0, memory_order_release);
        if (s_sync_ready) {
            mt_sem_destroy(&s_sem);
            mt_mutex_destroy(&s_lock);
            s_sync_ready = 0;
        }
    }
    atomic_store_explicit(&s_dvd_live, 0, memory_order_release);
}

static int find_slot(uint32_t offset, uint32_t size)
{
    int i;
    for (i = 0; i < s_slot_count; ++i)
        if (s_slot[i].offset == offset && s_slot[i].size == size) return i;
    return -1;
}

int melee_disc_cache_contains(const MeleeDiscFile* f)
{
    int r;
    if (!cache_is_ready() || !f) return 0;
    mt_mutex_lock(&s_lock);
    r = cache_is_ready() && find_slot(f->offset, f->size) >= 0;
    mt_mutex_unlock(&s_lock);
    return r;
}

int melee_disc_cache_contains_offset(uint32_t offset)
{
    const MeleeDiscFile* f;
    if (!cache_is_ready() || atomic_load_explicit(&s_slot_count_pub, memory_order_acquire) == 0) return 0;
    f = melee_disc_file_at(offset);
    return f ? melee_disc_cache_contains(f) : 0;
}

int melee_disc_cache_read(uint32_t offset, uint32_t len, void* out)
{
    int i;
    const MeleeDiscFile* f;
    Blk* blk = NULL;
    uint32_t in_file = 0, inside = 0;
    if (!cache_is_ready() || atomic_load_explicit(&s_slot_count_pub, memory_order_acquire) == 0) return 0;
    f = melee_disc_file_at(offset);
    if (!f) return 0;
    mt_mutex_lock(&s_lock);
    i = cache_is_ready() ? find_slot(f->offset, f->size) : -1;
    if (i >= 0) {
        in_file = offset - f->offset;
        /* The game rounds file reads up to 32 bytes (DVD_MIN_TRANSFER_SIZE), so a read may run a little past the file's end: the part inside
         * the file comes from RAM and the tail reads as zero (the disc layer does the same for a trimmed image).  Anything that overshoots
         * by a whole sector or more is not a read of this file: let the disc layer decide. */
        if (in_file < s_slot[i].size && (uint64_t) in_file + len < (uint64_t) s_slot[i].size + 2048u) {
            inside = (uint64_t) in_file + len <= s_slot[i].size ? len : s_slot[i].size - in_file;
            blk = s_slot[i].blk;
            ++blk->refs;
            s_slot[i].last_use = ++s_clock;
            ++s_stats.hits;
            s_stats.hit_bytes += len;
        }
    }
    if (!blk) { ++s_stats.misses; s_stats.miss_bytes += len; }
    mt_mutex_unlock(&s_lock);
    if (!blk) return 0;
    memcpy(out, blk->data + in_file, inside);       /* outside the lock */
    if (inside < len) memset((uint8_t*) out + inside, 0, len - inside);
    blk_release(blk);
    return 1;
}

/* Lock held: 1 if a file of `size` bytes (pinned or unpinned) can fit (possibly after evicting unpinned slots). */
static int can_fit(uint64_t size, int pinned)
{
    const uint64_t pinned_cap = s_budget / 10 * 6;
    uint64_t pinned_bytes = 0;
    int has_unpinned = 0;
    int i;
    if (s_budget == 0 || size == 0 || size > s_budget) return 0;
    for (i = 0; i < s_slot_count; ++i) {
        if (s_slot[i].pinned) pinned_bytes += s_slot[i].size;
        else has_unpinned = 1;
    }
    if (pinned && pinned_bytes + size > pinned_cap) return 0;
    if (pinned_bytes + size > s_budget) return 0;
    if (s_slot_count >= MAX_SLOTS && !has_unpinned) return 0;
    return 1;
}

/* Lock held: 1 if an unpinned file of `size` bytes can fit (possibly after evicting unpinned slots). */
static int can_fit_unpinned(uint64_t size)
{
    return can_fit(size, 0);
}

/* make room for `size` bytes: evict least recently used unpinned files; 0 when it cannot */
static int make_room(uint64_t size, int pinned)
{
    const uint64_t pinned_cap = s_budget / 10 * 6;
    uint64_t pinned_bytes = 0;
    int i;
    if (s_budget == 0 || size == 0 || size > s_budget) return 0;
    for (i = 0; i < s_slot_count; ++i) if (s_slot[i].pinned) pinned_bytes += s_slot[i].size;
    if (pinned && pinned_bytes + size > pinned_cap) return 0;       /* the pinned set may never starve the match files */
    while (s_used + size > s_budget || s_slot_count >= MAX_SLOTS) {
        int victim = -1;
        for (i = 0; i < s_slot_count; ++i)
            if (!s_slot[i].pinned && (victim < 0 || s_slot[i].last_use < s_slot[victim].last_use)) victim = i;
        if (victim < 0) return 0;
        blk_drop(s_slot[victim].blk);
        s_used -= s_slot[victim].size;
        s_slot[victim] = s_slot[--s_slot_count];
        atomic_store_explicit(&s_slot_count_pub, s_slot_count, memory_order_release);
        ++s_stats.evictions;
    }
    return s_slot_count < MAX_SLOTS;
}

/* Add a finished block to the table (lock held).  The block's memory counts against the budget from here on. */
static void slot_insert(const MeleeDiscFile* f, Blk* blk, int pinned)
{
    s_slot[s_slot_count].offset = f->offset;
    s_slot[s_slot_count].size = f->size;
    s_slot[s_slot_count].blk = blk;
    s_slot[s_slot_count].pinned = pinned;
    s_slot[s_slot_count].last_use = ++s_clock;
    ++s_slot_count;
    atomic_store_explicit(&s_slot_count_pub, s_slot_count, memory_order_release);
    s_used += f->size;
}

/* malloc a block + its bytes; fails (NULL) when the libc heap would drop under its reserve */
static Blk* blk_new_ex(uint32_t size, int allow_walk)
{
    Blk* b;
    uint64_t limit = headroom_from(allow_walk ? heap_free() : heap_free_no_walk());
#ifdef __vita__
    if ((uint64_t) size > limit && allow_walk && !s_heap_probe) {
        const uint64_t now = mio_now_us();
        const uint64_t last = (uint64_t) atomic_load(&s_heap_free_us);
        if (last == 0u || now < last || (now - last) >= HEAP_PROBE_RETRY_US)
            limit = headroom_from(heap_free_refresh());
    }
#endif
    if ((uint64_t) size > limit) return NULL;
    b = calloc(1, sizeof(Blk));
    if (!b) return NULL;
    b->data = malloc(size);
    if (!b->data) { free(b); return NULL; }
    b->size = size;
    heap_free_note_alloc(size);
    return b;
}

static Blk* blk_new(uint32_t size) { return blk_new_ex(size, 1); }

static int load_now_impl(const char* path, int pinned, int is_bg)
{
    const MeleeDiscFile* f;
    Blk* blk;
    uint32_t done = 0;
    uint64_t t0;
    if (!cache_is_ready()) return -1;
    f = melee_disc_file_by_path(path);
    if (!f || f->fst_index == 0xFFFFFFFFu || f->size == 0) return -1;
    if (melee_disc_has_overlay(path)) return -1;      /* an overlay replaces this file: the disc's bytes must never be served from RAM */
    mt_mutex_lock(&s_lock);
    if (!cache_is_ready()) { mt_mutex_unlock(&s_lock); return -1; }
    if (find_slot(f->offset, f->size) >= 0) { mt_mutex_unlock(&s_lock); return 0; }
    if (!can_fit(f->size, pinned)) { mt_mutex_unlock(&s_lock); return -1; }
    mt_mutex_unlock(&s_lock);
    if (melee_bootui_step_text) { const char* step = friendly_step(path, f->size); if (step) melee_bootui_step_text(step); }
    /* Allocate before evicting so a failed allocation or failed read never evicts hot entries. */
    blk = blk_new(f->size);
    if (!blk) {
        /* If heap headroom is tight because the cache is already near budget, evict LRU slots once and retry. */
        int freed_room = 0;
        mt_mutex_lock(&s_lock);
        if (cache_is_ready() && (s_used + f->size > s_budget || s_slot_count >= MAX_SLOTS))
            freed_room = make_room(f->size, pinned);
        mt_mutex_unlock(&s_lock);
        if (freed_room) blk = blk_new(f->size);
    }
    if (!blk) { melee_disc_log("cache: no heap for %s (%u KiB, headroom %u KiB)", path, f->size >> 10, (unsigned) (melee_disc_cache_headroom_limit() >> 10)); return -1; }
    t0 = mio_now_us();
    while (done < f->size) {      /* the cache has no slot for this file yet, so reads go straight to storage */
        const uint32_t chunk = (s_chunk_override || !is_bg)
                                   ? s_chunk
                                   : (atomic_load_explicit(&s_dvd_live, memory_order_acquire) ? CHUNK : CHUNK_EARLY);
        const uint32_t n = f->size - done > chunk ? chunk : f->size - done;
        int32_t got;
        if (is_bg && melee_disc_fg_active) {
            while (cache_is_ready() && melee_disc_fg_active()) sleep_ms(1);
        }
        if (!cache_is_ready()) { blk_destroy(blk); return -1; }
        /* The game may have read this file itself while the worker yielded to it, and cached it (put_file): do not read the rest twice. */
        if (is_bg && done) {
            int present;
            mt_mutex_lock(&s_lock);
            present = find_slot(f->offset, f->size) >= 0;
            mt_mutex_unlock(&s_lock);
            if (present) { blk_destroy(blk); return 0; }
        }
        got = (is_bg && melee_disc_read_bg)
                  ? melee_disc_read_bg(blk->data + done, n, f->offset + done)
                  : melee_disc_read(blk->data + done, n, f->offset + done);
        if (got < 0) { blk_destroy(blk); return -1; }
        done += n;
    }
    {
        const uint64_t us = mio_now_us() - t0;
        melee_disc_log("cache: %s %u KiB in %u ms (%.1f MB/s)%s", path, f->size >> 10, (unsigned) (us / 1000u),
                       us ? (double) f->size / (double) us : 0.0, pinned ? " pinned" : "");
    }
    mt_mutex_lock(&s_lock);
    {   /* 0 means "it is in RAM" (pc_file_cache_require, netplay's pure loads, relies on it): no room at insert time is a failure */
        const int present = cache_is_ready() && find_slot(f->offset, f->size) >= 0;
        if (present || !cache_is_ready() || !make_room(f->size, pinned)) { mt_mutex_unlock(&s_lock); blk_destroy(blk); return present ? 0 : -1; }
    }
    slot_insert(f, blk, pinned);
    ++s_stats.preloaded_files;
    if (pinned) ++s_stats.pinned_files;
    mt_mutex_unlock(&s_lock);
    return 0;
}

int melee_disc_cache_load_now(const char* path, int pinned)
{
    return load_now_impl(path, pinned, 0);
}

static void worker(void* arg)
{
    (void) arg;
    for (;;) {
        Job job;
        int have = 0;
        mt_sem_wait(&s_sem);
        if (!cache_is_ready()) break;
        mt_mutex_lock(&s_lock);
        if (s_qcount > 0) { job = s_queue[s_qhead]; s_qhead = (s_qhead + 1) % QUEUE_CAP; --s_qcount; have = 1; }
        mt_mutex_unlock(&s_lock);
        if (!have) continue;
        (void) load_now_impl(job.path, job.pinned, 1);
        busy_dec();
    }
    atomic_store_explicit(&s_worker_alive, 0, memory_order_release);
}

void melee_disc_cache_preload(const char* path, int pinned)
{
    const MeleeDiscFile* f;
    int i, slot;
    if (!cache_is_ready() || !path || !melee_options_get()->disc_preload) return;
    f = melee_disc_file_by_path(path);
    if (!f || f->fst_index == 0xFFFFFFFFu || f->size == 0 || melee_disc_has_overlay(path)) return;
    if (!s_worker_started) {
        atomic_store_explicit(&s_worker_alive, 1, memory_order_release);
        if (mt_thread_start("melee_cache", MELEE_ROLE_DVD, worker, NULL) != 0) { atomic_store_explicit(&s_worker_alive, 0, memory_order_release); (void) melee_disc_cache_load_now(path, pinned); return; }
        s_worker_started = 1;
    }
    mt_mutex_lock(&s_lock);
    if (!cache_is_ready()) { mt_mutex_unlock(&s_lock); return; }
    slot = find_slot(f->offset, f->size);
    if (slot >= 0) {
        if (pinned && !s_slot[slot].pinned) {
            uint64_t pinned_bytes = 0;
            for (i = 0; i < s_slot_count; ++i) if (s_slot[i].pinned) pinned_bytes += s_slot[i].size;
            if (pinned_bytes + s_slot[slot].size <= s_budget / 10 * 6) {
                s_slot[slot].pinned = 1;
                ++s_stats.pinned_files;
            }
        }
        mt_mutex_unlock(&s_lock);
        return;
    }
    /* Deduplicate against already-queued preload jobs. */
    for (i = 0; i < s_qcount; ++i) {
        Job* existing = &s_queue[(s_qhead + i) % QUEUE_CAP];
        if (strcasecmp(existing->path, path) == 0) {
            if (pinned) existing->pinned = 1;
            mt_mutex_unlock(&s_lock);
            return;
        }
    }
    if (s_qcount < QUEUE_CAP) {
        Job* j = &s_queue[(s_qhead + s_qcount++) % QUEUE_CAP];
        snprintf(j->path, sizeof(j->path), "%s", path);
        j->pinned = pinned;
        atomic_fetch_add_explicit(&s_busy, 1, memory_order_acq_rel);
        mt_mutex_unlock(&s_lock);
        mt_sem_post(&s_sem);
    } else {
        mt_mutex_unlock(&s_lock);
    }
}

void melee_disc_cache_preload_list(const char* const* paths, int count, int pinned)
{
    int i;
    for (i = 0; i < count; ++i) melee_disc_cache_preload(paths[i], pinned);
}

void melee_disc_cache_preload_menus(void)
{
    /* the boot queues the list as soon as the disc is mounted (main.c); DVDInit asks again later: once is enough */
    const char* const ext = melee_disc_file_by_path("IfAll.ukd") != NULL ? ".ukd"
                            : (melee_disc_file_by_path("usa.ini") != NULL || melee_disc_file_by_path("IfAll.usd") != NULL) ? ".usd"
                            : ".dat";
    const char* const audio_dir = melee_disc_file_by_path("audio/us/main.ssm") != NULL ? "audio/us/"
                                : (melee_disc_file_by_path("audio/jp/main.ssm") != NULL ? "audio/jp/" : "audio/");
    size_t i;
    if (s_menus_queued) return;
    s_menus_queued = 1;
    /* Queue synchronous boot audio files first (unpinned) so they warm during vglInit's ~1.9 s idle-SDIO window. */
    for (i = 0; i < sizeof(k_boot_audio_files) / sizeof(k_boot_audio_files[0]); ++i) {
        char path[64];
        snprintf(path, sizeof(path), "%s%s", audio_dir, k_boot_audio_files[i]);
        melee_disc_cache_preload(path, 0);
    }
    /* Queue pinned menu/common files in boot access order, active locale only. */
    for (i = 0; i < sizeof(k_menu_files) / sizeof(k_menu_files[0]); ++i) {
        if (k_menu_files[i].localized) {
            char path[64];
            snprintf(path, sizeof(path), "%s%s", k_menu_files[i].name, ext);
            melee_disc_cache_preload(path, 1);
        } else {
            melee_disc_cache_preload(k_menu_files[i].name, 1);
        }
    }
}

void melee_disc_cache_preload_match(const char* const* fighter_files, int fighter_count, const char* stage_file)
{
    if (stage_file) melee_disc_cache_preload(stage_file, 0);      /* the stage first: it is the biggest load of a match */
    melee_disc_cache_preload_list(fighter_files, fighter_count, 0);
}

int melee_disc_cache_busy(void) { return atomic_load_explicit(&s_busy, memory_order_acquire); }

void melee_disc_cache_stats(MeleeDiscCacheStats* out)
{
    if (!out) return;
    if (!cache_is_ready()) { memset(out, 0, sizeof(*out)); return; }
    mt_mutex_lock(&s_lock);
    *out = s_stats;
    out->bytes_used = s_used;
    mt_mutex_unlock(&s_lock);
}

int melee_disc_cache_get_size(const char* path, size_t* size_out)
{
    const MeleeDiscFile* f;
    int i, hit = 0;
    if (!cache_is_ready() || !path || !(f = melee_disc_file_by_path(path)) || melee_disc_has_overlay(path)) return 0;
    mt_mutex_lock(&s_lock);
    i = cache_is_ready() ? find_slot(f->offset, f->size) : -1;
    if (i >= 0 && s_slot[i].size == f->size) { hit = 1; if (size_out) *size_out = s_slot[i].size; }
    mt_mutex_unlock(&s_lock);
    return hit;
}

int melee_disc_cache_get_file(const char* path, void* dst, size_t* size_out)
{
    const MeleeDiscFile* f;
    int i;
    Blk* blk = NULL;
    uint32_t size = 0;
    if (!cache_is_ready() || !path || !dst || !(f = melee_disc_file_by_path(path)) || melee_disc_has_overlay(path)) return 0;
    mt_mutex_lock(&s_lock);
    i = cache_is_ready() ? find_slot(f->offset, f->size) : -1;
    if (i >= 0 && s_slot[i].size == f->size) {
        blk = s_slot[i].blk;
        size = s_slot[i].size;
        ++blk->refs;
        s_slot[i].last_use = ++s_clock;
        ++s_stats.hits;
        s_stats.hit_bytes += size;
    }
    mt_mutex_unlock(&s_lock);
    if (!blk) return 0;
    memcpy(dst, blk->data, size);        /* the whole file, outside the lock */
    blk_release(blk);
    if (size_out) *size_out = size;
    return 1;
}

void melee_disc_cache_put_file(const char* path, const void* data, size_t size)
{
    const MeleeDiscFile* f;
    Blk* copy;
    int fit;
    if (!cache_is_ready() || !path || !data || s_budget == 0 || size == 0 || size > s_budget ||
        size > (16u << 20) || !melee_options_get()->disc_preload)
        return;
    f = melee_disc_file_by_path(path);
    if (!f || f->size != size || f->fst_index == 0xFFFFFFFFu || melee_disc_has_overlay(path)) return;      /* only a file as the disc has it */
    mt_mutex_lock(&s_lock);
    fit = cache_is_ready() && find_slot(f->offset, f->size) < 0 && can_fit_unpinned(size);
    mt_mutex_unlock(&s_lock);
    if (!fit) return;
    copy = blk_new_ex((uint32_t) size, 0);   /* Core 0 fast path: never trigger a 160 MiB mallinfo() walk */
    if (!copy) return;
    memcpy(copy->data, data, size);
    mt_mutex_lock(&s_lock);
    if (cache_is_ready() && find_slot(f->offset, f->size) < 0 && make_room(size, 0)) { slot_insert(f, copy, 0); copy = NULL; }
    mt_mutex_unlock(&s_lock);
    if (copy) blk_destroy(copy);
}

void melee_disc_cache_mark(const char* tag, int arg)
{
    const uint64_t now = mio_now_us();
    MeleeDiscCacheStats st;
    MeleeDiscIoStats io;
    uint64_t dio_bytes, dio_us;
    if (!cache_is_ready()) return;
    melee_disc_cache_stats(&st);
    melee_disc_io_stats(&io);
    dio_bytes = io.bytes - s_mark_io.bytes;
    dio_us = io.us - s_mark_io.us;
    melee_disc_log("mark %s %d: +%llu ms; cache hits +%u (%llu KiB) misses +%u (%llu KiB); card reads +%llu (%llu KiB, %llu ms, %.1f MB/s); busy %d; cache %llu/%llu KiB",
                   tag, arg, (unsigned long long) ((now - s_mark_us) / 1000u), st.hits - s_mark_hits,
                   (unsigned long long) ((st.hit_bytes - s_mark_hit_bytes) >> 10), st.misses - s_mark_misses,
                   (unsigned long long) ((st.miss_bytes - s_mark_miss_bytes) >> 10), (unsigned long long) (io.reads - s_mark_io.reads),
                   (unsigned long long) (dio_bytes >> 10), (unsigned long long) (dio_us / 1000u), dio_us ? (double) dio_bytes / (double) dio_us : 0.0,
                   melee_disc_cache_busy(), (unsigned long long) (st.bytes_used >> 10), (unsigned long long) (st.budget >> 10));
    s_mark_us = now; s_mark_hits = st.hits; s_mark_misses = st.misses; s_mark_hit_bytes = st.hit_bytes; s_mark_miss_bytes = st.miss_bytes; s_mark_io = io;
}
