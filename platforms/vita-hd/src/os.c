/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Vita implementation of the Dolphin OS foundation used during game boot. */
#include "bootui_vita.h"
#include "vita_platform.h"
#include "launch_guard.h"
#include "opening_audio.h"
#include "vita_renderer_link.h"
#include "vita_cores.h"
#include "vita_options.h"
#include "vita_pace.h"
#include "vita_alarm_gate.h"
#include "vita_log.h"
#ifdef TARGET_PS5
#include "ps5_memory.h"
#endif

#include <dolphin/os.h>
#include <dolphin/os/OSAlarm.h>
#include <dolphin/os/OSError.h>

#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>

#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define MELEE_GCN_UNIX_EPOCH 946684800LL
#define MELEE_ARENA_OFFSET 0x3100u

uintptr_t OSBaseAddress;

static void* s_mem1;
static u8* s_arena_lo;
static u8* s_arena_hi;
static OSAlarm* s_alarms;
static OSTime s_time_origin;
static int s_interrupt_depth;
/* The thread register (TPIDRURO) is unique per thread and costs one instruction; sceKernelGetThreadId() is a system call, and the interrupt
 * functions run thousands of times per frame. */
static inline uintptr_t os_thread_token(void)
{
    uintptr_t token;
    __asm__ volatile("mrc p15, 0, %0, c13, c0, 3" : "=r"(token));
    return token;
}
static volatile uintptr_t s_game_tls;       /* os_thread_token() of the game thread, 0 until platform init */
static volatile uintptr_t s_audio_tls;      /* os_thread_token() of the audio thread, set while it is inside "interrupt context" */
static volatile SceUID s_game_thread = -1; /* the thread that owns "interrupts": the one that ran melee_vita_platform_init */
static BOOL s_progressive;
static BOOL s_eurgb60;
static u32 s_sound_mode = OS_SOUND_MODE_STEREO;

static OSTime usec_to_ticks(uint64_t usec)
{
    _Static_assert(OS_TIMER_CLOCK == 40500000, "usec_to_ticks assumes 40.5 MHz OS_TIMER_CLOCK");
    return (OSTime) ((usec * 81ull) >> 1);
}

static uintptr_t align_up(uintptr_t value, u32 alignment)
{
    return alignment > 1 ? (value + alignment - 1u) & ~(uintptr_t) (alignment - 1u)
                         : value;
}

static uintptr_t align_down(uintptr_t value, u32 alignment)
{
    return alignment > 1 ? value & ~(uintptr_t) (alignment - 1u) : value;
}

#ifdef MELEE_VITA_HANG_WATCHDOG
#include <psp2/kernel/threadmgr.h>
extern u32 g_melee_vita_vi_calls;

/* Debug aid: if the game stops presenting frames for a long time, fault on
 * purpose so the Vita writes a core dump holding the main thread's stack. */
static int hang_watchdog_thread(SceSize args, void* argp)
{
    u32 last = 0;
    int stalled_seconds = 0;
    (void) args;
    (void) argp;
    for (;;) {
        sceKernelDelayThread(1000 * 1000);
        if (g_melee_vita_vi_calls != last) {
            last = g_melee_vita_vi_calls;
            stalled_seconds = 0;
            continue;
        }
        if (last == 0) continue;
        if (++stalled_seconds == MELEE_VITA_HANG_WATCHDOG) {
            melee_vita_log_err("FATAL [WATCHDOG] no frame for %d s (vi_calls=%u); forcing core dump",
                               stalled_seconds, (unsigned) last);
            sceKernelDelayThread(500 * 1000);
            {
                static volatile uintptr_t bad_address = 0x10u;
                *(u32*) bad_address = 0xDEADu;
            }
        }
    }
    return 0;
}
#endif

void melee_hd_skin_init(void); /* skin_worker_vita.c */

