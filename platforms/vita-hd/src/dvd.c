/* SPDX-License-Identifier: GPL-3.0-or-later */
/* DVD API of the Vita port.  melee-Vita read the raw ISO directly; here the bytes come from the disc layer (disc.c: raw ISO or a cooked
 * tree, RAM cache in front), and "overlay" files (ux0:data/melee-hd/overlay/<path>) replace the disc's file of that path, which generalises
 * melee-Vita's five bundled Giga Bowser costume archives. */
#include "vita_platform.h"
#include "vita_log.h"
#include "vita_disc.h"
#include "vita_paths.h"
#include "vita_io.h"
#include "vita_cores.h"
#include "vita_options.h"
#include "vita_renderer_link.h"
#include "bootui_vita.h"
#include "bootui_ctl.h"   /* BOOTUI_CONTINUE_TIMED_OUT */

#include <dolphin/dvd.h>
#include <dolphin/os.h>

#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>

#include <ctype.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define DVD_COMPLETION_CAPACITY 32
#define DVD_REQUEST_CAPACITY DVD_COMPLETION_CAPACITY
#define DVD_THREAD_STACK (64u * 1024u)
#define DVD_OVERLAY_IO_RETRIES 4
#define DVD_OVERLAY_RESUME_RETRIES 24
#define DVD_OVERLAY_RETRY_MS 25u
#define DVD_OVERLAY_RESUME_WINDOW_US UINT64_C(10000000)

extern uint32_t melee_vita_resume_epoch(void) __attribute__((weak));
extern void melee_disc_fg_begin(void) __attribute__((weak));
extern void melee_disc_fg_end(void) __attribute__((weak));
extern void melee_disc_cache_set_dvd_live(int live) __attribute__((weak));

#ifdef SCE_KERNEL_ATTR_THREAD_PRIO
#define MELEE_DVD_LWMUTEX_ATTR SCE_KERNEL_ATTR_THREAD_PRIO
#else
#define MELEE_DVD_LWMUTEX_ATTR 0
#endif

static atomic_uint s_overlay_seen_resume_epoch;
static atomic_ullong s_overlay_last_resume_us;

static uint32_t dvd_resume_epoch(void)
{
    return melee_vita_resume_epoch != NULL ? melee_vita_resume_epoch() : 0u;
}

static int dvd_recently_resumed(uint32_t epoch)
{
    uint32_t prev;
    uint64_t now, seen;
    if (epoch == 0u) return 0;
    now = mio_now_us();
    prev = atomic_load(&s_overlay_seen_resume_epoch);
    if (epoch > prev) {
        atomic_store(&s_overlay_seen_resume_epoch, epoch);
        atomic_store(&s_overlay_last_resume_us, now);
        return 1;
    }
    seen = atomic_load(&s_overlay_last_resume_us);
    return seen != 0u && now >= seen && (now - seen) < DVD_OVERLAY_RESUME_WINDOW_US;
}

static unsigned overlay_retry_delay_ms(int attempt)
{
    if (attempt <= 1) return DVD_OVERLAY_RETRY_MS;
    if (attempt == 2) return 50u;
    if (attempt == 3) return 100u;
    if (attempt == 4) return 200u;
    return 400u;
}

/* Overlay files.  DVDFileInfo.startAddr is a disc offset; an overlay file gets a tagged one instead: 0x80000000 | slot << 24 | offset in the
 * file (so an overlay file can be at most 16 MiB: larger ones are refused with a log line).  FST entries >= fst_count + slot name them. */
#define VITA_DVD_OVERLAY_BASE 0x80000000u
#define VITA_DVD_OVERLAY_SHIFT 24u
#define VITA_DVD_OVERLAY_OFFSET_MASK 0x00FFFFFFu
#define VITA_DVD_OVERLAY_MAX_LEN (VITA_DVD_OVERLAY_OFFSET_MASK + 1u - DVD_MIN_TRANSFER_SIZE)
#define VITA_DVD_OVERLAY_COUNT 16u

typedef struct {
    char path[96];       /* the disc path it replaces, lower case, no leading slash */
    char host[200];      /* (disc.c lists only overlay files whose host path fits MeleeDiscExtent.path, 200) */
    mio_fd fd;
    u32 length;
    u32 epoch;           /* resume epoch when fd was opened */
} VitaDvdOverlay;

static VitaDvdOverlay s_overlays[VITA_DVD_OVERLAY_COUNT];
static u32 s_overlay_count;
static volatile int s_overlay_lock;   /* overlay reads come from the reader thread and the game thread: the reopen below swaps the fd */

static void overlay_lock(void)
{
    while (__atomic_exchange_n(&s_overlay_lock, 1, __ATOMIC_ACQUIRE)) sceKernelDelayThread(100);
}
static void overlay_unlock(void) { __atomic_store_n(&s_overlay_lock, 0, __ATOMIC_RELEASE); }

typedef struct {
    DVDCommandBlock* block;
    DVDFileInfo* file;
    DVDCBCallback block_callback;
    DVDCallback file_callback;
    s32 result;
    u32 transferred;
} VitaDvdCompletion;

typedef struct {
    DVDCommandBlock* block;
    DVDFileInfo* file;
    DVDCBCallback block_callback;
    DVDCallback file_callback;
    void* output;
    u32 length;
    u32 offset;
    s32 priority;
    u64 queued_at;
} VitaDvdRequest;

static const u8* s_fst;
static u32 s_fst_size;
static u32 s_fst_count;
static s32 s_current_dir;
static BOOL s_initialized;
static volatile int s_fatal_read_error;
static BOOL s_auto_invalidation;
static BOOL s_auto_fatal;
static DVDDiskID s_disk_id;
static VitaDvdCompletion s_completions[DVD_COMPLETION_CAPACITY];
static u32 s_completion_head;
static u32 s_completion_count;
static VitaDvdRequest s_requests[DVD_REQUEST_CAPACITY];
static u32 s_request_head;
static u32 s_request_count;
static u32 s_outstanding_count;
static void* volatile s_inflight_output;   /* the request the reader thread is reading right now (H1: a movie skip waits for it) */
static volatile u32 s_inflight_length;
static SceUID s_request_sema = -1;
static int s_queue_mutex = -1;          /* >= 0 once s_queue_lw exists */
static SceKernelLwMutexWork s_queue_lw; /* light-weight: a syscall only when contended (the game thread polls this queue many times a frame) */
static SceUID s_dvd_thread = -1;
static BOOL s_async_ready;
static BOOL s_async_stopping;
#ifndef MELEE_VITA_RELEASE
static u64 s_async_queue_us;
static u64 s_async_io_us;
static u64 s_async_bytes;
static u32 s_async_reads;
#endif

