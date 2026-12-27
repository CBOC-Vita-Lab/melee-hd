/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Minimal persistent GameCube memory-card backend for the Vita port. */
#include "vita_platform.h"
#include "vita_paths.h"
#include "vita_safe_replace.h"
#include "vita_io.h"
#include "vita_read3.h"

#include "vita_log.h"
#include "bootui_vita.h"

#include <dolphin/card.h>

#include <dirent.h>
#include <errno.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <sys/stat.h>
#ifdef __vita__
#include <psp2/io/fcntl.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>
#else
#include <sched.h>
#endif

#define VITA_CARD_BYTES (8u * 1024u * 1024u)
#define VITA_CARD_SECTOR 8192
#define VITA_CARD_INDEX_VERSION 1u
#define VITA_CARD_CALLBACKS 16          /* initial ring; it grows when full (a completion is never dropped) */
#define VITA_CARD_IDLE_COMMIT_US 1500000u  /* a buffered save the game never closed is written after this long without a write */
#define VITA_CARD_EXPORT_RETRY_US 5000000u /* backoff before retrying a failed .gci mirror export in poll */
#define VITA_CARD_EXPORT_DELAY_US 1500000u /* the .gci mirror is written this long after the game's last change of a save: once per save, not once per block */
#define VITA_CARD_BACKOFF_MAX 6u           /* failed writes / exports are retried after delay << 0..6: a full or read-only card must not stall the game again and again */

typedef struct VitaCardIndex {
    char magic[8];
    u32 version;
    u8 active[CARD_MAX_FILE];
    CARDStat stat[CARD_MAX_FILE];
} VitaCardIndex;

typedef struct VitaCardCompletion {
    CARDCallback callback;
    s32 channel;
    s32 result;
} VitaCardCompletion;

static VitaCardIndex s_index;
static VitaCardCompletion s_completion_fixed[VITA_CARD_CALLBACKS];
static VitaCardCompletion* s_completions = s_completion_fixed;
static u32 s_completion_cap = VITA_CARD_CALLBACKS;
static u32 s_completion_read;
static u32 s_completion_write;
static BOOL s_read_only;   /* the index was damaged and could not be rebuilt: the card is reported missing, nothing is written */

/* CARDWrite buffering: the chunks of one save are patched into a RAM image of the file and written once (atomically) when the game closes
 * it, instead of a full copy + sync + two renames per chunk on the game thread.  A save the game never closes is written once it has been
 * idle for VITA_CARD_IDLE_COMMIT_US (melee_vita_card_poll), and at exit (melee_vita_card_flush).  Reads of a buffered file see the image. */
typedef struct VitaCardPending {
    u8* image;      /* what the file will hold */
    u8* orig;       /* what it held when buffering began: an unchanged save writes nothing and exports nothing */
    u32 size;
    u64 last_write_us;
    u8 free_deferred; /* committed during suspend callback: buffers awaiting free() on game thread */
    u8 fails;         /* consecutive failed writes: longer waits, and no blocking retry loop after the first */
} VitaCardPending;
static VitaCardPending s_pending[CARD_MAX_FILE];
static volatile u32 s_pending_count;
static volatile u32 s_deferred_free_count;
static volatile u32 s_suspend_flush_errs;
extern uint32_t melee_vita_resume_epoch(void) __attribute__((weak));
#ifdef __vita__
static uint32_t s_card_seen_resume_epoch;
static u64 s_card_resume_grace_until_us;
#endif

/* s_pending is touched by the game thread (CARDWrite/Close/Delete/poll) and by melee_vita_card_flush_suspend from the power-callback thread (suspend), so it
 * is guarded.  A plain spin-then-sleep lock (not recursive): taken only at the entry points below, never inside commit_pending/drop_pending.  The
 * holder can be in a card write (tens of ms), so waiters sleep; the suspend flush gives up after 150 ms and never logs or touches stdio. */
static volatile int s_pending_lock;
static BOOL pending_lock_try(unsigned max_wait_ms)
{
    unsigned waited = 0;
    while (__atomic_exchange_n(&s_pending_lock, 1, __ATOMIC_ACQUIRE)) {
        if (waited >= max_wait_ms) return FALSE;
#ifdef __vita__
        sceKernelDelayThread(1000u);
#else
        sched_yield();
#endif
        ++waited;
    }
    return TRUE;
}
static void pending_lock(void) { while (!pending_lock_try(60000u)) { } }
static void pending_unlock(void) { __atomic_store_n(&s_pending_lock, 0, __ATOMIC_RELEASE); }
static s32 s_result[2] = { CARD_RESULT_READY, CARD_RESULT_NOCARD };
static s32 s_xferred[2];
static u8 s_dirty[CARD_MAX_FILE];
static volatile u32 s_dirty_count;
static u64 s_export_retry_after_us[CARD_MAX_FILE];
static u8 s_export_fails[CARD_MAX_FILE];
static char s_stale_gci_name[CARD_MAX_FILE][CARD_FILENAME_MAX + 1];
static BOOL s_initialized;
static BOOL s_mounted;
static CARDCallback s_detach_callback;
static char s_game[4] = { 'G', 'A', 'L', 'E' };
static char s_maker[2] = { '0', '1' };

static const char* s_save_dir = MELEE_HD_SAVE_DIR;
static const char* s_index_path = MELEE_HD_SAVE_DIR "/card.index";
static const char* s_import_dir = MELEE_HD_SAVE_DIR "/import";
static const char* s_export_dir = MELEE_HD_SAVE_DIR "/export";

/* Crash-safe .bak file replacement (vita_safe_replace.h):
 * new contents go to "<path>.tmp", are synced to the card, and replace the old file after moving the old file aside to "<path>.bak".
 * If the final rename fails, "<path>.bak" is restored so neither the save nor the index is ever lost. */
static BOOL replace_with_tmp(const char* tmp, const char* path)
{
    return melee_safe_replace_tmp(tmp, path) ? TRUE : FALSE;
}

static int slot_rebuild_candidate_valid(const char* candidate, void* ctx)
{
    const long long sz = melee_safe_file_size(candidate);
    (void) ctx;
    return sz > 0 && sz <= (long long) VITA_CARD_BYTES && (sz % VITA_CARD_SECTOR) == 0;
}

static void recover_slot_rebuild(const char* path)
{
    const int rec = melee_safe_recover_file_ex(path, slot_rebuild_candidate_valid, NULL);
    if (rec != 0) {
        melee_vita_log_warn("[CARD] recovered %s from %s", path, rec == 1 ? ".bak backup" : "interrupted .tmp save");
        if (rec == 1) { int asks = 0; (void) melee_read3_ask(BUI_ERR_SAVE_OLDER, path, &asks); }
    }
}

static void tell_older(const char* path)
{
    int asks = 0;
    melee_vita_log_warn("[CARD] %s is damaged or missing: the copy from the save before it is used", path);
    (void) melee_read3_ask(BUI_ERR_SAVE_OLDER, path, &asks);
}

/* Makes `path` a file of `length` bytes again when a replace was interrupted: from the complete .tmp (the newer copy), else from the .bak, after
 * telling the player.  MELEE_READ_CANNOT: the card does not say what is there, and nothing is changed. */
static int recover_slot(const char* path, u32 length)
{
    char side[96];
    long long size = 0;
    int r;
    if (melee_safe_file_size(path) > 0) return MELEE_READ_OK;
    r = melee_read3(path, NULL, 0u, &size);
    if (r == MELEE_READ_CANNOT) return r;
    if (r == MELEE_READ_OK && size > 0) return r;
    snprintf(side, sizeof(side), "%s.tmp", path);
    r = melee_read3(side, NULL, 0u, &size);
    if (r == MELEE_READ_CANNOT) return r;
    if (r != MELEE_READ_OK || size != (long long) length) {
        snprintf(side, sizeof(side), "%s.bak", path);
        r = melee_read3(side, NULL, 0u, &size);
        if (r == MELEE_READ_CANNOT) return r;
        if (r != MELEE_READ_OK || size != (long long) length) return MELEE_READ_ABSENT;
        tell_older(path);
    }
    melee_safe_remove_file(path);   /* (an empty file, or nothing: the console's rename does not replace) */
    if (!melee_safe_rename(side, path)) return MELEE_READ_CANNOT;
    melee_vita_log_warn("[CARD] recovered %s from %s", path, side);
    return MELEE_READ_OK;
}

static BOOL write_file_atomic_ex(const char* path, const void* data, size_t size, int allow_retry)
{
    return melee_safe_write_file_ex(path, data, size, allow_retry) ? TRUE : FALSE;
}

static BOOL write_file_atomic(const char* path, const void* data, size_t size)
{
    return write_file_atomic_ex(path, data, size, 1);
}

static void data_path(char* path, size_t size, s32 file_no)
{
    snprintf(path, size, "%s/slot-%03ld.dat", s_save_dir, (long) file_no);
}

static s32 channel_result(s32 channel)
{
    if (channel == 0) return s_read_only ? CARD_RESULT_NOCARD : CARD_RESULT_READY;
    if (channel == 1) return CARD_RESULT_NOCARD;
    return CARD_RESULT_FATAL_ERROR;
}

static void set_result(s32 channel, s32 result)
{
    if (channel >= 0 && channel < 2) s_result[channel] = result;
}

/* Doubles the completion ring, keeping the order.  FALSE when there is no memory. */
static BOOL grow_completions(void)
{
    const u32 cap = s_completion_cap * 2u;
    VitaCardCompletion* grown = (VitaCardCompletion*) malloc(sizeof(VitaCardCompletion) * cap);
    u32 n = 0;
    if (grown == NULL) return FALSE;
    while (s_completion_read != s_completion_write) {
        grown[n++] = s_completions[s_completion_read];
        s_completion_read = (s_completion_read + 1u) % s_completion_cap;
    }
    if (s_completions != s_completion_fixed) free(s_completions);
    s_completions = grown;
    s_completion_cap = cap;
    s_completion_read = 0;
    s_completion_write = n;
    return TRUE;
}

static void queue_completion(CARDCallback callback, s32 channel, s32 result)
{
    u32 next;
    if (callback == NULL) return;
    next = (s_completion_write + 1u) % s_completion_cap;
    if (next == s_completion_read) {
        /* Full: grow the ring (a dropped completion leaves the game waiting for it forever).  Without memory, deliver the OLDEST one now,
         * which is what the next poll would have done first, so the order the game sees is unchanged. */
        if (grow_completions()) {
            next = (s_completion_write + 1u) % s_completion_cap;
        } else {
            VitaCardCompletion oldest = s_completions[s_completion_read];
            s_completion_read = (s_completion_read + 1u) % s_completion_cap;
            melee_vita_log_warn("[CARD] completion queue full and no memory to grow it: delivering the oldest completion inline");
            oldest.callback(oldest.channel, oldest.result);
            next = (s_completion_write + 1u) % s_completion_cap;
        }
    }
    s_completions[s_completion_write].callback = callback;
    s_completions[s_completion_write].channel = channel;
    s_completions[s_completion_write].result = result;
    s_completion_write = next;
}

static BOOL commit_pending(s32 file_no, bool quiet);
static void reap_deferred_pending(s32 file_no);
static BOOL export_gci(s32 file_no);
static BOOL is_safe_card_filename(const char* name, size_t max_len);

static void mark_slot_dirty_locked(s32 file_no, u64 retry_after_us)
{
    if (file_no < 0 || file_no >= CARD_MAX_FILE) return;
    if (!s_dirty[file_no]) {
        s_dirty[file_no] = 1u;
        __atomic_add_fetch(&s_dirty_count, 1u, __ATOMIC_RELEASE);
    }
    s_export_retry_after_us[file_no] = retry_after_us;
}

static void clear_slot_dirty_locked(s32 file_no)
{
    if (file_no < 0 || file_no >= CARD_MAX_FILE) return;
    if (s_dirty[file_no]) {
        s_dirty[file_no] = 0u;
        __atomic_sub_fetch(&s_dirty_count, 1u, __ATOMIC_RELEASE);
    }
    s_export_retry_after_us[file_no] = 0u;
}