int melee_vita_platform_init(void)
{
#ifdef MELEE_VITA_HANG_WATCHDOG
    SceUID watchdog = sceKernelCreateThread("melee_watchdog", hang_watchdog_thread,
                                            0x40, 0x10000, 0, 0, NULL);
    if (watchdog >= 0) sceKernelStartThread(watchdog, 0, NULL);
#endif
    melee_options_load();
    melee_cores_init();
    melee_hd_skin_init();
    melee_pace_init_runtime();
    melee_vita_widescreen_apply_options();
    s_game_thread = sceKernelGetThreadId();
    s_game_tls = os_thread_token();
    return melee_hd_renderer_init();
}

/* Called between gobj renders.  Rendering a busy frame takes 50+ ms on
 * Vita, and without polls in between, DVD and ARAM completions (and audio
 * mixing) waited for the next frame.  A music stream's refill chain needs
 * several of them, so an item theme's short first block (Starman, Hammer)
 * looped until its successor arrived, which was heard as the opening
 * stuttering.  Poll at most every few ms, as interrupts would have. */
void melee_vita_render_poll(void)
{
    static uint32_t last_us;
    const uint32_t now_us = sceKernelGetProcessTimeLow();
    if ((uint32_t) (now_us - last_us) < 4000u) return;
    last_us = now_us;
    melee_vita_platform_poll();
}

extern void melee_vita_power_poll(void) __attribute__((weak));

void melee_vita_platform_poll(void)
{
    /* DVD callbacks may enqueue ARQ copies, so preserve this order. */
    {
        const BOOL enabled = OSDisableInterrupts();
        melee_vita_dvd_poll();
        melee_vita_audio_poll();
        OSRestoreInterrupts(enabled);
    }
    melee_vita_card_poll();
    melee_vita_opening_audio_poll();
    if (melee_vita_power_poll != NULL) melee_vita_power_poll();
}

extern int melee_vita_card_flush(void) __attribute__((weak));
extern void hdset_flush(void) __attribute__((weak));

void melee_vita_platform_shutdown(void)
{
    if (hdset_flush != NULL) hdset_flush();
    if (melee_vita_card_flush != NULL) (void) melee_vita_card_flush();
    melee_vita_dvd_shutdown();
    melee_vita_opening_audio_shutdown();
    melee_hd_renderer_shutdown();
    melee_vita_audio_shutdown();
#ifdef TARGET_PS5
    melee_ps5_free_low(s_mem1, MELEE_VITA_MEM1_SIZE);
#else
    free(s_mem1);
#endif
    s_mem1 = NULL;
    OSBaseAddress = 0;
}

void OSInit(void)
{
    OSBootInfo* boot;
    if (s_mem1 != NULL) return;

#ifdef TARGET_PS5
    /* Disc data stores 32-bit pointers: MEM1 must sit below 4 GiB. */
    s_mem1 = melee_ps5_alloc_low(MELEE_VITA_MEM1_SIZE);
#else
    s_mem1 = aligned_alloc(32, MELEE_VITA_MEM1_SIZE);
#endif
    if (s_mem1 == NULL) {
        OSPanic(__FILE__, __LINE__, "unable to allocate %u-byte MEM1 arena",
                MELEE_VITA_MEM1_SIZE);
    }
    memset(s_mem1, 0, MELEE_VITA_MEM1_SIZE);
    melee_hd_renderer_register_memory(s_mem1, MELEE_VITA_MEM1_SIZE);   /* GX may point anywhere in MEM1 */
    OSBaseAddress = (uintptr_t) s_mem1;
    s_arena_lo = (u8*) s_mem1 + MELEE_ARENA_OFFSET;
    s_arena_hi = (u8*) s_mem1 + MELEE_VITA_MEM1_SIZE;

    boot = (OSBootInfo*) s_mem1;
    boot->memorySize = MELEE_VITA_MEM1_SIZE;
    boot->arenaLo = s_arena_lo;
    boot->arenaHi = s_arena_hi;
    __OSBusClock = OS_BUS_CLOCK;
    __OSCoreClock = OS_CORE_CLOCK;

    s_time_origin = OSGetSystemTime() -
                    usec_to_ticks(sceKernelGetProcessTimeWide());
}