static u32 read_be32(const void* address)
{
    const u8* p = address;
    return ((u32) p[0] << 24) | ((u32) p[1] << 16) |
           ((u32) p[2] << 8) | p[3];
}

static const u8* fst_entry(u32 index)
{
    return index < s_fst_count ? s_fst + index * 12u : NULL;
}

static BOOL entry_is_dir(u32 index)
{
    const u8* entry = fst_entry(index);
    return entry != NULL && entry[0] != 0;
}

static u32 entry_name_offset(u32 index)
{
    const u8* entry = fst_entry(index);
    return entry == NULL ? 0 : ((u32) entry[1] << 16) |
                               ((u32) entry[2] << 8) | entry[3];
}

static u32 entry_word1(u32 index)
{
    const u8* entry = fst_entry(index);
    return entry == NULL ? 0 : read_be32(entry + 4);
}

static u32 entry_word2(u32 index)
{
    const u8* entry = fst_entry(index);
    return entry == NULL ? 0 : read_be32(entry + 8);
}

static const char* entry_name(u32 index)
{
    u32 table = s_fst_count * 12u;
    u32 offset = entry_name_offset(index);
    if (table > s_fst_size || offset >= s_fst_size - table) return NULL;
    return (const char*) s_fst + table + offset;
}

static BOOL name_equal(const char* name, const char* part, size_t length)
{
    size_t i;
    if (name == NULL || strlen(name) != length) return FALSE;
    for (i = 0; i < length; ++i) {
        if (tolower((unsigned char) name[i]) !=
            tolower((unsigned char) part[i])) return FALSE;
    }
    return TRUE;
}

static s32 find_child(s32 directory, const char* name, size_t length)
{
    u32 i = (u32) directory + 1u;
    u32 end = entry_word2((u32) directory);
    while (i < end && i < s_fst_count) {
        if (name_equal(entry_name(i), name, length)) return (s32) i;
        if (entry_is_dir(i)) {
            u32 next = entry_word2(i);
            i = next > i ? next : i + 1u;
        } else {
            ++i;
        }
    }
    return -1;
}

/* Absolute reads from any thread: an overlay file (tagged offset) or the disc layer. */
static s32 read_at_raw(void* output, u32 length, u32 offset)
{
    if (output == NULL) return DVD_RESULT_FATAL_ERROR;
    if (offset & VITA_DVD_OVERLAY_BASE) {
        u32 slot = (offset >> VITA_DVD_OVERLAY_SHIFT) & 0x7Fu;
        u32 file_offset = offset & VITA_DVD_OVERLAY_OFFSET_MASK;
        VitaDvdOverlay* overlay;
        u32 ov_len;
        u32 available;
        overlay_lock();
        if (slot >= s_overlay_count) {
            overlay_unlock();
            return DVD_RESULT_FATAL_ERROR;
        }
        overlay = &s_overlays[slot];
        ov_len = overlay->length;
        overlay_unlock();
        if ((u64) file_offset + (u64) length > (u64) VITA_DVD_OVERLAY_OFFSET_MASK + 1u ||
            (u64) file_offset + (u64) length > (u64) ov_len + DVD_MIN_TRANSFER_SIZE - 1u)
            return DVD_RESULT_FATAL_ERROR;
        available = file_offset < ov_len ? ov_len - file_offset : 0;
        if (available > length) available = length;
        if (available != 0) {
            int attempt;
            int max_retries = dvd_recently_resumed(dvd_resume_epoch())
                                  ? DVD_OVERLAY_RESUME_RETRIES : DVD_OVERLAY_IO_RETRIES;
            int ok = 0;
            for (attempt = 0; attempt <= max_retries; ++attempt) {
                const uint32_t epoch = dvd_resume_epoch();
                int64_t got = -1;
                if (attempt > 0) sceKernelDelayThread((SceUInt) (overlay_retry_delay_ms(attempt) * 1000u));
                overlay_lock();
                if (slot >= s_overlay_count || overlay->length == 0u) {
                    overlay_unlock();
                    return DVD_RESULT_FATAL_ERROR;
                }
                if (overlay->fd < 0 || overlay->epoch < epoch || attempt > 0) {
                    mio_fd fresh = mio_open(overlay->host);
                    if (fresh >= 0) {
                        if (overlay->fd >= 0) mio_close(overlay->fd);
                        overlay->fd = fresh;
                        overlay->epoch = epoch;
                    } else if (overlay->epoch < epoch && overlay->fd >= 0) {
                        /* Stale post-resume handle while SD2Vita is remounting: drop it and retry after backoff. */
                        mio_close(overlay->fd);
                        overlay->fd = -1;
                    }
                }
                if (overlay->fd >= 0) {
                    u32 file_done = 0;
                    int io_err = 0;
                    while (file_done < available) {
                        const int64_t step = mio_pread(overlay->fd, (u8*) output + file_done,
                                                       available - file_done,
                                                       (uint64_t) file_offset + file_done);
                        if (step < 0) { io_err = 1; got = step; break; }
                        if (step == 0) break;
                        file_done += (u32) step;
                    }
                    if (!io_err) got = (int64_t) file_done;
                    if (got == (int64_t) available) {
                        ok = 1;
                    } else {
                        mio_close(overlay->fd);
                        overlay->fd = -1;
                    }
                }
                overlay_unlock();
                if (ok) break;
                if (dvd_resume_epoch() != epoch || dvd_recently_resumed(epoch)) {
                    max_retries = DVD_OVERLAY_RESUME_RETRIES;
                } else if (got > 0) {
                    /* Positive short read with no resume: genuine EOF / damaged overlay file. */
                    break;
                }
                melee_vita_log_warn("[DVD] overlay pread failed slot=%u off=%u len=%u rc=%d attempt=%d/%d; reopening",
                                    (unsigned) slot, (unsigned) file_offset, (unsigned) available,
                                    (int) got, attempt + 1, max_retries + 1);
            }
            if (!ok) return DVD_RESULT_FATAL_ERROR;
        }
        memset((u8*) output + available, 0, length - available);
        return (s32) length;
    }
    return melee_disc_read(output, length, offset) < 0 ? DVD_RESULT_FATAL_ERROR : (s32) length;
}