/* Exports slot `file_no` to save/export/<name>.gci.  On success, removes any deferred pre-rename
 * <old_name>.gci once the replacement is safely on disk.  On failure, re-marks the slot dirty
 * with backoff so melee_vita_card_poll() / melee_vita_card_flush() retries instead of dropping it. */
static BOOL export_slot_or_redirty(s32 file_no)
{
    if (export_gci(file_no)) {
        if (file_no >= 0 && file_no < CARD_MAX_FILE) s_export_fails[file_no] = 0u;
        char stale[CARD_FILENAME_MAX + 1];
        stale[0] = '\0';
        pending_lock();
        if (file_no >= 0 && file_no < CARD_MAX_FILE && s_stale_gci_name[file_no][0] != '\0') {
            if (!s_index.active[file_no] ||
                strncmp(s_stale_gci_name[file_no], s_index.stat[file_no].fileName, CARD_FILENAME_MAX) != 0) {
                memcpy(stale, s_stale_gci_name[file_no], sizeof(stale));
            }
            s_stale_gci_name[file_no][0] = '\0';
        }
        pending_unlock();
        if (stale[0] != '\0' && is_safe_card_filename(stale, CARD_FILENAME_MAX)) {
            char old_gci[160];
            const int n = snprintf(old_gci, sizeof(old_gci), "%s/%s.gci", s_export_dir, stale);
            if (n >= 0 && (size_t) n < sizeof(old_gci)) {
                (void) remove(old_gci);
                melee_safe_remove_sidecars(old_gci);
            }
        }
        return TRUE;
    }
    pending_lock();
    if (file_no >= 0 && file_no < CARD_MAX_FILE && s_index.active[file_no]) {
        mark_slot_dirty_locked(file_no, mio_now_us() + ((u64) VITA_CARD_EXPORT_RETRY_US << s_export_fails[file_no]));
        if (s_export_fails[file_no] < VITA_CARD_BACKOFF_MAX) ++s_export_fails[file_no];
    }
    pending_unlock();
    return FALSE;
}

/* HD Settings: save data completions still queued, or a save buffered and not yet written (a save is in flight) */
int melee_vita_card_busy(void)
{
    return s_completion_read != s_completion_write ||
           __atomic_load_n(&s_pending_count, __ATOMIC_ACQUIRE) != 0u;
}

/* Writes every buffered save now and exports any pending .gci mirrors (normal exit / reset / test).
 * Returns the number of slot commits that failed. */
int melee_vita_card_flush(void)
{
    int failed = 0;
    s32 export_slots[CARD_MAX_FILE];
    int export_n = 0;
    s32 i;
    if (__atomic_load_n(&s_pending_count, __ATOMIC_ACQUIRE) == 0u &&
        __atomic_load_n(&s_deferred_free_count, __ATOMIC_ACQUIRE) == 0u &&
        __atomic_load_n(&s_dirty_count, __ATOMIC_ACQUIRE) == 0u) return 0;
    if (!pending_lock_try(2000u)) return 1;   /* the game thread is stuck inside a card write: do not hang */
    for (i = 0; i < CARD_MAX_FILE; ++i) {
        if (s_pending[i].free_deferred) {
            reap_deferred_pending(i);
        } else if (s_pending[i].image != NULL && !commit_pending(i, false)) {
            ++failed;
            continue;
        }
        if (s_pending[i].image == NULL && !s_pending[i].free_deferred && s_dirty[i]) {
            clear_slot_dirty_locked(i);
            if (s_index.active[i]) export_slots[export_n++] = i;
        }
    }
    pending_unlock();
    for (i = 0; i < export_n; ++i)
        (void) export_slot_or_redirty(export_slots[i]);
    return failed;
}

/* Callback-safe suspend flush (clocks.c power_callback): bounded <=150 ms lock wait and strictly log/stdio/free-free
 * so Sony's power callback can never deadlock on stdio/log/malloc locks or stall suspend. */
void melee_vita_card_flush_suspend(void)
{
    s32 i;
    if (__atomic_load_n(&s_pending_count, __ATOMIC_ACQUIRE) == 0u) return;
    if (!pending_lock_try(150u)) {
        __atomic_fetch_add(&s_suspend_flush_errs, 1u, __ATOMIC_RELAXED);
        return;
    }
    for (i = 0; i < CARD_MAX_FILE && __atomic_load_n(&s_pending_count, __ATOMIC_RELAXED) != 0u; ++i)
        if (s_pending[i].image != NULL && !s_pending[i].free_deferred) (void) commit_pending(i, true);
    pending_unlock();
}

/* A save-card completion is waiting for the game thread (os.c melee_vita_os_run_alarms delivers it: see there). */
int melee_vita_card_completions_waiting(void) { return s_completion_read != s_completion_write; }
unsigned melee_vita_card_poll_count(void);
static unsigned s_poll_count;
unsigned melee_vita_card_poll_count(void) { return s_poll_count; }
void melee_vita_card_poll(void)
{
    const u32 suspend_errs = __atomic_exchange_n(&s_suspend_flush_errs, 0u, __ATOMIC_ACQ_REL);
    ++s_poll_count;
    if (suspend_errs != 0u) {
        melee_vita_log_warn("[CARD] %u buffered save flush(es) deferred during suspend; kept in memory, will retry",
                            (unsigned) suspend_errs);
    }
    while (s_completion_read != s_completion_write) {
        VitaCardCompletion completion = s_completions[s_completion_read];
        s_completion_read = (s_completion_read + 1u) % s_completion_cap;
        completion.callback(completion.channel, completion.result);
    }
    if (__atomic_load_n(&s_pending_count, __ATOMIC_ACQUIRE) != 0u ||
        __atomic_load_n(&s_deferred_free_count, __ATOMIC_ACQUIRE) != 0u ||
        __atomic_load_n(&s_dirty_count, __ATOMIC_ACQUIRE) != 0u) {
        const u64 now = mio_now_us();
        s32 export_slots[CARD_MAX_FILE];
        int export_n = 0;
        s32 i;
        if (!pending_lock_try(0u)) return;   /* the suspend flush is writing: next frame */
        for (i = 0; i < CARD_MAX_FILE; ++i) {
            if (s_pending[i].free_deferred) {
                reap_deferred_pending(i);
                if (s_dirty[i]) {
                    if (!s_index.active[i]) {
                        clear_slot_dirty_locked(i);
                    } else if (now >= s_export_retry_after_us[i]) {
                        clear_slot_dirty_locked(i);
                        export_slots[export_n++] = i;
                    }
                }
            } else if (s_pending[i].image != NULL) {
                if (now >= s_pending[i].last_write_us &&
                    now - s_pending[i].last_write_us >= ((u64) VITA_CARD_IDLE_COMMIT_US << s_pending[i].fails)) {
                    (void) commit_pending(i, false);   /* marks the slot for the delayed .gci export */
                }
            } else if (s_dirty[i]) {
                if (!s_index.active[i]) {
                    clear_slot_dirty_locked(i);
                } else if (now >= s_export_retry_after_us[i]) {
                    clear_slot_dirty_locked(i);
                    export_slots[export_n++] = i;
                }
            }
        }
        pending_unlock();
        for (i = 0; i < export_n; ++i)
            (void) export_slot_or_redirty(export_slots[i]);
    }
}

static void reset_index(void)
{
    memset(&s_index, 0, sizeof(s_index));
    memcpy(s_index.magic, "MVMCARD", 7);
    s_index.version = VITA_CARD_INDEX_VERSION;
}

static BOOL save_index(void)
{
    return write_file_atomic(s_index_path, &s_index, sizeof(s_index));
}

static BOOL is_safe_card_filename(const char* name, size_t max_len)
{
    size_t i = 0u;
    unsigned char prev = 0u;
    if (name == NULL || max_len == 0u || name[0] == '\0' || name[0] == '.') return FALSE;
    while (i < max_len && name[i] != '\0') {
        const unsigned char c = (unsigned char) name[i];
        if (c < 0x20u || c == 0x7Fu || c == '/' || c == '\\' || c == ':') return FALSE;
        if (c == '.' && prev == '.') return FALSE;
        prev = c;
        ++i;
    }
    if (i == 0u) return FALSE;
    if (i == 1u && name[0] == '.') return FALSE;
    if (i == 2u && name[0] == '.' && name[1] == '.') return FALSE;
    return TRUE;
}

static BOOL check_index(const VitaCardIndex* tmp)
{
    u64 total_bytes = 0u;
    s32 i;
    if (memcmp(tmp->magic, "MVMCARD", 7) != 0 || tmp->version != VITA_CARD_INDEX_VERSION) return FALSE;
    for (i = 0; i < CARD_MAX_FILE; ++i) {
        if (!tmp->active[i]) continue;
        if (tmp->stat[i].length == 0u || tmp->stat[i].length > VITA_CARD_BYTES ||
            (tmp->stat[i].length % VITA_CARD_SECTOR) != 0u ||
            !is_safe_card_filename(tmp->stat[i].fileName, CARD_FILENAME_MAX)) {
            melee_vita_log_warn("[CARD] rejecting invalid index entry %d", (int) i);
            return FALSE;
        }
        total_bytes += (u64) tmp->stat[i].length;
        if (total_bytes > (u64) VITA_CARD_BYTES) {
            melee_vita_log_warn("[CARD] rejecting index with total size %u KiB > %u",
                                (unsigned) (total_bytes >> 10), (unsigned) VITA_CARD_BYTES);
            return FALSE;
        }
    }
    return TRUE;
}

#define INDEX_DAMAGED 2   /* beside MELEE_READ_OK / ABSENT / CANNOT */
static int judge_index(const char* path, VitaCardIndex* out)
{
    long long size = 0;
    const int r = melee_read3(path, out, sizeof(*out), &size);
    if (r != MELEE_READ_OK) return r;
    return size >= (long long) sizeof(*out) && check_index(out) ? MELEE_READ_OK : INDEX_DAMAGED;
}

#define GCI_HEADER_SIZE_FWD 0x40u
static void stat_from_gci(const u8* header, u32 length, CARDStat* stat);
static BOOL file_matches_gci(const char* slot_path, const char* gci_path, u32 length);
static BOOL file_matches_gci_block0(const char* slot_path, const char* gci_path);
static s32 find_name(const char* name);

/* A damaged index (and .bak): the save files are kept and the index is rebuilt from them.
 * Pass 1 matches each slot-NNN.dat byte-for-byte against save/export .gci files.
 * Pass 2 reconciles any remaining sector-aligned slot-NNN.dat whose data advanced past its last .gci export
 * (e.g. suspend flush or power loss before export_gci ran) by matching block 0 (banner/icon/comment) or a unique
 * unused save/export .gci of identical length, marking it dirty so the .gci is re-exported after saving the rebuilt index.
 * Returns the number of non-empty slot files that could not be matched: 0 = s_index is complete. */