void* OSGetArenaHi(void) { return s_arena_hi; }
void* OSGetArenaLo(void) { return s_arena_lo; }

void OSSetArenaHi(void* value)
{
    if ((u8*) value < (u8*) s_mem1 ||
        (u8*) value > (u8*) s_mem1 + MELEE_VITA_MEM1_SIZE)
        OSPanic(__FILE__, __LINE__, "arena high pointer outside MEM1");
    s_arena_hi = value;
}

void OSSetArenaLo(void* value)
{
    if ((u8*) value < (u8*) s_mem1 ||
        (u8*) value > (u8*) s_mem1 + MELEE_VITA_MEM1_SIZE)
        OSPanic(__FILE__, __LINE__, "arena low pointer outside MEM1");
    s_arena_lo = value;
}

void* OSAllocFromArenaLo(u32 size, u32 alignment)
{
    u8* result = (u8*) align_up((uintptr_t) s_arena_lo, alignment);
    u8* next = (u8*) align_up((uintptr_t) result + size, alignment);
    if (next > s_arena_hi) return NULL;
    s_arena_lo = next;
    return result;
}

void* OSAllocFromArenaHi(u32 size, u32 alignment)
{
    u8* result = (u8*) align_down((uintptr_t) s_arena_hi - size, alignment);
    if (result < s_arena_lo) return NULL;
    s_arena_hi = result;
    return result;
}

u32 OSGetPhysicalMemSize(void) { return MELEE_VITA_MEM1_SIZE; }
u32 OSGetConsoleSimulatedMemSize(void) { return MELEE_VITA_MEM1_SIZE; }
u32 OSGetConsoleType(void) { return OS_CONSOLE_RETAIL4; }

void* OSPhysicalToCached(u32 address)
{
    return (void*) (OSBaseAddress + address);
}

void* OSPhysicalToUncached(u32 address) { return OSPhysicalToCached(address); }

u32 OSCachedToPhysical(void* address)
{
    return (u32) ((uintptr_t) address - OSBaseAddress);
}

u32 OSUncachedToPhysical(void* address) { return OSCachedToPhysical(address); }
void* OSCachedToUncached(void* address) { return address; }
void* OSUncachedToCached(void* address) { return address; }

OSTime OSGetSystemTime(void)
{
    time_t now = time(NULL);
    return (OSTime) (now - MELEE_GCN_UNIX_EPOCH) * OS_TIMER_CLOCK;
}

OSTime OSGetNativeTime(void)
{
    return usec_to_ticks(sceKernelGetProcessTimeWide());
}

OSTime OSGetTime(void) { return s_time_origin + OSGetNativeTime(); }
OSTick OSGetTick(void) { return (OSTick) OSGetTime(); }

void OSTicksToCalendarTime(OSTime ticks, OSCalendarTime* out)
{
    time_t seconds = (time_t) (ticks / OS_TIMER_CLOCK + MELEE_GCN_UNIX_EPOCH);
    struct tm value;
    localtime_r(&seconds, &value);
    out->sec = value.tm_sec;
    out->min = value.tm_min;
    out->hour = value.tm_hour;
    out->mday = value.tm_mday;
    out->mon = value.tm_mon;
    out->year = value.tm_year + 1900;
    out->wday = value.tm_wday;
    out->yday = value.tm_yday;
    ticks %= OS_TIMER_CLOCK;
    if (ticks < 0) ticks += OS_TIMER_CLOCK;
    out->msec = (int) (ticks * 1000 / OS_TIMER_CLOCK);
    out->usec = (int) (ticks * 1000000 / OS_TIMER_CLOCK) - out->msec * 1000;
}