static void note_fatal_read_error(u32 offset, u32 length)
{
    if (__atomic_exchange_n(&s_fatal_read_error, 1, __ATOMIC_ACQ_REL) == 0) {
        melee_vita_log_err("[DVD] fatal read failure off=0x%08X len=%u (setting drive status FATAL_ERROR)",
                           (unsigned) offset, (unsigned) length);
    }
}

/* A read succeeded after an earlier fatal one: the drive status is good again (the game's disc-error screen, lb_800192A8, leaves). */
static void note_good_read(void)
{
    if (__atomic_load_n(&s_fatal_read_error, __ATOMIC_ACQUIRE) && __atomic_exchange_n(&s_fatal_read_error, 0, __ATOMIC_ACQ_REL)) {
        melee_vita_log_warn("[DVD] a read succeeded again: drive status back to normal");
    }
}

#define DVD_QUICK_ANSWERS 5        /* answers in a row that came with nobody there (no screen, or the screen's timeout) before the read is given up */
#define DVD_QUICK_ANSWER_US 400000u /* the screen takes no button before 0.5 s: a faster answer is not a person */

/* The disc layer already retried (disc.c: 4 times, 24 after a resume) and still failed.  Instead of the GameCube's "turn the power OFF" screen
 * (which can never clear), the Vita error screen says what to check and offers Try again / Exit; a read that then works carries on as if
 * nothing happened.  A player is asked for as long as they choose Try again: an error handed to the game latches its disc queue for good (devcom.c
 * HSD_DevCom_804D7804: no load callback runs again, "Loading" for ever).  Only with nobody there (no screen, or DVD_QUICK_ANSWERS timeouts in a row:
 * 20 s in an unattended test run, 50 min on a player's console, which may then sleep) does the read fail and the drive status go FATAL.
 * Runs on the thread that read (reader or game thread). */
static s32 read_with_user_retry(void* output, u32 length, u32 offset, s32 first)
{
    char detail[120];
    int attempt, quick = 0;
    s32 r = first;
    for (attempt = 0; r < 0 && quick < DVD_QUICK_ANSWERS; ++attempt) {
        u64 asked;
        int answer;
        snprintf(detail, sizeof(detail), "%s read failed at 0x%08X (%u bytes)", (offset & VITA_DVD_OVERLAY_BASE) ? "overlay file" : melee_disc_mode_name(),
                 (unsigned) offset, (unsigned) length);
        melee_vita_log_err("[DVD] %s; asking the player (try %d)", detail, attempt + 1);
        asked = mio_now_us();
        answer = melee_bootui_error(BUI_ERR_DISC_READ, detail, 1);
        if (!answer) {
            melee_vita_log_err("[DVD] the player chose Exit after a disc read error");
            melee_vita_log_stop();
            sceKernelExitProcess(0);
            return DVD_RESULT_FATAL_ERROR;
        }
        if (answer == BOOTUI_CONTINUE_TIMED_OUT || mio_now_us() - asked < DVD_QUICK_ANSWER_US) ++quick;
        else quick = 0;   /* a person pressed Try again */
        r = read_at_raw(output, length, offset);
    }
    if (r < 0) note_fatal_read_error(offset, length);
    else note_good_read();
    return r;
}

/* The GPU-side caches (vgx, write-tracked mode) learn that this memory changed. */
static s32 read_at(void* output, u32 length, u32 offset)
{
    s32 r = read_at_raw(output, length, offset);
    if (r < 0) r = read_with_user_retry(output, length, offset, r);
    else if (__atomic_load_n(&s_fatal_read_error, __ATOMIC_RELAXED)) note_good_read();
    if (r > 0) melee_hd_renderer_notify_write(output, (size_t) r);
    return r;
}

static s32 read_at_async(void* output, u32 length, u32 offset) { return read_at(output, length, offset); }

static void lock_queues(void)
{
    if (s_queue_mutex >= 0) sceKernelLockLwMutex(&s_queue_lw, 1, NULL);
}

static void unlock_queues(void)
{
    if (s_queue_mutex >= 0) sceKernelUnlockLwMutex(&s_queue_lw, 1);
}

static void queue_completion_locked(const VitaDvdRequest* request, s32 result)
{
    u32 slot;
    if (s_completion_count == DVD_COMPLETION_CAPACITY)
        OSPanic(__FILE__, __LINE__, "DVD completion queue overflow");
    slot = (s_completion_head + s_completion_count++) % DVD_COMPLETION_CAPACITY;
    s_completions[slot].block = request->block;
    s_completions[slot].file = request->file;
    s_completions[slot].block_callback = request->block_callback;
    s_completions[slot].file_callback = request->file_callback;
    s_completions[slot].result = result;
    s_completions[slot].transferred = result >= 0 ? (u32) result : 0;
}