static int rebuild_index(void)
{
    static char gci_names[CARD_MAX_FILE][96];               /* (static: 20 KiB, once at start-up) */
    static u8 gci_headers[CARD_MAX_FILE][GCI_HEADER_SIZE_FWD];
    u8 gci_used[CARD_MAX_FILE];
    long long slot_sizes[CARD_MAX_FILE];
    u8 slot_matched[CARD_MAX_FILE];
    int gci_count = 0, unmatched = 0;
    u64 total = 0u;
    s32 slot;
    DIR* dir;
    memset(gci_used, 0, sizeof(gci_used));
    memset(slot_matched, 0, sizeof(slot_matched));
    reset_index();
    for (slot = 0; slot < CARD_MAX_FILE; ++slot) {
        clear_slot_dirty_locked(slot);
        s_stale_gci_name[slot][0] = '\0';
    }
    dir = opendir(s_export_dir);
    if (dir != NULL) {
        struct dirent* entry;
        while ((entry = readdir(dir)) != NULL && gci_count < CARD_MAX_FILE) {
            const size_t n = strlen(entry->d_name);
            char path[320];
            FILE* f;
            int len;
            if (n <= 4u || strcasecmp(entry->d_name + n - 4u, ".gci") != 0 || n >= sizeof(gci_names[0])) continue;
            len = snprintf(path, sizeof(path), "%s/%.95s", s_export_dir, entry->d_name);
            if (len < 0 || (size_t) len >= sizeof(path)) continue;
            f = fopen(path, "rb");
            if (f == NULL) continue;
            if (fread(gci_headers[gci_count], 1, GCI_HEADER_SIZE_FWD, f) == GCI_HEADER_SIZE_FWD) {
                snprintf(gci_names[gci_count], sizeof(gci_names[0]), "%.95s", entry->d_name);
                ++gci_count;
            }
            fclose(f);
        }
        closedir(dir);
    }
    /* Pass 1: exact byte-for-byte match against save/export .gci files. */
    for (slot = 0; slot < CARD_MAX_FILE; ++slot) {
        char path[64];
        long long size;
        int g, found = -1;
        data_path(path, sizeof(path), slot);
        recover_slot_rebuild(path);
        size = melee_safe_file_size(path);
        slot_sizes[slot] = size;
        if (size <= 0) {
            if (size == 0) {
                melee_vita_log_warn("[CARD] rebuild: ignoring empty stray slot file %s", path);
            }
            continue;
        }
        for (g = 0; g < gci_count && found < 0; ++g) {
            const u8* h = gci_headers[g];
            const u32 length = (u32) (((u32) h[0x38] << 8) | h[0x39]) * 8192u;
            char gci_path[320];
            char name[CARD_FILENAME_MAX + 1];
            if (gci_used[g]) continue;
            memcpy(name, h + 0x08, CARD_FILENAME_MAX);
            name[CARD_FILENAME_MAX] = '\0';
            if (length == 0u || (long long) length != size || !is_safe_card_filename(name, CARD_FILENAME_MAX) || find_name(name) >= 0) continue;
            snprintf(gci_path, sizeof(gci_path), "%s/%.95s", s_export_dir, gci_names[g]);
            if (file_matches_gci(path, gci_path, length)) found = g;
        }
        if (found >= 0 && total + (u64) size <= (u64) VITA_CARD_BYTES) {
            gci_used[found] = 1u;
            slot_matched[slot] = 1u;
            stat_from_gci(gci_headers[found], (u32) size, &s_index.stat[slot]);
            s_index.active[slot] = TRUE;
            total += (u64) size;
            melee_vita_log_boot("[CARD] rebuild: slot %d = %.32s (%u bytes)", (int) slot, s_index.stat[slot].fileName, (unsigned) size);
        }
    }
    /* Pass 2: reconcile intact slots that are newer than their save/export .gci copy (matching block 0 banner/icon/comment,
     * or a unique unused verified .gci with the same sector-aligned size and game/maker header). */
    for (slot = 0; slot < CARD_MAX_FILE; ++slot) {
        char path[64];
        const long long size = slot_sizes[slot];
        int g, found = -1;
        BOOL matched_by_heuristic = FALSE;
        if (size <= 0 || slot_matched[slot]) continue;
        data_path(path, sizeof(path), slot);
        if (size <= (long long) VITA_CARD_BYTES && (size % VITA_CARD_SECTOR) == 0 && total + (u64) size <= (u64) VITA_CARD_BYTES) {
            /* 2a: match block 0 (banner/icon/comment header block, invariant across gameplay saves). */
            for (g = 0; g < gci_count && found < 0; ++g) {
                const u8* h = gci_headers[g];
                const u32 length = (u32) (((u32) h[0x38] << 8) | h[0x39]) * 8192u;
                char gci_path[320];
                char name[CARD_FILENAME_MAX + 1];
                if (gci_used[g]) continue;
                memcpy(name, h + 0x08, CARD_FILENAME_MAX);
                name[CARD_FILENAME_MAX] = '\0';
                if (length == 0u || (long long) length != size || !is_safe_card_filename(name, CARD_FILENAME_MAX) || find_name(name) >= 0) continue;
                snprintf(gci_path, sizeof(gci_path), "%s/%.95s", s_export_dir, gci_names[g]);
                if (melee_safe_file_size(gci_path) != (long long) (GCI_HEADER_SIZE_FWD + length)) continue;
                if (file_matches_gci_block0(path, gci_path)) found = g;
            }
            /* 2b: unique unmatched slot of this size and unique unused verified .gci of the same size and game/maker. */
            if (found < 0) {
                int same_slots = 0, same_gcis = 0, only_g = -1;
                s32 s2;
                for (s2 = 0; s2 < CARD_MAX_FILE; ++s2)
                    if (!slot_matched[s2] && slot_sizes[s2] == size) ++same_slots;
                for (g = 0; g < gci_count; ++g) {
                    const u8* h = gci_headers[g];
                    const u32 length = (u32) (((u32) h[0x38] << 8) | h[0x39]) * 8192u;
                    char gci_path[320];
                    char name[CARD_FILENAME_MAX + 1];
                    if (gci_used[g]) continue;
                    memcpy(name, h + 0x08, CARD_FILENAME_MAX);
                    name[CARD_FILENAME_MAX] = '\0';
                    if (length == 0u || (long long) length != size || !is_safe_card_filename(name, CARD_FILENAME_MAX) || find_name(name) >= 0) continue;
                    if (memcmp(h + 0x00, s_game, sizeof(s_game)) != 0 || memcmp(h + 0x04, s_maker, sizeof(s_maker)) != 0) continue;
                    snprintf(gci_path, sizeof(gci_path), "%s/%.95s", s_export_dir, gci_names[g]);
                    if (melee_safe_file_size(gci_path) != (long long) (GCI_HEADER_SIZE_FWD + length)) continue;
                    only_g = g;
                    ++same_gcis;
                }
                if (same_slots == 1 && same_gcis == 1) {
                    found = only_g;
                    matched_by_heuristic = TRUE;
                }
            }
        }
        if (found < 0) {
            melee_vita_log_warn("[CARD] rebuild: %s (%u bytes) has no matching export/*.gci; kept, not indexed", path, (unsigned) size);
            ++unmatched;
            continue;
        }
        gci_used[found] = 1u;
        slot_matched[slot] = 1u;
        stat_from_gci(gci_headers[found], (u32) size, &s_index.stat[slot]);
        s_index.active[slot] = TRUE;
        if (!matched_by_heuristic) {
            /* Block 0 matched byte-for-byte: newer raw slot data is verified for this save, so refresh save/export .gci after saving index. */
            mark_slot_dirty_locked(slot, 0u);
        } else {
            /* Pass 2b heuristic match: keep the existing save/export .gci intact rather than blindly overwriting it without block verification. */
            clear_slot_dirty_locked(slot);
        }
        total += (u64) size;
        melee_vita_log_boot("[CARD] rebuild: reconciled newer slot %d = %.32s (%u bytes)%s",
                            (int) slot, s_index.stat[slot].fileName, (unsigned) size,
                            matched_by_heuristic ? " [heuristic; existing .gci preserved]" : "");
    }
    return unmatched;
}

/* FALSE: the damaged file is still where it was; the caller must then not remove or write over it. */
static BOOL move_aside(const char* path)
{
    char bad[200];
    int n;
    if (!melee_safe_exists(path)) return TRUE;
    for (n = 0; n < 100; ++n) {
        snprintf(bad, sizeof(bad), "%s.bad-%d", path, n);
        if (!melee_safe_exists(bad)) break;
    }
    if (n < 100 && rename(path, bad) == 0) {
        melee_vita_log_warn("[CARD] damaged %s kept as %s", path, bad);
        return TRUE;
    }
    melee_vita_log_err("[CARD] damaged %s could not be moved aside: it stays as it is", path);
    return FALSE;
}

static void go_read_only(const char* why)
{
    char detail[200];
    s_read_only = TRUE;
    reset_index();
    snprintf(detail, sizeof(detail), "%s; your save files are kept in %s", why, MELEE_HD_SAVE_DIR);
    melee_vita_log_err("[CARD] read-only: %s", detail);
    if (!melee_bootui_error(BUI_ERR_SAVE_DAMAGED, detail, 1)) {
        melee_vita_log_stop();
#ifdef __vita__
        sceKernelExitProcess(0);
#endif
    }
}

/* Before the index is rebuilt from the files: every one of them must be readable, or a save would be left out of the new index. */
static BOOL files_readable(const char* dir_path, const char* suffix)
{
    DIR* dir = opendir(dir_path);
    struct dirent* e;
    BOOL ok = TRUE;
    if (dir == NULL) return melee_read3_listed(dir_path) == MELEE_READ_ABSENT;
    while (ok && (e = readdir(dir)) != NULL) {
        char path[320];
        const size_t n = strlen(e->d_name), k = strlen(suffix);
        if (n <= k || strcasecmp(e->d_name + n - k, suffix) != 0) continue;
        if (snprintf(path, sizeof(path), "%s/%.200s", dir_path, e->d_name) >= (int) sizeof(path)) continue;
        ok = melee_read3(path, NULL, 0u, NULL) != MELEE_READ_CANNOT;
    }
    closedir(dir);
    return ok;
}

static void rebuild_or_give_up(BOOL had_index, BOOL had_bak);
static void go_read_only(const char* why);
static void export_rebuilt(void)
{
    s32 i;
    for (i = 0; i < CARD_MAX_FILE; ++i) {
        if (s_dirty[i] && s_index.active[i]) {
            clear_slot_dirty_locked(i);
            (void) export_slot_or_redirty(i);
        }
    }
}

/* The next slot from <slot> on whose save file the index does not know, -1 none.  An older copy of the index misses what was created after it, and the
 * next new save would take that slot and write over the file. */
static s32 slot_left_out(s32 slot)
{
    for (; slot < CARD_MAX_FILE; ++slot) {
        char path[64];
        data_path(path, sizeof(path), slot);
        if (!s_index.active[slot] && melee_safe_file_size(path) > 0) return slot;
    }
    return -1;
}

#define KEPT_DAMAGED_INDEX "the damaged save index could not be moved aside, so it was left as it is"

static void load_index(void)
{
    static VitaCardIndex newer, older;   /* (static: 7 KiB each) */
    char bak[160], tmp[160];
    int p, t, b, step = 0, asks = 0;
    mkdir(MELEE_HD_ROOT, 0777);
    mkdir(s_save_dir, 0777);
    snprintf(bak, sizeof(bak), "%s.bak", s_index_path);
    snprintf(tmp, sizeof(tmp), "%s.tmp", s_index_path);
    for (;;) {
        p = judge_index(s_index_path, &s_index);
        if (p == MELEE_READ_OK) return;
        t = judge_index(tmp, &newer);
        b = judge_index(bak, &older);
        if (p != MELEE_READ_CANNOT && t != MELEE_READ_CANNOT && b != MELEE_READ_CANNOT &&
            (t == MELEE_READ_OK || b == MELEE_READ_OK || (files_readable(s_save_dir, ".dat") && files_readable(s_export_dir, ".gci"))))
            break;
        if (melee_read3_wait(&step)) continue;
        melee_vita_log_err("[CARD] the save folder cannot be read; nothing changed");
        if (melee_read3_ask(BUI_ERR_SAVE_READ, s_save_dir, &asks)) { step = 0; continue; }
        s_read_only = TRUE;   /* the card is reported missing: nothing is written over files nobody could read */
        reset_index();
        return;
    }
    if (t == MELEE_READ_OK) {   /* a complete .tmp is the newest index: a replace that was cut off */
        s_index = newer;
        if (p == INDEX_DAMAGED && !move_aside(s_index_path)) {
            go_read_only(KEPT_DAMAGED_INDEX);
            return;
        }
        melee_safe_remove_file(s_index_path);
        (void) melee_safe_rename(tmp, s_index_path);
        melee_vita_log_warn("[CARD] restored %s from the complete %s", s_index_path, tmp);
        return;
    }
    if (b == MELEE_READ_OK) {
        BOOL rebuilt = FALSE;
        s32 slot;
        s_index = older;
        if (slot_left_out(0) >= 0) {   /* a save newer than this copy: the save files know more than it does */
            if (files_readable(s_save_dir, ".dat") && files_readable(s_export_dir, ".gci")) rebuilt = rebuild_index() == 0;
            if (!rebuilt) {
                s_index = older;
                for (slot = 0; slot < CARD_MAX_FILE; ++slot) clear_slot_dirty_locked(slot);
            }
        }
        if (!rebuilt) tell_older(s_index_path);
        if (p == INDEX_DAMAGED && !move_aside(s_index_path)) {
            go_read_only(KEPT_DAMAGED_INDEX);
            return;
        }
        for (slot = slot_left_out(0); slot >= 0; slot = slot_left_out(slot + 1)) {   /* a file nobody could name: out of the way of the next new save */
            char path[64];
            data_path(path, sizeof(path), slot);
            if (!move_aside(path)) {
                go_read_only("a save file that the save index does not know could not be moved aside");
                return;
            }
        }
        (void) save_index();
        if (rebuilt) {
            melee_vita_log_boot("[CARD] the older index missed a save; index rebuilt from the save files");
            export_rebuilt();
        }
        return;
    }
    /* Neither the index nor a copy is usable.  Only a card with no index at all is new; a damaged one is never overwritten with an empty
     * one (H4: that wiped every save): it is moved aside and the index rebuilt from the save files. */
    reset_index();
    rebuild_or_give_up(p != MELEE_READ_ABSENT, b != MELEE_READ_ABSENT);
}