OSTime OSCalendarTimeToTicks(OSCalendarTime* value)
{
    struct tm input;
    memset(&input, 0, sizeof(input));
    input.tm_sec = value->sec;
    input.tm_min = value->min;
    input.tm_hour = value->hour;
    input.tm_mday = value->mday;
    input.tm_mon = value->mon;
    input.tm_year = value->year - 1900;
    input.tm_isdst = -1;
    return (OSTime) (mktime(&input) - MELEE_GCN_UNIX_EPOCH) * OS_TIMER_CLOCK +
           OSMillisecondsToTicks(value->msec) +
           OSMicrosecondsToTicks(value->usec);
}

/* "Interrupts" and the audio thread.
 *
 * On GameCube the AX (audio DSP) callback runs from an interrupt, so the
 * game already guards everything it shares with the sound engine with
 * OSDisableInterrupts/OSRestoreInterrupts.  The Vita runs that callback and
 * the voice mixer on the audio output thread (core 2) instead of the game
 * thread; "interrupts disabled" on the game thread is therefore a real lock
 * that the audio thread must hold while it renders.  Inside that render the
 * audio thread behaves like interrupt context: interrupts count as already
 * disabled and the calls are no-ops. */
static SceKernelLwMutexWork s_irq_lock;
static volatile int s_irq_lock_ready;
static volatile SceUID s_irq_audio_thread = -1;
static volatile int s_irq_audio_inside;

static int irq_on_audio_thread(void)
{
    return s_irq_audio_inside && os_thread_token() == s_audio_tls;
}

/* Melee HD addition: the interrupt depth is one counter for the whole process, so it may only be driven by one thread.  The game thread
 * (the one that initialised the platform) owns it; any other thread that calls the OS interrupt functions (a decoder, the GX host, a
 * DVD callback run elsewhere) gets a harmless no-op and "interrupts were disabled" so its restore does nothing either. */
static int irq_foreign_thread(void)
{
    return s_game_tls != 0 && os_thread_token() != s_game_tls;
}

/* 1 on the game thread (the renderer asks: the GX interrupt handlers and the stream-ordered notifications are the game thread's). */
int melee_vita_os_on_game_thread(void)
{
    return s_game_tls != 0 && os_thread_token() == s_game_tls;
}

#ifdef SCE_KERNEL_ATTR_THREAD_PRIO
#define MELEE_OS_LWMUTEX_ATTR SCE_KERNEL_ATTR_THREAD_PRIO
#else
#define MELEE_OS_LWMUTEX_ATTR 0
#endif

void melee_vita_irq_init(SceUID audio_thread)
{
    if (!s_irq_lock_ready &&
        sceKernelCreateLwMutex(&s_irq_lock, "melee_irq", MELEE_OS_LWMUTEX_ATTR, 0, NULL) >= 0)
        s_irq_lock_ready = 1;
    s_irq_audio_thread = audio_thread;
}

/* Audio thread: enter "interrupt context" if the game thread is not inside
 * a critical section.  Never blocks, so the audio thread cannot deadlock
 * with a game thread that waits on it. */
int melee_vita_irq_try_enter_audio(void)
{
    if (!s_irq_lock_ready) return 0;
    if (sceKernelTryLockLwMutex(&s_irq_lock, 1) < 0) return 0;
    s_audio_tls = os_thread_token();
    s_irq_audio_inside = 1;
    return 1;
}

void melee_vita_irq_leave_audio(void)
{
    s_irq_audio_inside = 0;
    sceKernelUnlockLwMutex(&s_irq_lock, 1);
}

BOOL OSDisableInterrupts(void)
{
    BOOL enabled;
    if (irq_on_audio_thread() || irq_foreign_thread()) return FALSE;
    enabled = s_interrupt_depth == 0;
    if (enabled && s_irq_lock_ready) sceKernelLockLwMutex(&s_irq_lock, 1, NULL);
    ++s_interrupt_depth;
    return enabled;
}