static int dvd_reader_thread(SceSize args, void* argp)
{
    (void) args;
    (void) argp;
    melee_cores_place_self(MELEE_ROLE_DVD);
    for (;;) {
        VitaDvdRequest request;
        s32 result;
#ifndef MELEE_VITA_RELEASE
        u64 started;
#endif
        sceKernelWaitSema(s_request_sema, 1, NULL);
        lock_queues();
        if (s_request_count == 0) {
            BOOL stopping = s_async_stopping;
            unlock_queues();
            if (stopping) break;
            continue;
        }
        request = s_requests[s_request_head];
        s_request_head = (s_request_head + 1u) % DVD_REQUEST_CAPACITY;
        --s_request_count;
        s_inflight_output = request.output;
        s_inflight_length = request.length;
        unlock_queues();
#ifndef MELEE_VITA_RELEASE
        started = sceKernelGetProcessTimeWide();
#endif
        if (melee_disc_fg_begin) melee_disc_fg_begin();
        result = read_at_async(request.output, request.length, request.offset);
        if (melee_disc_fg_end) melee_disc_fg_end();
        if (result < 0) {
            melee_vita_log_err(
                "[DVD] async read failed off=0x%08X len=%u",
                (unsigned) request.offset, (unsigned) request.length);
        }
        lock_queues();
        s_inflight_output = NULL;
        s_inflight_length = 0;
#ifndef MELEE_VITA_RELEASE
        s_async_queue_us += started - request.queued_at;
        s_async_io_us += sceKernelGetProcessTimeWide() - started;
        s_async_bytes += request.length;
        ++s_async_reads;
#endif
        queue_completion_locked(&request, result);
        unlock_queues();
    }
    return 0;
}

static BOOL queue_request(const VitaDvdRequest* request)
{
    u32 pos;
    if (!s_async_ready || s_async_stopping) return FALSE;
    lock_queues();
    if (s_outstanding_count == DVD_REQUEST_CAPACITY) {
        unlock_queues();
        melee_vita_log_info("[DVD] async request queue full");
        return FALSE;
    }
    /* Insert ordered by ascending priority (smaller numeric value = higher urgency,
     * FIFO within equal priority) so pri=0 HPS BGM reads preempt queued pri>=1 reads. */
    pos = s_request_count;
    while (pos > 0u) {
        const u32 prev_slot = (s_request_head + pos - 1u) % DVD_REQUEST_CAPACITY;
        if (s_requests[prev_slot].priority <= request->priority) break;
        s_requests[(s_request_head + pos) % DVD_REQUEST_CAPACITY] = s_requests[prev_slot];
        --pos;
    }
    s_requests[(s_request_head + pos) % DVD_REQUEST_CAPACITY] = *request;
    ++s_request_count;
    ++s_outstanding_count;
    unlock_queues();
    sceKernelSignalSema(s_request_sema, 1);
    return TRUE;
}

/* H1 (movie skip): drops every queued, not yet started read whose destination overlaps [base, base + size) (each completes with
 * DVD_RESULT_CANCELED, so its callbacks still run and nothing waits for it forever), and answers whether a read into that range is being
 * read right now (it cannot be stopped; the caller waits for its completion).  Returns 1 while one is in flight, else 0.  Any thread. */
int melee_vita_dvd_cancel_into(const void* base, size_t size)
{
    const uintptr_t lo = (uintptr_t) base, hi = lo + size;
    u32 kept = 0, i, cancelled = 0;
    int inflight;
    VitaDvdRequest keep[DVD_REQUEST_CAPACITY];
    if (!s_async_ready || base == NULL || size == 0) return 0;
    lock_queues();
    for (i = 0; i < s_request_count; ++i) {
        const VitaDvdRequest* r = &s_requests[(s_request_head + i) % DVD_REQUEST_CAPACITY];
        const uintptr_t a = (uintptr_t) r->output, b = a + r->length;
        if (a < hi && lo < b) {
            queue_completion_locked(r, DVD_RESULT_CANCELED);   /* (outstanding stays counted until the poll delivers it) */
            ++cancelled;
        } else {
            keep[kept++] = *r;
        }
    }
    if (cancelled != 0) {
        for (i = 0; i < kept; ++i) s_requests[i] = keep[i];
        s_request_head = 0;
        s_request_count = kept;   /* (the reader's semaphore keeps the extra counts: it wakes, finds nothing and waits again) */
    }
    {
        const uintptr_t a = (uintptr_t) s_inflight_output, b = a + s_inflight_length;
        inflight = s_inflight_output != NULL && a < hi && lo < b;
    }
    unlock_queues();
    if (cancelled != 0) melee_vita_log_warn("[DVD] %u queued read(s) into %p (+%u) cancelled", (unsigned) cancelled, base, (unsigned) size);
    return inflight;
}

void melee_vita_dvd_shutdown(void)
{
    if (!s_initialized) return;
    if (s_async_ready) {
        lock_queues();
        s_async_stopping = TRUE;
        unlock_queues();
        for (;;) {
            u32 outstanding;
            melee_vita_dvd_poll();
            lock_queues();
            outstanding = s_outstanding_count;
            unlock_queues();
            if (outstanding == 0) break;
            sceKernelDelayThread(1000);
        }
        sceKernelSignalSema(s_request_sema, 1);
        sceKernelWaitThreadEnd(s_dvd_thread, NULL, NULL);
    }
    overlay_lock();
    if (s_dvd_thread >= 0) sceKernelDeleteThread(s_dvd_thread);
    if (s_queue_mutex >= 0) sceKernelDeleteLwMutex(&s_queue_lw);
    if (s_request_sema >= 0) sceKernelDeleteSema(s_request_sema);
    {
        u32 i;
        for (i = 0; i < s_overlay_count; i++) {
            if (s_overlays[i].fd >= 0) mio_close(s_overlays[i].fd);
            s_overlays[i].fd = -1;
            s_overlays[i].length = 0;
            s_overlays[i].epoch = 0;
        }
        s_overlay_count = 0;
    }
    overlay_unlock();
    melee_disc_unmount();
    s_dvd_thread = s_queue_mutex = s_request_sema = -1;
    s_fst = NULL;
    s_fst_size = s_fst_count = 0;
    s_async_ready = FALSE;
    s_initialized = FALSE;
    __atomic_store_n(&s_fatal_read_error, 0, __ATOMIC_RELEASE);
}

int melee_vita_dvd_pending(void)
{
    return *(volatile u32*) &s_completion_count != 0;
}