static void rebuild_or_give_up(BOOL had_index, BOOL had_bak)
{
    char bak[160];
    int unmatched;
    snprintf(bak, sizeof(bak), "%s.bak", s_index_path);
    if (had_index || had_bak) {
        const BOOL index_moved = move_aside(s_index_path);
        const BOOL bak_moved = move_aside(bak);
        if (!index_moved || !bak_moved) {   /* saving the rebuilt index would replace them */
            go_read_only(KEPT_DAMAGED_INDEX);
            return;
        }
    }
    unmatched = rebuild_index();
    if (unmatched == 0) {
        s32 i;
        if (had_index || had_bak) {
            int files = 0;
            for (i = 0; i < CARD_MAX_FILE; ++i) files += s_index.active[i] ? 1 : 0;
            melee_vita_log_boot("[CARD] index rebuilt from the save files (%d file(s))", files);
        }
        if (!save_index()) {
            go_read_only("the save index could not be written");
            return;
        }
        export_rebuilt();
        return;
    }
    go_read_only(had_index || had_bak ? "the save index is damaged and could not be rebuilt"
                                      : "the save index is missing and the save files could not be matched to it");
}

static s32 find_name(const char* name)
{
    s32 i;
    if (name == NULL) return -1;
    for (i = 0; i < CARD_MAX_FILE; ++i) {
        if (s_index.active[i] &&
            strncmp(s_index.stat[i].fileName, name, CARD_FILENAME_MAX) == 0) {
            return i;
        }
    }
    return -1;
}

static s32 find_free(void)
{
    s32 i;
    for (i = 0; i < CARD_MAX_FILE; ++i) {
        if (!s_index.active[i]) return i;
    }
    return -1;
}

static u64 used_bytes_u64(void)
{
    s32 i;
    u64 total = 0u;
    for (i = 0; i < CARD_MAX_FILE; ++i) {
        if (s_index.active[i]) total += (u64) s_index.stat[i].length;
    }
    return total;
}

static s32 used_bytes(void)
{
    const u64 total = used_bytes_u64();
    return total > (u64) VITA_CARD_BYTES ? (s32) VITA_CARD_BYTES : (s32) total;
}

/* ---- Dolphin .gci interchange -------------------------------------------
 *
 * A .gci file is the card's 64-byte directory entry for one save followed by
 * its data blocks, which is exactly what this backend keeps per file.  Files
 * dropped in save/import are copied onto the card at boot; every save the
 * game closes is written back out to save/export, so a Vita save can be taken
 * to Dolphin and back.  Header fields are big endian, as on the GameCube. */

#define GCI_HEADER_SIZE 0x40u
#define GCI_BLOCK_SIZE 8192u

static u16 read_be16(const u8* p) { return (u16) ((u16) p[0] << 8 | p[1]); }
static u32 read_be32(const u8* p)
{
    return (u32) p[0] << 24 | (u32) p[1] << 16 | (u32) p[2] << 8 | p[3];
}
static void write_be16(u8* p, u16 v) { p[0] = (u8) (v >> 8); p[1] = (u8) v; }
static void write_be32(u8* p, u32 v)
{
    p[0] = (u8) (v >> 24); p[1] = (u8) (v >> 16); p[2] = (u8) (v >> 8); p[3] = (u8) v;
}

/* The card's directory entry from a .gci header (the import, and the index rebuild). */
static void stat_from_gci(const u8* header, u32 length, CARDStat* stat)
{
    memset(stat, 0, sizeof(*stat));
    memcpy(stat->fileName, header + 0x08, CARD_FILENAME_MAX);
    stat->length = length;
    stat->time = read_be32(header + 0x28);
    memcpy(stat->gameName, header + 0x00, 4);
    memcpy(stat->company, header + 0x04, 2);
    stat->bannerFormat = header[0x07];
    stat->iconAddr = read_be32(header + 0x2c);
    stat->iconFormat = read_be16(header + 0x30);
    stat->iconSpeed = read_be16(header + 0x32);
    stat->commentAddr = read_be32(header + 0x3c);
}

/* 1 when the slot file holds exactly the .gci's data blocks. */
static BOOL file_matches_gci(const char* slot_path, const char* gci_path, u32 length)
{
    static u8 a[4096], b[4096];
    FILE* fa = fopen(slot_path, "rb");
    FILE* fb = fopen(gci_path, "rb");
    BOOL same = fa != NULL && fb != NULL && fseek(fb, (long) GCI_HEADER_SIZE, SEEK_SET) == 0;
    while (same && length != 0u) {
        const u32 chunk = length < sizeof(a) ? length : (u32) sizeof(a);
        if (fread(a, 1, chunk, fa) != chunk || fread(b, 1, chunk, fb) != chunk || memcmp(a, b, chunk) != 0) same = FALSE;
        length -= chunk;
    }
    if (fa != NULL) fclose(fa);
    if (fb != NULL) fclose(fb);
    return same;
}

/* 1 when block 0 (the first 8 KiB: GameCube banner/icon/comment) of slot_path matches gci_path. */
static BOOL file_matches_gci_block0(const char* slot_path, const char* gci_path)
{
    return file_matches_gci(slot_path, gci_path, GCI_BLOCK_SIZE);
}

static BOOL copy_stream(FILE* in, FILE* out, u32 bytes)
{
    static u8 buffer[4096];
    while (bytes != 0) {
        const u32 chunk = bytes < sizeof(buffer) ? bytes : (u32) sizeof(buffer);
        if (fread(buffer, 1, chunk, in) != chunk) return FALSE;
        if (fwrite(buffer, 1, chunk, out) != chunk) return FALSE;
        bytes -= chunk;
    }
    return TRUE;
}

static u16 read_le16(const u8* p) { return (u16) ((u16) p[0] | ((u16) p[1] << 8)); }
static u32 read_le32(const u8* p)
{
    return (u32) p[0] | ((u32) p[1] << 8) | ((u32) p[2] << 16) | ((u32) p[3] << 24);
}
static u64 read_le64(const u8* p)
{
    return (u64) read_le32(p) | ((u64) read_le32(p + 4) << 32);
}
static u16 swap_u16(u16 v) { return (u16) ((v << 8) | (v >> 8)); }
static u32 swap_u32(u32 v)
{
    return (v << 24) | ((v << 8) & 0x00FF0000u) |
           ((v >> 8) & 0x0000FF00u) | (v >> 24);
}
static u64 swap_u64(u64 v)
{
    return ((u64) swap_u32((u32) v) << 32) | (u64) swap_u32((u32) (v >> 32));
}

/* Local copy of sysdolphin/baselib/crypt.c HSD_Decrypt so card.c can inspect
 * imported Melee .gci save blocks before overwriting the Vita save (C75). */
static void gci_checksum(const u8* src, int len, u8 dest[16])
{
    u8 md5[16] = {
        0x01, 0x23, 0x45, 0x67, 0x89, 0xAB, 0xCD, 0xEF,
        0xFE, 0xDC, 0xBA, 0x98, 0x76, 0x54, 0x32, 0x10,
    };
    int i;
    for (i = 0; i < len; ++i) md5[i & 15] = (u8) (md5[i & 15] + src[i]);
    for (i = 1; i < 16; ++i) {
        if (md5[i - 1] == md5[i]) md5[i] ^= 0xFFu;
    }
    memcpy(dest, md5, 16);
}

static BOOL gci_decrypt_block(u8* data, int len)
{
    static const u8 keys[13] = {
        0x26, 0xFF, 0xE8, 0xEF, 0x42, 0xD6, 0x01,
        0x54, 0x14, 0xA3, 0x80, 0xFD, 0x6E,
    };
    u8 check[16];
    u32 prev;
    int i;
    if (data == NULL || len <= 0x20) return FALSE;
    prev = data[15];
    for (i = 16; i < len; ++i) {
        const u32 orig = data[i];
        u32 cur = orig;
        switch (prev % 7u) {
        case 0:
            cur = (u8) ((cur & 1u) | ((cur << 1) & 4u) | ((cur << 2) & 0x10u) |
                        ((cur << 3) & 0x40u) | ((cur >> 3) & 2u) |
                        ((cur >> 2) & 8u) | ((cur >> 1) & 0x20u) | (cur & 0x80u));
            break;
        case 1:
            cur = (u8) (((cur << 1) & 2u) | ((cur << 6) & 0x80u) | (cur & 4u) |
                        ((cur >> 3) & 1u) | ((cur << 1) & 0x20u) |
                        ((cur >> 1) & 0x10u) | ((cur >> 3) & 8u) |
                        ((cur >> 1) & 0x40u));
            break;
        case 2:
            cur = (u8) (((cur & 1u) << 2) | ((cur << 2) & 8u) | ((cur << 4) & 0x40u) |
                        ((cur << 1) & 0x10u) | ((cur << 3) & 0x80u) |
                        ((cur >> 4) & 2u) | ((cur >> 6) & 1u) |
                        ((cur >> 2) & 0x20u));
            break;
        case 3:
            cur = (u8) (((cur << 4) & 0x10u) | ((cur >> 1) & 1u) |
                        ((cur << 3) & 0x20u) | ((cur >> 2) & 2u) |
                        ((cur >> 1) & 8u) | ((cur << 1) & 0x40u) |
                        ((cur << 1) & 0x80u) | ((cur >> 5) & 4u));
            break;
        case 4:
            cur = (u8) (((cur << 3) & 8u) | ((cur << 4) & 0x20u) |
                        ((cur >> 1) & 2u) | ((cur << 4) & 0x80u) |
                        ((cur << 2) & 0x40u) | ((cur >> 3) & 4u) |
                        ((cur >> 2) & 0x10u) | ((cur >> 7) & 1u));
            break;
        case 5:
            cur = (u8) (((cur & 1u) << 5) | ((cur << 5) & 0x40u) | ((cur & 4u) << 5) |
                        (cur & 8u) | ((cur >> 2) & 4u) | ((cur >> 5) & 1u) |
                        ((cur >> 5) & 2u) | ((cur >> 3) & 0x10u));
            break;
        case 6:
            cur = (u8) (((cur << 6) & 0x40u) | (cur & 2u) | ((cur >> 2) & 1u) |
                        ((cur << 2) & 0x20u) | (cur & 0x10u) | ((cur << 2) & 0x80u) |
                        ((cur >> 4) & 4u) | ((cur >> 4) & 8u));
            break;
        }
        cur ^= keys[prev % 13u];
        cur ^= prev;
        data[i] = (u8) cur;
        prev = orig;
    }
    gci_checksum(data + 16, len - 16, check);
    return memcmp(check, data, 16) == 0 ? TRUE : FALSE;
}

/* Classify decrypted GmSaveData (size 0x1790 at block offset +0x20).
 * Melee on Vita stores GmSaveData in native little-endian; Dolphin/GameCube
 * stores it big-endian.  Returns TRUE when fields clearly indicate big-endian. */