static void irq_release_all(void)
{
    if (s_interrupt_depth > 0 && s_irq_lock_ready)
        sceKernelUnlockLwMutex(&s_irq_lock, 1);
    s_interrupt_depth = 0;
}

/* OSRestoreInterrupts(TRUE) used to walk the alarm list (and read the display count and the clock) on every call.  Service alarms when a
 * disc completion is waiting, and otherwise on every 16th call; the frame boundary (vi.c) and the disc waits (pc_os_yield) still run them
 * on their own, so an alarm is late by a few microseconds at worst. */
static MeleeAlarmGate s_alarm_gate;
static inline void os_service_alarms(void)
{
    if (s_interrupt_depth != 0) return;
    if (melee_alarm_gate_due(&s_alarm_gate, melee_vita_dvd_pending())) melee_vita_os_run_alarms();
}

BOOL OSEnableInterrupts(void)
{
    BOOL enabled;
    if (irq_on_audio_thread() || irq_foreign_thread()) return FALSE;
    enabled = s_interrupt_depth == 0;
    irq_release_all();
    melee_vita_os_run_alarms();
    return enabled;
}

BOOL OSRestoreInterrupts(BOOL enabled)
{
    BOOL was_enabled;
    if (irq_on_audio_thread() || irq_foreign_thread()) return FALSE;
    was_enabled = s_interrupt_depth == 0;
    if (enabled) {
        irq_release_all();
        os_service_alarms();
    } else if (s_interrupt_depth > 1) {
        --s_interrupt_depth;
    }
    return was_enabled;
}

void OSInitAlarm(void) {}

void OSCreateAlarm(OSAlarm* alarm)
{
    memset(alarm, 0, sizeof(*alarm));
}

static void insert_alarm(OSAlarm* alarm, OSTime fire, OSAlarmHandler handler)
{
    BOOL enabled = OSDisableInterrupts();
    if (alarm->handler != NULL) OSCancelAlarm(alarm);
    alarm->handler = handler;
    alarm->fire = fire;
    alarm->prev = NULL;
    alarm->next = s_alarms;
    if (s_alarms != NULL) s_alarms->prev = alarm;
    s_alarms = alarm;
    OSRestoreInterrupts(enabled);
}

void OSSetAlarm(OSAlarm* alarm, OSTime ticks, OSAlarmHandler handler)
{
    alarm->period = 0;
    insert_alarm(alarm, OSGetTime() + ticks, handler);
}

void OSSetAbsAlarm(OSAlarm* alarm, OSTime time, OSAlarmHandler handler)
{
    alarm->period = 0;
    insert_alarm(alarm, time, handler);
}

void OSSetPeriodicAlarm(OSAlarm* alarm, OSTime start, OSTime period,
                        OSAlarmHandler handler)
{
    alarm->period = period;
    alarm->start = start;
    insert_alarm(alarm, start, handler);
    /* Melee HD: a 1/60 s periodic alarm (the pad sampler, the THP stream clock) is a frame clock: delivered by display refresh count,
     * one tick per refresh (vita_pace_core.h), not by wall time. */
    if (melee_pace_alarm_is_frame_clock(period)) melee_pace_clock_register(alarm);
}

void OSCancelAlarm(OSAlarm* alarm)
{
    BOOL enabled = OSDisableInterrupts();
    if (alarm->handler != NULL) {
        if (alarm->period != 0) melee_pace_clock_release(alarm);
        if (alarm->prev != NULL) alarm->prev->next = alarm->next;
        else if (s_alarms == alarm) s_alarms = alarm->next;
        if (alarm->next != NULL) alarm->next->prev = alarm->prev;
        alarm->handler = NULL;
        alarm->prev = alarm->next = NULL;
    }
    OSRestoreInterrupts(enabled);
}