void melee_vita_dvd_poll(void)
{
    /* Nothing completed: no lock, no kernel call (this runs from every alarm service and every disc wait).  A completion that lands right after the
     * check is delivered by the next poll, exactly as one that lands right after the locked check would be. */
    if (s_async_ready && !melee_vita_dvd_pending()) return;
    for (;;) {
        VitaDvdCompletion completion;
        if (s_async_ready) lock_queues();
        if (s_completion_count == 0) {
            if (s_async_ready) unlock_queues();
            break;
        }
        completion = s_completions[s_completion_head];
        s_completion_head = (s_completion_head + 1u) % DVD_COMPLETION_CAPACITY;
        --s_completion_count;
        if (s_async_ready) {
            --s_outstanding_count;
            unlock_queues();
        }
        if (completion.block != NULL) {
            completion.block->transferredSize = completion.transferred;
            completion.block->state = completion.result >= 0 ? DVD_STATE_END
                                    : completion.result == DVD_RESULT_CANCELED ? DVD_STATE_CANCELED
                                                                                : DVD_STATE_FATAL_ERROR;
        }
        if (completion.file_callback != NULL)
            completion.file_callback(completion.result, completion.file);
        if (completion.block_callback != NULL)
            completion.block_callback(completion.result, completion.block);
    }
}

void melee_vita_dvd_log_stats(const char* phase)
{
#ifndef MELEE_VITA_RELEASE
    u64 queue_us;
    u64 io_us;
    u64 bytes;
    u32 reads;
    if (!s_async_ready) return;
    lock_queues();
    queue_us = s_async_queue_us;
    io_us = s_async_io_us;
    bytes = s_async_bytes;
    reads = s_async_reads;
    s_async_queue_us = 0;
    s_async_io_us = 0;
    s_async_bytes = 0;
    s_async_reads = 0;
    unlock_queues();
    melee_vita_log_info(
        "[DVDPERF] %s reads=%u bytes=%llu queue=%lluus io=%lluus",
        phase, reads, (unsigned long long) bytes,
        (unsigned long long) queue_us, (unsigned long long) io_us);
#else
    (void) phase;
#endif
}

/* The decomp keeps the two HSD font atlases (debug font and the sislib glyphs
 * used for menu description text) out of the repo; the PC port lifts them
 * from main.dol at boot (src/pc/discfont.c).  Do the same from the ISO. */
/* Raw byte views of the atlases; the real headers clash with dolphin/types. */
extern u8 HSD_DebugFontAtlas[];  /* 128 x DebugFontGlyph (56 bytes) */
extern u8 HSD_SisLib_FontAtlas[]; /* 287 x TextGlyphTexture (512 bytes) */
#define MELEE_VITA_DEBUG_FONT_BYTES (56 * 128)
#define MELEE_VITA_SIS_GLYPH_BYTES 512
#define MELEE_VITA_SIS_GLYPH_COUNT 287

static long vita_find_bytes(const u8* hay, long hay_len, const u8* needle,
                            long needle_len)
{
    long i;
    for (i = 0; i + needle_len <= hay_len; i++) {
        if (hay[i] == needle[0] &&
            memcmp(hay + i, needle, (size_t) needle_len) == 0)
            return i;
    }
    return -1;
}

static void scan_disc_fonts(const u8* buf, long len, int* debug_found,
                            int* sis_found)
{
    static const u32 marks[4] = { 0x10808000u, 0x46808000u, 0x7C808000u,
                                  0xB3808000u };
    static const u8 kern_sig[] = { 0x09, 0x08, 0x09, 0x0C,
                                   0x09, 0x08, 0x08, 0x08 };
    static const u8 keys_sig[] = {
        0, 0, 0, 0x26, 0, 0, 0, 0xFF, 0, 0, 0, 0xE8, 0, 0, 0, 0xEF,
        0, 0, 0, 0x42, 0, 0, 0, 0xD6, 0, 0, 0, 0x01, 0, 0, 0, 0x54,
        0, 0, 0, 0x14, 0, 0, 0, 0xA3, 0, 0, 0, 0x80, 0, 0, 0, 0xFD,
        0, 0, 0, 0x6E,
    };

    if (!*debug_found) {
        long i;
        for (i = 0; i + 0x20 + MELEE_VITA_DEBUG_FONT_BYTES <= len; i += 4) {
            if (read_be32(buf + i) == marks[0] &&
                read_be32(buf + i + 8) == marks[1] &&
                read_be32(buf + i + 16) == marks[2] &&
                read_be32(buf + i + 24) == marks[3])
            {
                memcpy(HSD_DebugFontAtlas, buf + i + 0x20,
                       (size_t) MELEE_VITA_DEBUG_FONT_BYTES);
                *debug_found = 1;
                break;
            }
        }
    }

    if (!*sis_found && len > 0) {
        long kern = vita_find_bytes(buf, len, kern_sig, (long) sizeof kern_sig);
        if (kern >= 0) {
            long start = (kern + 0x240 + 31) & ~31L; /* GALE01 kerning table length */
            long keys = -1;
            if (start < len) {
                long rel = vita_find_bytes(buf + start, len - start, keys_sig,
                                           (long) sizeof keys_sig);
                if (rel >= 0) keys = start + rel;
            }
            if (keys >= 0 && keys >= 0x8C) {
                long end = (keys - 0x8C) & ~31L;
                long glyphs = end > start ? (end - start) / MELEE_VITA_SIS_GLYPH_BYTES : 0;
                if (glyphs > 0 && glyphs <= MELEE_VITA_SIS_GLYPH_COUNT &&
                    start + glyphs * MELEE_VITA_SIS_GLYPH_BYTES <= len)
                {
                    memcpy(HSD_SisLib_FontAtlas, buf + start,
                           (size_t) (glyphs * MELEE_VITA_SIS_GLYPH_BYTES));
                    OSReport("[FONT] loaded %ld sislib glyphs\n", glyphs);
                    *sis_found = 1;
                }
            }
        }
    }
}