static BOOL gci_save_is_big_endian(const u8* sd)
{
    int be_votes = 0;
    int le_votes = 0;
    int i;
    {
        const u16 chars = read_le16(sd + 0x0000);
        const BOOL le_ok = (chars & (u16) ~0x1FFFu) == 0u;
        const BOOL be_ok = (swap_u16(chars) & (u16) ~0x1FFFu) == 0u;
        if (!le_ok && be_ok) be_votes += 2;
        else if (le_ok && !be_ok) le_votes += 2;
    }
    {
        const u16 stages = read_le16(sd + 0x0002);
        const BOOL le_ok = (stages & (u16) ~0x0FFFu) == 0u;
        const BOOL be_ok = (swap_u16(stages) & (u16) ~0x0FFFu) == 0u;
        if (!le_ok && be_ok) be_votes += 2;
        else if (le_ok && !be_ok) le_votes += 2;
    }
    {
        const u32 coins = read_le32(sd + 0x0008);
        if (coins != 0u) {
            const BOOL le_ok = coins <= 9999u;
            const BOOL be_ok = swap_u32(coins) <= 9999u;
            if (!le_ok && be_ok) be_votes += 3;
            else if (le_ok && !be_ok) le_votes += 3;
        }
    }
    {
        const u32 life_coins = read_le32(sd + 0x000C);
        if (life_coins != 0u) {
            const BOOL le_ok = life_coins <= 0x00FFFFFFu;
            const BOOL be_ok = swap_u32(life_coins) <= 0x00FFFFFFu;
            if (!le_ok && be_ok) be_votes += 2;
            else if (le_ok && !be_ok) le_votes += 2;
        }
    }
    for (i = 0; i < 6; ++i) {
        const u32 cnt = read_le32(sd + 0x01B0 + (size_t) i * 4u);
        if (cnt != 0u) {
            const BOOL le_ok = cnt <= 0x00FFFFFFu;
            const BOOL be_ok = swap_u32(cnt) <= 0x00FFFFFFu;
            if (!le_ok && be_ok) be_votes += 1;
            else if (le_ok && !be_ok) le_votes += 1;
        }
    }
    {
        const u64 events = read_le64(sd + 0x0200);
        const u64 mask = UINT64_C(0x0007FFFFFFFFFFFF);
        const BOOL le_ok = (events & ~mask) == 0u;
        const BOOL be_ok = (swap_u64(events) & ~mask) == 0u;
        if (!le_ok && be_ok) be_votes += 2;
        else if (le_ok && !be_ok) le_votes += 2;
    }
    {
        const u16 tcount = read_le16(sd + 0x0468);
        if (tcount != 0u) {
            const BOOL le_ok = tcount <= 293u;
            const BOOL be_ok = swap_u16(tcount) <= 293u;
            if (!le_ok && be_ok) be_votes += 3;
            else if (le_ok && !be_ok) le_votes += 3;
        }
    }
    {
        const u16 tcat = read_le16(sd + 0x046A);
        const BOOL le_ok = (tcat & (u16) ~0x01FFu) == 0u;
        const BOOL be_ok = (swap_u16(tcat) & (u16) ~0x01FFu) == 0u;
        if (!le_ok && be_ok) be_votes += 2;
        else if (le_ok && !be_ok) le_votes += 2;
    }
    for (i = 0; i < 293; ++i) {
        const u16 tf = read_le16(sd + 0x046C + (size_t) i * 2u);
        if (tf != 0u) {
            const BOOL le_ok = tf <= 99u;
            const BOOL be_ok = swap_u16(tf) <= 99u;
            if (!le_ok && be_ok) be_votes += 1;
            else if (le_ok && !be_ok) le_votes += 1;
        }
    }
    return be_votes > 0 && be_votes > le_votes ? TRUE : FALSE;
}

static BOOL export_gci(s32 file_no)
{
    const CARDStat* stat;
    char safe_name[CARD_FILENAME_MAX + 1];
    char source[64], target[160], target_tmp[168];
    u8 header[GCI_HEADER_SIZE];
    BOOL ok = FALSE;
    int n;
    if (file_no < 0 || file_no >= CARD_MAX_FILE || !s_index.active[file_no]) return FALSE;
    stat = &s_index.stat[file_no];
    if (stat->length == 0 || (stat->length % GCI_BLOCK_SIZE) != 0) return FALSE;
    if (!is_safe_card_filename(stat->fileName, CARD_FILENAME_MAX)) {
        melee_vita_log_warn("[CARD] refusing export of unsafe filename in slot %ld", (long) file_no);
        return FALSE;
    }
    memcpy(safe_name, stat->fileName, CARD_FILENAME_MAX);
    safe_name[CARD_FILENAME_MAX] = '\0';
    mkdir(s_export_dir, 0777);
    n = snprintf(target, sizeof(target), "%s/%s.gci", s_export_dir, safe_name);
    if (n < 0 || (size_t) n >= sizeof(target)) return FALSE;
    n = snprintf(target_tmp, sizeof(target_tmp), "%s.tmp", target);
    if (n < 0 || (size_t) n >= sizeof(target_tmp)) return FALSE;
    data_path(source, sizeof(source), file_no);
    memset(header, 0, sizeof(header));
    memcpy(header + 0x00, stat->gameName, 4);
    memcpy(header + 0x04, stat->company, 2);
    header[0x06] = 0xff;
    header[0x07] = stat->bannerFormat;
    memcpy(header + 0x08, stat->fileName, CARD_FILENAME_MAX);
    write_be32(header + 0x28, stat->time);
    write_be32(header + 0x2c, stat->iconAddr);
    write_be16(header + 0x30, stat->iconFormat);
    write_be16(header + 0x32, stat->iconSpeed);
    header[0x34] = CARD_ATTR_PUBLIC;
    header[0x35] = 0xff; /* copy count: unrestricted, as Dolphin writes */
    write_be16(header + 0x36, 0xffff);
    write_be16(header + 0x38, (u16) (stat->length / GCI_BLOCK_SIZE));
    write_be16(header + 0x3a, 0xffff);
    write_be32(header + 0x3c, stat->commentAddr);
#ifdef __vita__
    {
        static u8 buffer[4096];
        const SceUID in_fd = sceIoOpen(source, SCE_O_RDONLY, 0);
        SceUID out_fd;
        u32 remain = stat->length;
        if (in_fd < 0) return FALSE;
        out_fd = sceIoOpen(target_tmp, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0666);
        if (out_fd < 0) {
            sceIoClose(in_fd);
            return FALSE;
        }
        ok = sceIoWrite(out_fd, header, sizeof(header)) == (SceSSize) sizeof(header);
        while (ok && remain != 0u) {
            const u32 chunk = remain < sizeof(buffer) ? remain : (u32) sizeof(buffer);
            u32 got = 0u, put = 0u;
            while (got < chunk) {
                const SceSSize r = sceIoRead(in_fd, buffer + got, chunk - got);
                if (r <= 0) { ok = FALSE; break; }
                got += (u32) r;
            }
            while (ok && put < chunk) {
                const SceSSize w = sceIoWrite(out_fd, buffer + put, chunk - put);
                if (w <= 0) { ok = FALSE; break; }
                put += (u32) w;
            }
            remain -= chunk;
        }
        if (ok) {
            const int sr = sceIoSyncByFd(out_fd, 0);
            if (sr < 0 && sr != (int) 0x80010016 && sr != (int) 0x80010058 && sr != (int) 0x80010086)
                ok = FALSE;
        }
        sceIoClose(in_fd);
        if (sceIoClose(out_fd) < 0) ok = FALSE;
    }
#else
    {
        FILE* in = fopen(source, "rb");
        FILE* out;
        if (in == NULL) return FALSE;
        out = fopen(target_tmp, "wb");
        if (out == NULL) { fclose(in); return FALSE; }
        ok = fwrite(header, 1, sizeof(header), out) == sizeof(header) &&
             copy_stream(in, out, stat->length) &&
             fflush(out) == 0;
        if (ok && fsync(fileno(out)) != 0) {
            const int err = errno;
            if (err != EINVAL && err != ENOSYS && err != ENOTSUP) ok = FALSE;
        }
        fclose(in);
        if (fclose(out) != 0) ok = FALSE;
    }
#endif
    if (ok) ok = replace_with_tmp(target_tmp, target);
    if (!ok) {
        if (melee_safe_exists(target)) remove(target_tmp);
        melee_vita_log_warn("[CARD] export failed for %s", safe_name);
        return FALSE;
    }
    melee_vita_log_info("[CARD] exported %s (%u bytes)", safe_name,
                        (unsigned) stat->length);
    return TRUE;
}