void OSSetAlarmTag(OSAlarm* alarm, u32 tag) { alarm->tag = tag; }

void OSCancelAlarms(u32 tag)
{
    OSAlarm* alarm = s_alarms;
    while (alarm != NULL) {
        OSAlarm* next = alarm->next;
        if (alarm->tag == tag) OSCancelAlarm(alarm);
        alarm = next;
    }
}

BOOL OSCheckAlarmQueue(void) { return s_alarms != NULL; }

static int s_alarms_delivering;
void melee_vita_os_irq_state(int* depth, int* delivering) { *depth = (int) s_interrupt_depth; *delivering = s_alarms_delivering; }

void melee_vita_os_run_alarms(void)
{
#define delivering s_alarms_delivering
    OSAlarm* alarm;
    OSTime now;
    if (delivering || s_interrupt_depth != 0) return;
    delivering = 1;
    {   /* the finish / token interrupts of a threaded renderer: the handlers run here, on the game thread, "in interrupt context" as the inline renderer's did */
        const BOOL irq_on = OSDisableInterrupts();
        melee_hd_renderer_deliver_irqs();
        OSRestoreInterrupts(irq_on);
    }
    /* A save-card completion (the memory-card scene at the start of a game: CARDMountAsync / CARDCheckAsync) is a callback the game waits for.  It used to be
     * delivered only by the frame boundary (VIWaitForRetrace) or the render poll; a scene that draws nothing never reaches either, so a start with no boot
     * scene hung there for ever (the "Loading..." screen that never ended).  Alarms are serviced from every game-thread wait, so deliver it here too. */
    {
        extern int melee_vita_card_completions_waiting(void);
        if (melee_vita_card_completions_waiting()) melee_vita_card_poll();
    }
    /* Frame clocks first: by refresh count, one sample per refresh (two only in the pacer's emergency rule). */
    for (alarm = s_alarms; alarm != NULL;) {
        OSAlarm* next = alarm->next;
        if (alarm->handler != NULL && alarm->period > 0 && melee_pace_alarm_is_frame_clock(alarm->period)) {
            int due = melee_pace_samples_due(alarm);
            OSAlarmHandler handler = alarm->handler;
            while (due-- > 0 && alarm->handler == handler) handler(alarm, NULL);
        }
        alarm = next;
    }
    now = OSGetTime();
    alarm = s_alarms;
    while (alarm != NULL) {
        OSAlarm* next = alarm->next;
        if (alarm->handler != NULL && alarm->fire <= now &&
            !(alarm->period > 0 && melee_pace_alarm_is_frame_clock(alarm->period))) {
            OSAlarmHandler handler = alarm->handler;
            if (alarm->period > 0) {
                /* Periodic alarms that are NOT a frame clock (none in Melee today) keep melee-Vita's rule: deliver every elapsed period,
                 * capped at 8 so a long stall does not replay forever.  The pad sampler no longer comes through here (frame clock above). */
                int burst = 0;
                do {
                    alarm->fire += alarm->period;
                    handler(alarm, NULL);
                } while (alarm->handler == handler && alarm->fire <= now &&
                         ++burst < 8);
                if (alarm->handler == handler && alarm->fire <= now)
                    alarm->fire = now + alarm->period;
            } else {
                OSCancelAlarm(alarm);
                handler(alarm, NULL);
            }
        }
        alarm = next;
    }
    if (melee_vita_dvd_pending()) {
        /* disc completions: their callbacks run "in interrupt context" like every other handler (the poll used to run here with interrupts enabled);
         * `delivering` stays set so the restore below cannot re-enter the alarm walk */
        const BOOL irq_on = OSDisableInterrupts();
        melee_vita_dvd_poll();
        OSRestoreInterrupts(irq_on);
    }
    delivering = 0;
}
#undef delivering