static void melee_vita_load_disc_fonts(void)
{
    u8 disc_hdr[0x440];
    u8 dol_hdr[0x100];
    int debug_found = 0, sis_found = 0;

    /* Fast path: parse the 256-byte GameCube DOL header and read ONLY the DOL
     * data/rodata sections (indices 0..10), skipping ~3.3 MiB of PPC .text. */
    if (melee_disc_header(disc_hdr) == 0) {
        const u32 dol_off = read_be32(disc_hdr + 0x420);
        const u32 fst_off = read_be32(disc_hdr + 0x424);
        const u32 dol_limit = (fst_off > dol_off && fst_off - dol_off <= (8u << 20))
                                  ? (fst_off - dol_off) : 0u;
        if (dol_limit >= sizeof(dol_hdr) &&
            melee_disc_read(dol_hdr, sizeof(dol_hdr), dol_off) == (int32_t) sizeof(dol_hdr))
        {
            u32 min_data_off = dol_limit;
            u32 max_data_end = 0u;
            int data_sec_count = 0;
            int s;
            for (s = 0; s < 11 && !(debug_found && sis_found); ++s) {
                const u32 sec_off = read_be32(dol_hdr + 0x1C + s * 4);
                const u32 sec_size = read_be32(dol_hdr + 0xAC + s * 4);
                u8* sec;
                if (sec_off < sizeof(dol_hdr) || sec_size == 0u ||
                    (u64) sec_off + (u64) sec_size > (u64) dol_limit)
                {
                    continue;
                }
                if (sec_off < min_data_off) min_data_off = sec_off;
                if (sec_off + sec_size > max_data_end) max_data_end = sec_off + sec_size;
                ++data_sec_count;
                if (sec_size < (u32) MELEE_VITA_DEBUG_FONT_BYTES) continue;
                sec = (u8*) malloc(sec_size);
                if (!sec) continue;
                if (melee_disc_read(sec, sec_size, dol_off + sec_off) == (int32_t) sec_size) {
                    scan_disc_fonts(sec, (long) sec_size, &debug_found, &sis_found);
                }
                free(sec);
            }
            /* If a signature pair (e.g. kern_sig and keys_sig) straddled adjacent .rodata/.data
             * sections, scan the contiguous data-only span before reading the full DOL (.text). */
            if ((!debug_found || !sis_found) && data_sec_count > 1 &&
                max_data_end > min_data_off && (max_data_end - min_data_off) < dol_limit)
            {
                const u32 span = max_data_end - min_data_off;
                u8* data_buf = (u8*) malloc(span);
                if (data_buf != NULL) {
                    if (melee_disc_read(data_buf, span, dol_off + min_data_off) == (int32_t) span) {
                        scan_disc_fonts(data_buf, (long) span, &debug_found, &sis_found);
                    }
                    free(data_buf);
                }
            }
        }
    }

    /* Fallback for custom/rearranged DOLs where fonts sit in an unexpected section. */
    if (!debug_found || !sis_found) {
        u32 dol_size = 0;
        u8* dol = melee_disc_read_dol(&dol_size);
        if (dol == NULL) {
            OSReport("[FONT] cannot read main.dol\n");
            return;
        }
        scan_disc_fonts(dol, (long) dol_size, &debug_found, &sis_found);
        free(dol);
    }

    if (!debug_found) OSReport("[FONT] debug font not found\n");
    if (!sis_found) OSReport("[FONT] sislib font boundaries not found\n");
}

void DVDInit(void)
{
    u8 header[0x440];
    if (s_initialized) return;
    melee_options_load();
    if (melee_disc_mount(NULL) == MELEE_DISC_NONE || melee_disc_header(header) != 0) goto failure;
    memcpy(&s_disk_id, header, sizeof(s_disk_id));
    s_fst = melee_disc_fst(&s_fst_size);
    s_fst_count = read_be32(s_fst + 8);
    s_current_dir = 0;
    __atomic_store_n(&s_fatal_read_error, 0, __ATOMIC_RELEASE);
    s_initialized = TRUE;
    melee_disc_cache_init(0);
    if (melee_disc_cache_set_dvd_live) melee_disc_cache_set_dvd_live(1);
    melee_vita_load_disc_fonts();
    s_async_stopping = FALSE;
    s_request_sema = sceKernelCreateSema(
        "melee_dvd_work", 0, 0, DVD_REQUEST_CAPACITY, NULL);
    s_queue_mutex = sceKernelCreateLwMutex(&s_queue_lw, "melee_dvd_queue", MELEE_DVD_LWMUTEX_ATTR, 0, NULL) >= 0 ? 0 : -1;
    s_dvd_thread = sceKernelCreateThread(
        "melee_dvd", dvd_reader_thread, melee_cores_priority(MELEE_ROLE_DVD),
        DVD_THREAD_STACK, 0, melee_cores_mask(MELEE_ROLE_DVD), NULL);
    if (s_request_sema >= 0 && s_queue_mutex >= 0 &&
        s_dvd_thread >= 0 && sceKernelStartThread(s_dvd_thread, 0, NULL) >= 0)
    {
        s_async_ready = TRUE;
        melee_vita_log_info("[DVD] asynchronous reader started");
    } else {
        melee_vita_log_info(
            "[DVD] asynchronous reader unavailable; work=%d mutex=%d thread=%d",
            s_request_sema, s_queue_mutex, s_dvd_thread);
        if (s_dvd_thread >= 0) sceKernelDeleteThread(s_dvd_thread);
        if (s_queue_mutex >= 0) sceKernelDeleteLwMutex(&s_queue_lw);
        if (s_request_sema >= 0) sceKernelDeleteSema(s_request_sema);
        s_dvd_thread = s_queue_mutex = s_request_sema = -1;
    }
    OSReport("Melee HD DVD: mounted the %s game layout (%u FST entries)\n", melee_disc_mode_name(), s_fst_count);
    melee_disc_cache_preload_menus();
    return;

failure:
    OSReport("Melee HD DVD: no game found (looked for %s and %s)\n", MELEE_HD_GAME_DIR "/sys/boot.bin", MELEE_HD_DISC_ISO);
    melee_disc_unmount();
    s_fst = NULL;
    s_fst_size = s_fst_count = 0;
}