static void import_gci(const char* directory, const char* name)
{
    char source[256], target[64], target_tmp[72], done[288];
    u8 header[GCI_HEADER_SIZE];
    char file_name[CARD_FILENAME_MAX + 1];
    CARDStat* stat;
    CARDStat prev_stat;
    u8 prev_active;
    FILE* in;
#ifdef __vita__
    SceUID out_fd;
#else
    FILE* out;
#endif
    u32 length, icon_addr, comment_addr, blocks, b;
    s32 file_no;
    BOOL replacing;
    u8* block_buf = NULL;
    u8* save_block = NULL;
    BOOL have_save_block = FALSE;
    u8 best_seq = 0u;
    BOOL copy_ok = TRUE;
    int n;

    n = snprintf(source, sizeof(source), "%s/%s", directory, name);
    if (n < 0 || (size_t) n >= sizeof(source)) {
        melee_vita_log_warn("[CARD] import path too long: %s", name);
        return;
    }
    in = fopen(source, "rb");
    if (in == NULL) return;
    if (fread(header, 1, sizeof(header), in) != sizeof(header)) {
        fclose(in);
        melee_vita_log_warn("[CARD] %s is too small to be a .gci", name);
        return;
    }
    memcpy(file_name, header + 0x08, CARD_FILENAME_MAX);
    file_name[CARD_FILENAME_MAX] = '\0';
    if (!is_safe_card_filename(file_name, CARD_FILENAME_MAX)) {
        fclose(in);
        melee_vita_log_warn("[CARD] %s has an unsafe internal filename; refused", name);
        return;
    }
    length = (u32) read_be16(header + 0x38) * GCI_BLOCK_SIZE;
    if (length == 0u || length > VITA_CARD_BYTES || (length % GCI_BLOCK_SIZE) != 0u) {
        fclose(in);
        melee_vita_log_warn("[CARD] %s has an impossible size (%u)", name, (unsigned) length);
        return;
    }
    icon_addr = read_be32(header + 0x2c);
    comment_addr = read_be32(header + 0x3c);
    if ((icon_addr != 0xFFFFFFFFu && icon_addr >= length) ||
        (comment_addr != 0xFFFFFFFFu && comment_addr >= length)) {
        fclose(in);
        melee_vita_log_warn("[CARD] %s has invalid icon/comment offset", name);
        return;
    }

    file_no = find_name(file_name);
    replacing = file_no >= 0;
    if (replacing) {
        const u64 cur_used = used_bytes_u64();
        const u64 old_len = (u64) s_index.stat[file_no].length;
        const u64 new_used = (cur_used >= old_len ? cur_used - old_len : 0u) + (u64) length;
        if (new_used > (u64) VITA_CARD_BYTES) {
            fclose(in);
            melee_vita_log_warn("[CARD] no room to replace %s (%u bytes)", file_name, (unsigned) length);
            return;
        }
    } else {
        file_no = find_free();
        if (file_no < 0 || used_bytes_u64() + (u64) length > (u64) VITA_CARD_BYTES) {
            fclose(in);
            melee_vita_log_warn("[CARD] no room to import %s", file_name);
            return;
        }
    }

    data_path(target, sizeof(target), file_no);
    /* finish an interrupted replace of the save first: the import writes the same <slot>.tmp */
    if (replacing) (void) recover_slot(target, s_index.stat[file_no].length);
    n = snprintf(target_tmp, sizeof(target_tmp), "%s.tmp", target);
    if (n < 0 || (size_t) n >= sizeof(target_tmp)) {
        fclose(in);
        return;
    }
    block_buf = (u8*) malloc(GCI_BLOCK_SIZE);
    save_block = (u8*) malloc(GCI_BLOCK_SIZE);
    if (block_buf == NULL || save_block == NULL) {
        free(block_buf);
        free(save_block);
        fclose(in);
        return;
    }
#ifdef __vita__
    out_fd = sceIoOpen(target_tmp, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0666);
    if (out_fd < 0) {
        free(block_buf);
        free(save_block);
        fclose(in);
        return;
    }
#else
    out = fopen(target_tmp, "wb");
    if (out == NULL) {
        free(block_buf);
        free(save_block);
        fclose(in);
        return;
    }
#endif

    blocks = length / GCI_BLOCK_SIZE;
    for (b = 0u; b < blocks; ++b) {
        if (fread(block_buf, 1, GCI_BLOCK_SIZE, in) != GCI_BLOCK_SIZE) {
            copy_ok = FALSE;
            break;
        }
#ifdef __vita__
        {
            u32 put = 0u;
            while (put < GCI_BLOCK_SIZE) {
                const SceSSize w = sceIoWrite(out_fd, block_buf + put, GCI_BLOCK_SIZE - put);
                if (w <= 0) { copy_ok = FALSE; break; }
                put += (u32) w;
            }
            if (!copy_ok) break;
        }
#else
        if (fwrite(block_buf, 1, GCI_BLOCK_SIZE, out) != GCI_BLOCK_SIZE) {
            copy_ok = FALSE;
            break;
        }
#endif
        if (b >= 1u && memcmp(header, "GAL", 3) == 0 &&
            (header[3] == 'E' || header[3] == 'P' || header[3] == 'J')) {
            u8 dec[GCI_BLOCK_SIZE];
            memcpy(dec, block_buf, GCI_BLOCK_SIZE);
            if (gci_decrypt_block(dec, (int) GCI_BLOCK_SIZE) &&
                dec[0x10] == 0u && dec[0x11] == 1u) {
                const u8 seq = dec[0x12];
                if (!have_save_block || (s8) (seq - best_seq) >= 0) {
                    memcpy(save_block, dec, GCI_BLOCK_SIZE);
                    best_seq = seq;
                    have_save_block = TRUE;
                }
            }
        }
    }
#ifdef __vita__
    if (copy_ok) {
        const int sr = sceIoSyncByFd(out_fd, 0);
        if (sr < 0 && sr != (int) 0x80010016 && sr != (int) 0x80010058 && sr != (int) 0x80010086)
            copy_ok = FALSE;
    }
    fclose(in);
    if (sceIoClose(out_fd) < 0) copy_ok = FALSE;
#else
    if (copy_ok && fflush(out) != 0) copy_ok = FALSE;
    if (copy_ok && fsync(fileno(out)) != 0) {
        const int err = errno;
        if (err != EINVAL && err != ENOSYS && err != ENOTSUP) copy_ok = FALSE;
    }
    fclose(in);
    if (fclose(out) != 0) copy_ok = FALSE;
#endif
    free(block_buf);

    if (!copy_ok) {
        free(save_block);
        remove(target_tmp);
        melee_vita_log_warn("[CARD] %s is shorter than its header claims or failed to write", name);
        return;
    }

    /* C75: refuse big-endian GameCube/Dolphin saves rather than corrupting Vita progress. */
    if (have_save_block && gci_save_is_big_endian(save_block + 0x20)) {
        free(save_block);
        remove(target_tmp);
        n = snprintf(done, sizeof(done), "%s.unsupported", source);
        if (n >= 0 && (size_t) n < sizeof(done)) {
            remove(done);
            rename(source, done);
        }
        melee_vita_log_warn("[CARD] refused big-endian Dolphin/GC save %s (renamed to .gci.unsupported)", name);
        return;
    }
    free(save_block);

    /* (identical bytes = this same import, cut short on an earlier start: the backup made then must stay) */
    if (replacing && !file_matches_gci(target, source, length)) {
        /* the player's progress about to be replaced is kept as export/<name>.gci.before-import (the plain .gci is overwritten by the next save) */
        char mirror[160], kept[184];
        if (!export_gci(file_no)) {
            remove(target_tmp);
            melee_vita_log_warn("[CARD] %s not imported: the save it would replace could not be backed up", file_name);
            return;
        }
        snprintf(mirror, sizeof(mirror), "%s/%s.gci", s_export_dir, file_name);
        snprintf(kept, sizeof(kept), "%s.before-import", mirror);
        remove(kept);
        if (rename(mirror, kept) != 0) {
            remove(target_tmp);
            melee_vita_log_warn("[CARD] %s not imported: the old save could not be kept aside", file_name);
            return;
        }
        melee_vita_log_boot("[CARD] replacing %s (old save kept as %s)", file_name, kept);
    }
    if (!replace_with_tmp(target_tmp, target)) {
        remove(target_tmp);
        melee_vita_log_warn("[CARD] failed to commit imported save %s", file_name);
        return;
    }

    stat = &s_index.stat[file_no];
    prev_stat = *stat;
    prev_active = s_index.active[file_no];
    stat_from_gci(header, length, stat);
    s_index.active[file_no] = TRUE;
    if (!save_index()) {
        *stat = prev_stat;
        s_index.active[file_no] = prev_active;
        return;
    }
    /* Renamed rather than deleted: the import is repeatable if something in
     * the save turns out to be wrong, and nothing of the user's is thrown
     * away. */
    n = snprintf(done, sizeof(done), "%s.imported", source);
    if (n >= 0 && (size_t) n < sizeof(done)) {
        remove(done);
        rename(source, done);
    }
    melee_vita_log_boot("[CARD] imported %s (%u bytes)", file_name, (unsigned) length);
}

static BOOL has_gci_suffix(const char* name)
{
    const size_t length = strlen(name);
    return length > 4u && strcasecmp(name + length - 4u, ".gci") == 0;
}

static void import_gci_directory(const char* directory)
{
    DIR* dir = opendir(directory);
    struct dirent* entry;
    if (dir == NULL) return;
    while ((entry = readdir(dir)) != NULL)
        if (has_gci_suffix(entry->d_name)) import_gci(directory, entry->d_name);
    closedir(dir);
}

static void import_gci_files(void)
{
    mkdir(s_import_dir, 0777);
    import_gci_directory(s_import_dir);
    import_gci_directory(s_save_dir);
}

void CARDInit(const char* game, const char* maker)
{
    if (game != NULL) memcpy(s_game, game, sizeof(s_game));
    if (maker != NULL) memcpy(s_maker, maker, sizeof(s_maker));
    if (!s_initialized) {
        load_index();
        if (!s_read_only) {
            s32 i;
            for (i = 0; i < CARD_MAX_FILE; ++i) {
                char path[64];
                if (!s_index.active[i]) continue;
                data_path(path, sizeof(path), i);
                (void) recover_slot(path, s_index.stat[i].length);   /* (unreadable: left alone, asked about when the game reads it) */
            }
            import_gci_files();
        }
    }
    s_initialized = TRUE;
}

void CARDSetGameAndMaker(s32 channel, const char* game, const char* maker)
{
    if (channel != 0) return;
    if (game != NULL) memcpy(s_game, game, sizeof(s_game));
    if (maker != NULL) memcpy(s_maker, maker, sizeof(s_maker));
}

s32 CARDGetResultCode(s32 channel)
{
    return channel >= 0 && channel < 2 ? s_result[channel] : CARD_RESULT_FATAL_ERROR;
}

int CARDProbe(s32 channel)
{
    return channel == 0 && !s_read_only ? TRUE : FALSE;
}

s32 CARDProbeEx(s32 channel, s32* mem_size, s32* sector_size)
{
    s32 result = channel_result(channel);
    if (result == CARD_RESULT_READY) {
        if (mem_size != NULL) *mem_size = (s32) (VITA_CARD_BYTES / (1024u * 1024u));
        if (sector_size != NULL) *sector_size = VITA_CARD_SECTOR;
    }
    set_result(channel, result);
    return result;
}

s32 CARDMount(s32 channel, void* work_area, CARDCallback detach_callback)
{
    s32 result = channel_result(channel);
    (void) work_area;
    if (result == CARD_RESULT_READY) {
        s_mounted = TRUE;
        s_detach_callback = detach_callback;
    }
    set_result(channel, result);
    return result;
}

s32 CARDMountAsync(s32 channel, void* work_area, CARDCallback detach_callback,
                   CARDCallback attach_callback)
{
    s32 result = CARDMount(channel, work_area, detach_callback);
    queue_completion(attach_callback, channel, result);
    return result;
}

s32 CARDUnmount(s32 channel)
{
    s32 result = channel_result(channel);
    if (result == CARD_RESULT_READY) {
        s_mounted = FALSE;
        s_detach_callback = NULL;
    }
    set_result(channel, result);
    return result;
}

s32 CARDCheck(s32 channel)
{
    s32 result = channel_result(channel);
    set_result(channel, result);
    return result;
}

s32 CARDCheckAsync(s32 channel, CARDCallback callback)
{
    s32 result = CARDCheck(channel);
    queue_completion(callback, channel, result);
    return result;
}

s32 CARDFreeBlocks(s32 channel, s32* bytes_unused, s32* files_unused)
{
    s32 i;
    s32 files = 0;
    s32 result = channel_result(channel);
    if (result != CARD_RESULT_READY) return result;
    for (i = 0; i < CARD_MAX_FILE; ++i) files += !s_index.active[i];
    if (bytes_unused != NULL) *bytes_unused = (s32) VITA_CARD_BYTES - used_bytes();
    if (files_unused != NULL) *files_unused = files;
    return CARD_RESULT_READY;
}

static int card_io_max_attempts(void)
{
#ifdef __vita__
    int max_attempts = 5; /* short transient I/O retry; extends to 2.5 s (50 x 50 ms) across post-resume SD2Vita remount */
    if (melee_vita_resume_epoch != NULL) {
        const uint32_t ep = melee_vita_resume_epoch();
        const u64 now = mio_now_us();
        if (ep != s_card_seen_resume_epoch) {
            s_card_seen_resume_epoch = ep;
            s_card_resume_grace_until_us = now + 5000000ull;
        }
        if (s_card_resume_grace_until_us != 0ull && now < s_card_resume_grace_until_us)
            max_attempts = 50;
    }
    return max_attempts;
#else
    return 1;
#endif
}

static void card_io_retry_wait(int* max_attempts)
{
#ifdef __vita__
    sceKernelDelayThread(50u * 1000u);
    if (melee_vita_resume_epoch != NULL) {
        const uint32_t ep = melee_vita_resume_epoch();
        if (ep != s_card_seen_resume_epoch) {
            s_card_seen_resume_epoch = ep;
            s_card_resume_grace_until_us = mio_now_us() + 5000000ull;
            if (*max_attempts < 50) *max_attempts = 50;
        }
    }
#else
    (void) max_attempts;
#endif
}

static BOOL create_slot_file_once(const char* path, u32 size)
{
    static const u8 k_zeros[4096];
#ifdef __vita__
    SceUID fd = sceIoOpen(path, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0666);
    u32 remain = size;
    BOOL ok = TRUE;
    if (fd < 0) return FALSE;
    while (ok && remain > 0u) {
        const u32 chunk = remain < sizeof(k_zeros) ? remain : (u32) sizeof(k_zeros);
        u32 put = 0u;
        while (put < chunk) {
            const SceSSize w = sceIoWrite(fd, k_zeros + put, chunk - put);
            if (w <= 0) { ok = FALSE; break; }
            put += (u32) w;
        }
        remain -= chunk;
    }
    if (ok) {
        const int sr = sceIoSyncByFd(fd, 0);
        if (sr < 0 && sr != (int) 0x80010016 && sr != (int) 0x80010058 && sr != (int) 0x80010086)
            ok = FALSE;
    }
    if (sceIoClose(fd) < 0) ok = FALSE;
    if (!ok) (void) sceIoRemove(path);
    return ok;
#else
    FILE* file = fopen(path, "wb");
    u32 remain = size;
    BOOL ok = TRUE;
    if (file == NULL) return FALSE;
    while (ok && remain > 0u) {
        const u32 chunk = remain < sizeof(k_zeros) ? remain : (u32) sizeof(k_zeros);
        if (fwrite(k_zeros, 1, chunk, file) != chunk) ok = FALSE;
        remain -= chunk;
    }
    if (ok && fflush(file) != 0) ok = FALSE;
    if (ok && fsync(fileno(file)) != 0) {
        const int err = errno;
        if (err != EINVAL && err != ENOSYS && err != ENOTSUP) ok = FALSE;
    }
    if (fclose(file) != 0) ok = FALSE;
    if (!ok) (void) remove(path);
    return ok;
#endif
}