u32 OSGetProgressiveMode(void) { return s_progressive; }
void OSSetProgressiveMode(u32 enabled) { s_progressive = enabled != 0; }
u32 OSGetEuRgb60Mode(void) { return s_eurgb60; }
void OSSetEuRgb60Mode(u32 enabled) { s_eurgb60 = enabled != 0; }
u32 OSGetSoundMode(void) { return s_sound_mode; }
void OSSetSoundMode(u32 mode) { s_sound_mode = mode; }
u32 OSGetResetCode(void) { return 0; }
BOOL OSCheckActiveThreads(void) { return TRUE; }
BOOL DBIsDebuggerPresent(void) { return FALSE; }

OSErrorHandler OSSetErrorHandler(OSError error, OSErrorHandler handler)
{
    (void) error;
    (void) handler;
    return NULL;
}

void OSResetSystem(int reset, u32 reset_code, BOOL force_menu)
{
    melee_vita_log_boot("OSResetSystem(reset=%d code=%u menu=%d): exiting", reset, (unsigned) reset_code, (int) force_menu);
    if (hdset_flush != NULL) hdset_flush();
    if (melee_vita_card_flush != NULL) (void) melee_vita_card_flush();
    melee_launch_guard_disarm();   /* the game asked to end: not a failed start */
    melee_vita_log_stop();
    sceKernelExitProcess(0);
}

void OSReportInit(void) {}
void OSRegisterVersion(const char* version) { (void) version; }

void OSVReport(const char* format, va_list args)
{
#ifdef MELEE_VITA_RELEASE
    (void) format;
    (void) args;
#else
    char message[768];
    va_list log_args;
    va_copy(log_args, args);
    vsnprintf(message, sizeof(message), format, log_args);
    va_end(log_args);
    melee_vita_log_info("%s", message);
    vprintf(format, args);
#endif
}

void OSVAttention(const char* format, va_list args)
{
    OSVReport(format, args);
}

void OSReport(const char* format, ...)
{
    va_list args;
    va_start(args, format);
    OSVReport(format, args);
    va_end(args);
}

void OSPanic(const char* file, int line, const char* format, ...)
{
    char message[512];
    va_list args;
    va_start(args, format);
    vsnprintf(message, sizeof(message), format, args);
    va_end(args);
    printf("PANIC %s:%d: %s\n", file, line, message);
    /* the log is the only trace of a panic on the console: write it (always kept in Release) and close the file before the process goes away */
    melee_vita_log_err("FATAL PANIC %s:%d: %s", file, line, message);
    melee_bootui_fatal(message);   /* a clear screen (out of memory / fatal) until a button, instead of the process just vanishing */
    melee_vita_log_stop();
    sceKernelExitProcess(-1);
    abort();
}

void OSFatal(GXColor foreground, GXColor background, const char* message)
{
    (void) foreground;
    (void) background;
    OSPanic(__FILE__, __LINE__, "%s", message);
}

void DCInvalidateRange(void* address, u32 size) { melee_hd_renderer_notify_write(address, size); }
void DCFlushRange(void* address, u32 size) { melee_hd_renderer_notify_write(address, size); }
void DCStoreRange(void* address, u32 size) { melee_hd_renderer_notify_write(address, size); }
void DCFlushRangeNoSync(void* address, u32 size) { melee_hd_renderer_notify_write(address, size); }
void DCStoreRangeNoSync(void* address, u32 size) { melee_hd_renderer_notify_write(address, size); }
void DCTouchRange(void* address, u32 size) { (void) address; (void) size; }
void ICInvalidateRange(void* address, u32 size) { (void) address; (void) size; }

void DCZeroRange(void* address, u32 size)
{
    if (size != 0) memset(address, 0, size);
}

/* The scene loop (gmscene.c, under TARGET_PC) calls this while it waits for the pad sampler's next sample: wait for the display's next refresh
 * instead of spinning core 0.  melee-pc sleeps toward the earliest alarm (src/pc/os.c); here the alarm IS the refresh. */