/* An overlay file for `path`, opened on first use.  Returns the FST-like entry number (fst_count + slot) or -1. */
static s32 find_overlay(const char* path)
{
    char host[200];
    char key[96];
    u32 i;
    int64_t size;
    size_t n;
    uint32_t open_epoch;
    mio_fd fd;
    s32 slot_ret;
    if (melee_disc_overlay_path(path, host, sizeof(host)) == NULL) return -1;
    while (*path == '/') ++path;
    n = strlen(path);
    if (n >= sizeof(key)) return -1;
    for (i = 0; i < n; i++) key[i] = (char) tolower((unsigned char) path[i]);
    key[n] = '\0';

    overlay_lock();
    for (i = 0; i < s_overlay_count; i++) {
        if (strcmp(s_overlays[i].path, key) == 0) {
            slot_ret = s_overlays[i].length != 0u ? (s32) (s_fst_count + i) : -1;
            overlay_unlock();
            return slot_ret;
        }
    }
    if (s_overlay_count >= VITA_DVD_OVERLAY_COUNT) {
        overlay_unlock();
        return -1;
    }
    overlay_unlock();

    size = mio_size(host);
    if (size <= 0 || (u64) size > (u64) VITA_DVD_OVERLAY_MAX_LEN) {
        melee_vita_log_warn("[DVD] overlay %s refused (size %d KiB, limit %u bytes)",
                            host, (int) (size >> 10), (unsigned) VITA_DVD_OVERLAY_MAX_LEN);
        return -1;
    }
    open_epoch = dvd_resume_epoch();
    fd = mio_open(host);
    if (fd < 0) return -1;

    overlay_lock();
    for (i = 0; i < s_overlay_count; i++) {
        if (strcmp(s_overlays[i].path, key) == 0) {
            slot_ret = s_overlays[i].length != 0u ? (s32) (s_fst_count + i) : -1;
            overlay_unlock();
            mio_close(fd);
            return slot_ret;
        }
    }
    if (s_overlay_count >= VITA_DVD_OVERLAY_COUNT) {
        overlay_unlock();
        mio_close(fd);
        return -1;
    }
    {
        const u32 slot = s_overlay_count;
        s_overlays[slot].fd = fd;
        snprintf(s_overlays[slot].path, sizeof(s_overlays[0].path), "%s", key);
        snprintf(s_overlays[slot].host, sizeof(s_overlays[0].host), "%s", host);
        s_overlays[slot].length = (u32) size;
        s_overlays[slot].epoch = open_epoch;
        s_overlay_count = slot + 1u;
        slot_ret = (s32) (s_fst_count + slot);
    }
    overlay_unlock();
    melee_vita_log_info("[DVD] overlay: %s replaces the disc's %s", host, key);
    return slot_ret;
}

s32 DVDConvertPathToEntrynum(const char* path)
{
    s32 current;
    const char* cursor;
    if (!s_initialized || path == NULL) return -1;
    {
        s32 overlay = find_overlay(path);
        if (overlay >= 0) return overlay;
    }
    current = path[0] == '/' ? 0 : s_current_dir;
    cursor = path + (path[0] == '/');
    while (*cursor != '\0') {
        const char* end;
        size_t length;
        while (*cursor == '/') ++cursor;
        if (*cursor == '\0') break;
        end = cursor;
        while (*end != '\0' && *end != '/') ++end;
        length = (size_t) (end - cursor);
        if (length == 1 && cursor[0] == '.') {
            /* Keep current directory. */
        } else if (length == 2 && cursor[0] == '.' && cursor[1] == '.') {
            if (!entry_is_dir((u32) current)) return -1;
            if (current != 0) {
                u32 parent = entry_word1((u32) current);
                if (parent >= s_fst_count || !entry_is_dir(parent)) return -1;
                current = (s32) parent;
            }
        } else {
            if (!entry_is_dir((u32) current)) return -1;
            current = find_child(current, cursor, length);
            if (current < 0) return -1;
        }
        cursor = end;
    }
    return current;
}

BOOL DVDFastOpen(s32 entry, DVDFileInfo* info)
{
    if (!s_initialized || info == NULL || entry < 0) return FALSE;
    if ((u32) entry >= s_fst_count) {
        u32 slot = (u32) entry - s_fst_count;
        u32 ov_len = 0u;
        overlay_lock();
        if (slot < s_overlay_count) ov_len = s_overlays[slot].length;
        overlay_unlock();
        if (ov_len == 0u) return FALSE;
        memset(info, 0, sizeof(*info));
        info->startAddr = VITA_DVD_OVERLAY_BASE |
                          (slot << VITA_DVD_OVERLAY_SHIFT);
        info->length = ov_len;
        info->cb.state = DVD_STATE_END;
        return TRUE;
    }
    if (entry_is_dir((u32) entry)) return FALSE;
    {
        const u32 start = entry_word1((u32) entry);
        const u32 len = entry_word2((u32) entry);
        if ((u64) start + (u64) len > UINT64_C(0x7FFFFFFF)) return FALSE;
        memset(info, 0, sizeof(*info));
        info->startAddr = start;
        info->length = len;
        info->cb.state = DVD_STATE_END;
    }
    return TRUE;
}

BOOL DVDOpen(const char* path, DVDFileInfo* info)
{
    return DVDFastOpen(DVDConvertPathToEntrynum(path), info);
}

BOOL DVDClose(DVDFileInfo* info)
{
    if (info == NULL) return FALSE;
    info->cb.state = DVD_STATE_END;
    return TRUE;
}

static BOOL dvd_read_range_valid(const DVDFileInfo* info, s32 length, s32 offset)
{
    if (info == NULL || length < 0 || offset < 0) return FALSE;
    if ((uint64_t) (u32) offset + (uint64_t) (u32) length >
        (uint64_t) info->length + DVD_MIN_TRANSFER_SIZE - 1u)
        return FALSE;
    if (info->startAddr & VITA_DVD_OVERLAY_BASE) {
        if ((u32) offset > VITA_DVD_OVERLAY_OFFSET_MASK ||
            (uint64_t) (u32) offset + (uint64_t) (u32) length >
                (uint64_t) VITA_DVD_OVERLAY_OFFSET_MASK + 1u)
            return FALSE;
    } else {
        if ((uint64_t) info->startAddr + (uint64_t) (u32) offset +
                (uint64_t) (u32) length > UINT64_C(0x7FFFFFFF))
            return FALSE;
    }
    return TRUE;
}