static BOOL create_slot_file(const char* path, u32 size)
{
    int max_attempts = card_io_max_attempts();
    int attempt;
    for (attempt = 0; attempt < max_attempts; ++attempt) {
        if (attempt > 0) card_io_retry_wait(&max_attempts);
        if (create_slot_file_once(path, size)) return TRUE;
    }
    return FALSE;
}

s32 CARDCreate(s32 channel, const char* name, u32 size, CARDFileInfo* info)
{
    s32 file_no;
    char path[64];
    s32 result = channel_result(channel);
    if (result != CARD_RESULT_READY) return result;
    if (name == NULL || info == NULL || strnlen(name, CARD_FILENAME_MAX + 1u) > CARD_FILENAME_MAX)
        return CARD_RESULT_NAMETOOLONG;
    if (!is_safe_card_filename(name, CARD_FILENAME_MAX)) return CARD_RESULT_FATAL_ERROR;
    if (find_name(name) >= 0) return CARD_RESULT_EXIST;
    if (size == 0u || (size % VITA_CARD_SECTOR) != 0u || size > VITA_CARD_BYTES ||
        used_bytes_u64() + (u64) size > (u64) VITA_CARD_BYTES) return CARD_RESULT_INSSPACE;
    file_no = find_free();
    if (file_no < 0) return CARD_RESULT_LIMIT;
    data_path(path, sizeof(path), file_no);
    if (!create_slot_file(path, size)) return CARD_RESULT_IOERROR;
    memset(&s_index.stat[file_no], 0, sizeof(CARDStat));
    strncpy(s_index.stat[file_no].fileName, name, CARD_FILENAME_MAX);
    s_index.stat[file_no].length = size;
    memcpy(s_index.stat[file_no].gameName, s_game, sizeof(s_game));
    memcpy(s_index.stat[file_no].company, s_maker, sizeof(s_maker));
    s_index.stat[file_no].iconAddr = 0xFFFFFFFFu;
    s_index.stat[file_no].commentAddr = 0xFFFFFFFFu;
    s_index.active[file_no] = TRUE;
    if (!save_index()) {
        s_index.active[file_no] = FALSE;
        remove(path);
        return CARD_RESULT_IOERROR;
    }
    pending_lock();
    clear_slot_dirty_locked(file_no);
    s_stale_gci_name[file_no][0] = '\0';
    pending_unlock();
    info->chan = channel;
    info->fileNo = file_no;
    info->offset = 0;
    info->length = (s32) size;
    info->iBlock = 0;
    return CARD_RESULT_READY;
}

s32 CARDCreateAsync(s32 channel, const char* name, u32 size, CARDFileInfo* info,
                    CARDCallback callback)
{
    s32 result = CARDCreate(channel, name, size, info);
    set_result(channel, result);
    queue_completion(callback, channel, result);
    return result;
}

s32 CARDFastOpen(s32 channel, s32 file_no, CARDFileInfo* info)
{
    s32 result = channel_result(channel);
    if (result != CARD_RESULT_READY) return result;
    if (info == NULL || file_no < 0 || file_no >= CARD_MAX_FILE || !s_index.active[file_no])
        return CARD_RESULT_NOFILE;
    info->chan = channel;
    info->fileNo = file_no;
    info->offset = 0;
    info->length = (s32) s_index.stat[file_no].length;
    info->iBlock = 0;
    return CARD_RESULT_READY;
}

s32 CARDOpen(s32 channel, const char* name, CARDFileInfo* info)
{
    s32 file_no = find_name(name);
    if (channel_result(channel) != CARD_RESULT_READY) return channel_result(channel);
    return file_no < 0 ? CARD_RESULT_NOFILE : CARDFastOpen(channel, file_no, info);
}

static void reap_deferred_pending(s32 file_no)
{
    if (file_no < 0 || file_no >= CARD_MAX_FILE || !s_pending[file_no].free_deferred) return;
    free(s_pending[file_no].image);
    free(s_pending[file_no].orig);
    memset(&s_pending[file_no], 0, sizeof(s_pending[file_no]));
    __atomic_sub_fetch(&s_deferred_free_count, 1u, __ATOMIC_RELEASE);
}

static void defer_drop_pending(s32 file_no)
{
    if (file_no < 0 || file_no >= CARD_MAX_FILE || s_pending[file_no].image == NULL || s_pending[file_no].free_deferred)
        return;
    s_pending[file_no].free_deferred = 1u;
    __atomic_add_fetch(&s_deferred_free_count, 1u, __ATOMIC_RELEASE);
    __atomic_sub_fetch(&s_pending_count, 1u, __ATOMIC_RELEASE);
}

static void drop_pending(s32 file_no)
{
    if (file_no < 0 || file_no >= CARD_MAX_FILE) return;
    if (s_pending[file_no].free_deferred) {
        reap_deferred_pending(file_no);
        return;
    }
    if (s_pending[file_no].image == NULL) return;
    free(s_pending[file_no].image);
    free(s_pending[file_no].orig);
    memset(&s_pending[file_no], 0, sizeof(s_pending[file_no]));
    __atomic_sub_fetch(&s_pending_count, 1u, __ATOMIC_RELEASE);
}

/* Writes a buffered save as one atomic replace (vita_safe_replace.h); nothing is written when the image equals what the file held.  On a
 * write error the image is kept (the next poll / close / flush tries again) and FALSE is returned.
 * When quiet == true (suspend callback), never logs, calls stdio, or calls free(); records errors atomically and defers buffer free
 * for melee_vita_card_poll() on the game thread. */
static BOOL commit_pending(s32 file_no, bool quiet)
{
    char path[64];
    VitaCardPending* p;
    if (file_no < 0 || file_no >= CARD_MAX_FILE) return TRUE;
    if (s_pending[file_no].free_deferred) {
        if (!quiet) reap_deferred_pending(file_no);
        return TRUE;
    }
    if (s_pending[file_no].image == NULL) return TRUE;
    p = &s_pending[file_no];
    if (p->orig != NULL && memcmp(p->image, p->orig, p->size) == 0) {
        if (quiet) defer_drop_pending(file_no);
        else drop_pending(file_no);   /* the game wrote back what was there: no write, no export */
        return TRUE;
    }
    data_path(path, sizeof(path), file_no);
    if (!write_file_atomic_ex(path, p->image, p->size, !quiet && p->fails == 0u)) {
        static unsigned s_write_errors;
        if (p->fails < VITA_CARD_BACKOFF_MAX) ++p->fails;
        p->last_write_us = mio_now_us();   /* retried by the poll after another idle period */
        if (quiet) {
            __atomic_fetch_add(&s_suspend_flush_errs, 1u, __ATOMIC_RELAXED);
        } else if (s_write_errors++ < 4u) {
            melee_vita_log_err("[CARD] could not write %s (%u bytes); kept in memory, will retry", path, (unsigned) p->size);
        }
        return FALSE;
    }
    mark_slot_dirty_locked(file_no, mio_now_us() + VITA_CARD_EXPORT_DELAY_US);   /* changed content: poll / flush mirrors it to save/export */
    if (quiet) defer_drop_pending(file_no);
    else drop_pending(file_no);
    return TRUE;
}

/* Reads [offset, offset + length) from an active slot file of size `slot_length`, retrying across transient post-resume
 * SD2Vita remounts on Vita.  Returns FALSE if the range cannot be read completely. */
static BOOL read_slot_range_once(const char* path, u8* dst, size_t length, long offset, u32 slot_length)
{
    int max_attempts = card_io_max_attempts();
    int attempt;
    for (attempt = 0; attempt < max_attempts; ++attempt) {
        FILE* file;
        if (attempt > 0) {
            card_io_retry_wait(&max_attempts);
            (void) recover_slot(path, slot_length);
        }
        file = fopen(path, "rb");
        if (file != NULL) {
            BOOL ok = (offset == 0L || fseek(file, offset, SEEK_SET) == 0);
            if (ok) {
                const size_t got = fread(dst, 1, length, file);
                const int ferr = ferror(file);
                ok = (got == length && !ferr);
            }
            fclose(file);
            if (ok) return TRUE;
        }
    }
    return FALSE;
}

/* As above; when the card does not give the file, the player is told and can try again.  A file that is readable but too short, or confirmed not
 * there, is an error at once. */
static BOOL read_slot_range(const char* path, u8* dst, size_t length, long offset, u32 slot_length)
{
    int asks = 0;
    for (;;) {
        if (read_slot_range_once(path, dst, length, offset, slot_length)) return TRUE;
        if (melee_read3(path, NULL, 0u, NULL) != MELEE_READ_CANNOT) return FALSE;
        melee_vita_log_err("[CARD] %s cannot be read; left as it is", path);
        if (!melee_read3_ask(BUI_ERR_SAVE_READ, path, &asks)) return FALSE;
    }
}

/* Reads an existing active slot file completely into `dst`, retrying across transient post-resume SD2Vita remounts on Vita.
 * Returns FALSE if the file cannot be opened or read in full so callers NEVER silently overwrite an existing save with zeros. */
static BOOL read_slot_exact(const char* path, u8* dst, size_t total)
{
    return read_slot_range(path, dst, total, 0L, (u32) total);
}

/* The buffered image of a file (made on its first write by reading the existing slot file completely).
 * Sets *io_error = TRUE when an active slot file cannot be read in full (never silently proceeds with zeroed RAM). */
static VitaCardPending* pending_for(s32 file_no, const char* path, BOOL* io_error)
{
    VitaCardPending* p = &s_pending[file_no];
    const u32 total = s_index.stat[file_no].length;
    u8* img;
    u8* orig;
    *io_error = FALSE;
    if (p->free_deferred) reap_deferred_pending(file_no);
    if (p->image != NULL) {
        if (p->size == total) return p;
        *io_error = TRUE;
        return NULL;
    }
    if (total == 0u) return NULL;
    img = (u8*) calloc(1, total);
    orig = (u8*) calloc(1, total);
    if (img == NULL) { free(orig); return NULL; }
    /* Release pending_lock() across the blocking/retrying card read so power_callback suspend flush never times out behind a 2.5 s SD2Vita remount. */
    pending_unlock();
    if (!read_slot_exact(path, img, total)) {
        pending_lock();
        free(img);
        free(orig);
        *io_error = TRUE;
        melee_vita_log_err("[CARD] refusing buffered write to %s (%u bytes): existing slot could not be read", path, (unsigned) total);
        return NULL;
    }
    pending_lock();
    if (!s_index.active[file_no] || s_index.stat[file_no].length != total) {
        free(img);
        free(orig);
        *io_error = TRUE;
        return NULL;
    }
    if (p->free_deferred) reap_deferred_pending(file_no);
    if (p->image != NULL) {
        free(img);
        free(orig);
        if (p->size == total) return p;
        *io_error = TRUE;
        return NULL;
    }
    p->image = img;
    p->orig = orig;
    if (p->orig != NULL) memcpy(p->orig, p->image, total);   /* (no memory for the copy: the save is simply always written) */
    p->size = total;
    __atomic_add_fetch(&s_pending_count, 1u, __ATOMIC_RELEASE);
    return p;
}

s32 CARDClose(CARDFileInfo* info)
{
    s32 result = CARD_RESULT_READY;
    if (info == NULL) return CARD_RESULT_FATAL_ERROR;
    if (info->fileNo >= 0 && info->fileNo < CARD_MAX_FILE) {
        /* The save itself is on the card when this returns.  Its .gci mirror follows from the poll (VITA_CARD_EXPORT_DELAY_US): Melee closes
         * the file after every 8 KiB block, and mirroring the whole file each time doubled the synced writes of a save, on the game thread. */
        pending_lock();
        if (!commit_pending(info->fileNo, false)) result = CARD_RESULT_IOERROR;
        pending_unlock();
    }
    info->chan = -1;
    return result;
}

static s32 transfer_locked(const CARDFileInfo* info, void* buffer, s32 length, s32 offset, BOOL writing);
static s32 transfer(const CARDFileInfo* info, void* buffer, s32 length, s32 offset, BOOL writing)
{
    s32 r;
    pending_lock();
    r = transfer_locked(info, buffer, length, offset, writing);
    pending_unlock();
    return r;
}