void pc_os_wait_alarm(void)
{
    melee_pace_wait_refresh();
    /* The refresh this wait slept for is the pad sampler's alarm: deliver it now.  Left to the 1-in-16 gate it came 15 times in 16 only after
     * the loop had waited one more refresh (vita_alarm_gate.h). */
    melee_vita_os_run_alarms();
}

/* The game's disc waits (lbdvd.c, lbfile.c) spin on a flag set by the DVD reader thread; a short sleep per poll hands it the core. */
void pc_os_deliver(void)
{
    const BOOL enabled = OSDisableInterrupts();   /* callbacks run "in interrupt context", as melee_vita_platform_poll does */
    melee_vita_dvd_poll();
    melee_vita_audio_poll();
    OSRestoreInterrupts(enabled);
}

/* Disc / ARQ waits (the spin loops of lbdvd.c, lbfile.c, lbarq.c and synth.c call this once per poll, only while the thing they wait for is not done).
 * A wait is a run of calls less than 2 ms apart.  Nothing is logged per wait; melee_vita_os_log_yield_stats() (the watchdog, every 2 s) prints one line
 * only when a wait happened in the interval, with the longest one and the caller of the longest, so the line means "the game thread waited". */
static u64 s_wait_start_us, s_wait_last_us, s_wait_longest_us, s_wait_total_us;
static u32 s_wait_count, s_wait_polls, s_wait_sleeps;
static void* s_wait_longest_caller;
static void* s_wait_caller;

uint64_t melee_vita_disc_wait_us(void) { return s_wait_total_us; }   /* vgx_prewarm.cpp (MELEE_HITCH): the game thread's disc waits so far */

void melee_vita_os_log_yield_stats(void)
{
    static u32 reported_waits;
    const u32 waits = s_wait_count;
    if (waits == reported_waits) return;
    reported_waits = waits;
    melee_vita_log_info("[YIELD] game thread waited on the disc: %u waits so far, %u polls (%u slept), longest %llu us from %p, total %llu us",
                        waits, s_wait_polls, s_wait_sleeps, (unsigned long long) s_wait_longest_us, s_wait_longest_caller,
                        (unsigned long long) s_wait_total_us);
}

extern int melee_vita_audio_arq_busy(void);   /* audio.c */

void pc_os_yield(void)
{
    /* Deliver what the waits are waiting for (DVD and ARQ completions), as melee-pc's host harness does in its pc_os_yield
     * (host_deliver): the alarm path that normally delivers them returns early while an alarm is being delivered or interrupts are
     * off, and the first console boot spun here forever after its first disc read. */
    const u64 now_us = sceKernelGetProcessTimeWide();
    const int work = melee_vita_dvd_pending() || melee_vita_audio_arq_busy();
    if (now_us - s_wait_last_us > 2000u) {
        /* a new wait: close the previous one's statistics */
        if (s_wait_last_us > s_wait_start_us) {
            const u64 len = s_wait_last_us - s_wait_start_us;
            s_wait_total_us += len;
            if (len > s_wait_longest_us) { s_wait_longest_us = len; s_wait_longest_caller = s_wait_caller; }
        }
        s_wait_start_us = now_us;
        s_wait_caller = __builtin_return_address(0);
        ++s_wait_count;
    }
    s_wait_last_us = now_us;
    ++s_wait_polls;
    {
        const BOOL enabled = OSDisableInterrupts();   /* callbacks run "in interrupt context", as melee_vita_platform_poll does */
        melee_vita_dvd_poll();
        melee_vita_audio_poll();
        OSRestoreInterrupts(enabled);
    }
    /* A completion was delivered (or an ARAM copy done) by that poll: look at the flag again at once; sleep only when there was nothing to deliver. */
    if (!work) {
        ++s_wait_sleeps;
        sceKernelDelayThread(100);
    }
}