s32 DVDReadPrio(DVDFileInfo* info, void* output, s32 length, s32 offset,
                s32 priority)
{
    s32 result;
    (void) priority;
    if (!dvd_read_range_valid(info, length, offset))
        return DVD_RESULT_FATAL_ERROR;
    info->cb.state = DVD_STATE_BUSY;
    result = read_at(output, (u32) length, info->startAddr + (u32) offset);
    if (result < 0) note_fatal_read_error(info->startAddr + (u32) offset, (u32) length);
    info->cb.transferredSize = result >= 0 ? (u32) result : 0;
    info->cb.state = result >= 0 ? DVD_STATE_END : DVD_STATE_FATAL_ERROR;
    return result;
}

BOOL DVDReadAsyncPrio(DVDFileInfo* info, void* output, s32 length, s32 offset,
                      DVDCallback callback, s32 priority)
{
    VitaDvdRequest request;
    s32 result;
    if (!dvd_read_range_valid(info, length, offset)) {
        melee_vita_log_warn("[DVD] async read rejected start=0x%08x file_len=%u off=%d len=%d",
                            info != NULL ? (unsigned) info->startAddr : 0u,
                            info != NULL ? (unsigned) info->length : 0u,
                            (int) offset, (int) length);
        return FALSE;
    }
    /* Exiting: a read a completion callback asks for during the drain is accepted and never completes.  Refusing it made DevCom report a
     * cancelled load to callbacks that assert on one (lbfile, lbdvd): a panic on the way out. */
    if (s_async_stopping) return TRUE;
    info->callback = callback;
    info->cb.state = DVD_STATE_BUSY;
    request.block = &info->cb;
    request.file = info;
    request.block_callback = NULL;
    request.file_callback = callback;
    request.output = output;
    request.length = (u32) length;
    request.offset = info->startAddr + (u32) offset;
    request.priority = priority;
    request.queued_at = sceKernelGetProcessTimeWide();
    if (queue_request(&request)) return TRUE;
    if (!s_async_ready) {
        result = read_at(output, (u32) length, request.offset);
        if (result < 0) note_fatal_read_error(request.offset, request.length);
        queue_completion_locked(&request, result);
        return TRUE;
    }
    info->cb.state = DVD_STATE_FATAL_ERROR;
    return FALSE;
}

int DVDReadAbsAsyncPrio(DVDCommandBlock* block, void* output, s32 length,
                        s32 offset, DVDCBCallback callback, s32 priority)
{
    VitaDvdRequest request;
    s32 result;
    if (block == NULL || length < 0 || offset < 0) return FALSE;
    if (s_async_stopping) return TRUE;   /* see DVDReadAsyncPrio */
    block->command = DVD_COMMAND_READ;
    block->state = DVD_STATE_BUSY;
    block->addr = output;
    block->length = (u32) length;
    block->offset = (u32) offset;
    block->callback = callback;
    request.block = block;
    request.file = NULL;
    request.block_callback = callback;
    request.file_callback = NULL;
    request.output = output;
    request.length = (u32) length;
    request.offset = (u32) offset;
    request.priority = priority;
    request.queued_at = sceKernelGetProcessTimeWide();
    if (queue_request(&request)) return TRUE;
    if (!s_async_ready) {
        result = read_at(output, (u32) length, request.offset);
        if (result < 0) note_fatal_read_error(request.offset, request.length);
        queue_completion_locked(&request, result);
        return TRUE;
    }
    block->state = DVD_STATE_FATAL_ERROR;
    return FALSE;
}

s32 DVDGetFileInfoStatus(const DVDFileInfo* info)
{
    return info == NULL ? DVD_STATE_END : info->cb.state;
}

s32 DVDGetCommandBlockStatus(const DVDCommandBlock* block)
{
    return block == NULL ? DVD_STATE_END : block->state;
}

s32 DVDGetTransferredSize(DVDFileInfo* info)
{
    return info == NULL ? 0 : (s32) info->cb.transferredSize;
}

s32 DVDGetDriveStatus(void)
{
    if (!s_initialized) return DVD_STATE_NO_DISK;
    if (__atomic_load_n(&s_fatal_read_error, __ATOMIC_ACQUIRE))
        return DVD_STATE_FATAL_ERROR;
    return DVD_STATE_END;
}

BOOL DVDCheckDisk(void) { return s_initialized; }
DVDDiskID* DVDGetCurrentDiskID(void) { return &s_disk_id; }
void* DVDGetFSTLocation(void) { return (void*) s_fst; }

BOOL DVDChangeDir(const char* path)
{
    s32 entry = DVDConvertPathToEntrynum(path);
    if (entry < 0 || !entry_is_dir((u32) entry)) return FALSE;
    s_current_dir = entry;
    return TRUE;
}

BOOL DVDSetAutoInvalidation(BOOL enabled)
{
    BOOL previous = s_auto_invalidation;
    s_auto_invalidation = enabled;
    return previous;
}

int DVDSetAutoFatalMessaging(BOOL enabled)
{
    BOOL previous = s_auto_fatal;
    s_auto_fatal = enabled;
    return previous;
}

void DVDPause(void) {}
void DVDResume(void) {}
void DVDReset(void) {}
int DVDResetRequired(void) { return FALSE; }

int DVDCompareDiskID(const DVDDiskID* a, const DVDDiskID* b)
{
    if (a == NULL || b == NULL) return FALSE;
    return memcmp(a, b, sizeof(*a)) == 0;
}

DVDDiskID* DVDGenerateDiskID(DVDDiskID* id, const char* game,
                             const char* company, u8 disc, u8 version)
{
    if (id == NULL) return NULL;
    memset(id, 0, sizeof(*id));
    if (game != NULL) memcpy(id->gameName, game, 4);
    if (company != NULL) memcpy(id->company, company, 2);
    id->diskNumber = disc;
    id->gameVersion = version;
    return id;
}