static s32 transfer_locked(const CARDFileInfo* info, void* buffer, s32 length, s32 offset,
                           BOOL writing)
{
    char path[64];
    FILE* file;
    size_t transferred;
    if (info == NULL || buffer == NULL || info->chan != 0 || info->fileNo < 0 ||
        info->fileNo >= CARD_MAX_FILE || !s_index.active[info->fileNo]) return CARD_RESULT_NOFILE;
    if (length < 0 || offset < 0 || (u32) offset + (u32) length > s_index.stat[info->fileNo].length)
        return CARD_RESULT_IOERROR;
    data_path(path, sizeof(path), info->fileNo);
    if (s_pending[info->fileNo].free_deferred) reap_deferred_pending(info->fileNo);
    if (s_pending[info->fileNo].image == NULL) (void) recover_slot(path, s_index.stat[info->fileNo].length);
    if (writing) {
        BOOL io_error = FALSE;
        /* buffered: patch the RAM image; the file is replaced once, atomically, at CARDClose (see VitaCardPending) */
        VitaCardPending* p = pending_for(info->fileNo, path, &io_error);
        if (io_error) return CARD_RESULT_IOERROR;
        if (p != NULL) {
            memcpy(p->image + offset, buffer, (size_t) length);
            p->last_write_us = mio_now_us();
            s_xferred[0] = length;
            return CARD_RESULT_READY;
        }
        /* no memory for the image: copy-on-write of the whole file now, as before (never with zeroed RAM if unreadable) */
        {
            const size_t total = s_index.stat[info->fileNo].length;
            u8* image = total != 0 ? (u8*) calloc(1, total) : NULL;
            if (image != NULL) {
                BOOL ok;
                if (!read_slot_exact(path, image, total)) {
                    free(image);
                    melee_vita_log_err("[CARD] refusing unbuffered write to %s (%u bytes): existing slot could not be read", path, (unsigned) total);
                    return CARD_RESULT_IOERROR;
                }
                memcpy(image + offset, buffer, (size_t) length);
                ok = write_file_atomic(path, image, total);
                free(image);
                if (!ok) return CARD_RESULT_IOERROR;
                mark_slot_dirty_locked(info->fileNo, 0u);
                s_xferred[0] = length;
                return CARD_RESULT_READY;
            }
        }
    } else if (s_pending[info->fileNo].image != NULL) {
        memcpy(buffer, s_pending[info->fileNo].image + offset, (size_t) length);   /* a read sees the buffered writes */
        s_xferred[0] = length;
        return CARD_RESULT_READY;
    } else {
        /* Unbuffered read: release pending_lock across potential post-resume SD2Vita retry sleeps. */
        const u32 slot_len = s_index.stat[info->fileNo].length;
        BOOL ok;
        pending_unlock();
        ok = read_slot_range(path, (u8*) buffer, (size_t) length, (long) offset, slot_len);
        pending_lock();
        if (!ok) return CARD_RESULT_IOERROR;
        s_xferred[0] = length;
        return CARD_RESULT_READY;
    }
    file = fopen(path, writing ? "r+b" : "rb");
    if (file == NULL || fseek(file, offset, SEEK_SET) != 0) {
        if (file != NULL) fclose(file);
        return CARD_RESULT_IOERROR;
    }
    transferred = writing ? fwrite(buffer, 1, (size_t) length, file)
                          : fread(buffer, 1, (size_t) length, file);
    if (fclose(file) != 0 || transferred != (size_t) length) return CARD_RESULT_IOERROR;
    if (writing) mark_slot_dirty_locked(info->fileNo, 0u);
    s_xferred[0] = length;
    return CARD_RESULT_READY;
}

s32 CARDRead(const CARDFileInfo* info, void* address, s32 length, s32 offset)
{
    return transfer(info, address, length, offset, FALSE);
}

s32 CARDReadAsync(const CARDFileInfo* info, void* address, s32 length, s32 offset,
                  CARDCallback callback)
{
    s32 result = CARDRead(info, address, length, offset);
    s32 channel = info != NULL ? info->chan : 0;
    set_result(channel, result);
    queue_completion(callback, channel, result);
    return result;
}

s32 CARDWrite(const CARDFileInfo* info, const void* address, s32 length, s32 offset)
{
    return transfer(info, (void*) address, length, offset, TRUE);
}

s32 CARDWriteAsync(const CARDFileInfo* info, const void* address, s32 length, s32 offset,
                   CARDCallback callback)
{
    s32 result = CARDWrite(info, address, length, offset);
    s32 channel = info != NULL ? info->chan : 0;
    set_result(channel, result);
    queue_completion(callback, channel, result);
    return result;
}

s32 CARDGetXferredBytes(s32 channel)
{
    return channel >= 0 && channel < 2 ? s_xferred[channel] : 0;
}

s32 CARDGetStatus(s32 channel, s32 file_no, CARDStat* stat)
{
    s32 result = channel_result(channel);
    if (result != CARD_RESULT_READY) return result;
    if (stat == NULL || file_no < 0 || file_no >= CARD_MAX_FILE || !s_index.active[file_no])
        return CARD_RESULT_NOFILE;
    *stat = s_index.stat[file_no];
    return CARD_RESULT_READY;
}

s32 CARDSetStatus(s32 channel, s32 file_no, const CARDStat* stat)
{
    CARDStat prev_stat;
    char name[CARD_FILENAME_MAX];
    u32 length;
    u8 export_now = 0u;
    s32 result = channel_result(channel);
    if (result != CARD_RESULT_READY) return result;
    if (stat == NULL || file_no < 0 || file_no >= CARD_MAX_FILE || !s_index.active[file_no])
        return CARD_RESULT_NOFILE;
    prev_stat = s_index.stat[file_no];
    memcpy(name, prev_stat.fileName, sizeof(name));
    length = prev_stat.length;
    s_index.stat[file_no] = *stat;
    memcpy(s_index.stat[file_no].fileName, name, sizeof(name));
    s_index.stat[file_no].length = length;
    if (memcmp(&prev_stat, &s_index.stat[file_no], sizeof(CARDStat)) == 0)
        return CARD_RESULT_READY;
    if (!save_index()) {
        s_index.stat[file_no] = prev_stat;
        return CARD_RESULT_IOERROR;
    }
    /* Metadata (iconAddr/commentAddr/bannerFormat/time) changed: refresh the .gci header so re-import /
     * rebuild never sees stale 0xFFFFFFFF offsets (which trigger Melee CARD_CMD_GET_STATUS -0x106). */
    pending_lock();
    if (s_pending[file_no].free_deferred) reap_deferred_pending(file_no);
    if (s_pending[file_no].image != NULL) {
        mark_slot_dirty_locked(file_no, 0u);
    } else {
        clear_slot_dirty_locked(file_no);
        export_now = 1u;
    }
    pending_unlock();
    if (export_now) (void) export_slot_or_redirty(file_no);
    return CARD_RESULT_READY;
}

s32 CARDSetStatusAsync(s32 channel, s32 file_no, const CARDStat* stat,
                       CARDCallback callback)
{
    s32 result = CARDSetStatus(channel, file_no, stat);
    set_result(channel, result);
    queue_completion(callback, channel, result);
    return result;
}

s32 CARDDelete(s32 channel, const char* name)
{
    s32 file_no;
    CARDStat prev_stat;
    char path[64];
    s32 result = channel_result(channel);
    if (result != CARD_RESULT_READY) return result;
    file_no = find_name(name);
    if (file_no < 0) return CARD_RESULT_NOFILE;
    prev_stat = s_index.stat[file_no];
    s_index.active[file_no] = FALSE;
    memset(&s_index.stat[file_no], 0, sizeof(CARDStat));
    /* Update card.index atomically BEFORE removing the backing slot file so a failed save_index or power loss
     * never leaves a dangling active index entry pointing at a deleted slot file. */
    if (!save_index()) {
        s_index.active[file_no] = TRUE;
        s_index.stat[file_no] = prev_stat;
        return CARD_RESULT_IOERROR;
    }
    pending_lock();
    drop_pending(file_no);
    clear_slot_dirty_locked(file_no);
    s_stale_gci_name[file_no][0] = '\0';
    pending_unlock();
    data_path(path, sizeof(path), file_no);
    (void) remove(path);
    melee_safe_remove_sidecars(path);
    return CARD_RESULT_READY;
}

s32 CARDDeleteAsync(s32 channel, const char* name, CARDCallback callback)
{
    s32 result = CARDDelete(channel, name);
    set_result(channel, result);
    queue_completion(callback, channel, result);
    return result;
}

s32 CARDRename(s32 channel, const char* old_name, const char* new_name)
{
    s32 file_no;
    CARDStat prev_stat;
    char old_safe[CARD_FILENAME_MAX + 1];
    u8 export_now = 0u;
    s32 result = channel_result(channel);
    if (result != CARD_RESULT_READY) return result;
    if (new_name == NULL || strnlen(new_name, CARD_FILENAME_MAX + 1u) > CARD_FILENAME_MAX)
        return CARD_RESULT_NAMETOOLONG;
    if (!is_safe_card_filename(new_name, CARD_FILENAME_MAX)) return CARD_RESULT_FATAL_ERROR;
    if (find_name(new_name) >= 0) return CARD_RESULT_EXIST;
    file_no = find_name(old_name);
    if (file_no < 0) return CARD_RESULT_NOFILE;
    prev_stat = s_index.stat[file_no];
    memcpy(old_safe, prev_stat.fileName, CARD_FILENAME_MAX);
    old_safe[CARD_FILENAME_MAX] = '\0';
    memset(s_index.stat[file_no].fileName, 0, CARD_FILENAME_MAX);
    strncpy(s_index.stat[file_no].fileName, new_name, CARD_FILENAME_MAX);
    if (!save_index()) {
        s_index.stat[file_no] = prev_stat;
        return CARD_RESULT_IOERROR;
    }
    pending_lock();
    if (s_pending[file_no].free_deferred) reap_deferred_pending(file_no);
    if (s_pending[file_no].image != NULL) (void) commit_pending(file_no, false);
    if (s_stale_gci_name[file_no][0] == '\0' && is_safe_card_filename(old_safe, CARD_FILENAME_MAX)) {
        memcpy(s_stale_gci_name[file_no], old_safe, sizeof(s_stale_gci_name[file_no]));
    }
    if (s_pending[file_no].image != NULL) {
        mark_slot_dirty_locked(file_no, 0u);
    } else {
        clear_slot_dirty_locked(file_no);
        export_now = 1u;
    }
    pending_unlock();
    if (export_now) (void) export_slot_or_redirty(file_no);
    return CARD_RESULT_READY;
}

s32 CARDRenameAsync(s32 channel, const char* old_name, const char* new_name,
                    CARDCallback callback)
{
    s32 result = CARDRename(channel, old_name, new_name);
    set_result(channel, result);
    queue_completion(callback, channel, result);
    return result;
}

s32 CARDFormat(s32 channel)
{
    static VitaCardIndex s_format_prev;
    s32 i;
    char path[64];
    s32 result = channel_result(channel);
    if (result != CARD_RESULT_READY) return result;
    s_format_prev = s_index;
    reset_index();
    /* Commit the empty card.index BEFORE removing slot files so a failed save_index never leaves
     * active entries in card.index pointing at already-deleted slot files. */
    if (!save_index()) {
        s_index = s_format_prev;
        return CARD_RESULT_IOERROR;
    }
    for (i = 0; i < CARD_MAX_FILE; ++i) {
        pending_lock();
        drop_pending(i);
        clear_slot_dirty_locked(i);
        s_stale_gci_name[i][0] = '\0';
        pending_unlock();
        if (s_format_prev.active[i]) {
            data_path(path, sizeof(path), i);
            (void) remove(path);
            melee_safe_remove_sidecars(path);
        }
    }
    return CARD_RESULT_READY;
}

s32 CARDFormatAsync(s32 channel, CARDCallback callback)
{
    s32 result = CARDFormat(channel);
    set_result(channel, result);
    queue_completion(callback, channel, result);
    return result;
}
