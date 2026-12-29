/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Vita vertical-interrupt and frame-boundary implementation. */
#include "vita_platform.h"

#include <dolphin/gx.h>
#include <dolphin/vi.h>

#include <psp2/display.h>
#include "vita_pace.h"
#include "vita_pace_core.h"
#include "vita_options.h"
#include "vita_log.h"
#include <stdint.h>
#include <psp2/kernel/processmgr.h>

static u32 s_retrace_count;
static VIRetraceCallback s_pre_callback;
static VIRetraceCallback s_post_callback;
static void* s_next_framebuffer;
static void* s_current_framebuffer;
static BOOL s_black = TRUE;

#ifndef MELEE_HD_SDK_GX   /* the retail SDK (sdk/dolphin gx/GXFrameBuf.c) defines the render modes when it is linked */
GXRenderModeObj GXNtsc480Int = {
    VI_TVMODE_NTSC_INT, 640, 480, 480, 40, 0, 640, 480,
    VI_XFBMODE_DF, 0, 0,
    { { 6, 6 }, { 6, 6 }, { 6, 6 }, { 6, 6 }, { 6, 6 }, { 6, 6 },
      { 6, 6 }, { 6, 6 }, { 6, 6 }, { 6, 6 }, { 6, 6 }, { 6, 6 } },
    { 0, 0, 21, 22, 21, 0, 0 },
};

GXRenderModeObj GXNtsc480IntDf = {
    VI_TVMODE_NTSC_INT, 640, 480, 480, 40, 0, 640, 480,
    VI_XFBMODE_DF, 0, 0,
    { { 6, 6 }, { 6, 6 }, { 6, 6 }, { 6, 6 }, { 6, 6 }, { 6, 6 },
      { 6, 6 }, { 6, 6 }, { 6, 6 }, { 6, 6 }, { 6, 6 }, { 6, 6 } },
    { 8, 8, 10, 12, 10, 8, 8 },
};
#endif /* MELEE_HD_SDK_GX */

void VIInit(void) {}
void VIConfigure(const GXRenderModeObj* mode) { (void) mode; }
void VIConfigurePan(u16 x, u16 y, u16 width, u16 height)
{
    (void) x; (void) y; (void) width; (void) height;
}
void VIFlush(void) {}

u64 g_melee_vita_vi_wait_us;
u32 g_melee_vita_vi_calls;
static uint32_t s_last_retrace_vc;
static int s_retrace_started;

/* Melee HD: the retrace is the DISPLAY's refresh count, not a clock.  One call returns after one more refresh than the previous call saw: it waits
 * when the game was early, returns at once when a refresh already passed (the game ran long; nothing is waited for and nothing is made up here).
 * Game ticks do not come from here: they come from the pad sampler alarm, which is locked to the same count (pace.c, vita_pace_core.h).
 *
 * The wait is BOUNDED and never calls sceDisplayWaitVblankStart: with the panel off (vitacompanion `screen off`) vblanks stop and that call does
 * not return (the melee-Vita freeze of 13 Dec).  The count comes from the display clock (pace.c), which follows the hardware count and keeps going
 * by wall time when it stops; melee_pace_wait_refresh sleeps in short slices.  The loop also has its own wall-clock cap. */
/* online quick chat (platforms/vita-hd/net/hdnet_game.c): D-pad phrases and the banner, once per frame; weak so a build without the net layer links */
extern void hdnet_chat_frame(void) __attribute__((weak));
/* netplay time-sync pacing (platforms/vita-hd/src/pace.c): smooth phase adjustment during active netplay, zero effect offline */
extern uint32_t melee_pace_net_timesync(uint32_t vc) __attribute__((weak));

void VIWaitForRetrace(void)
{
    const u64 wait_start = sceKernelGetProcessTimeWide();
    uint32_t vc = melee_pace_refresh_count();
    if (!s_retrace_started) {
        s_retrace_started = 1;
        s_last_retrace_vc = vc;
    }
    while ((int32_t) (vc - s_last_retrace_vc) < 1) {
        if (sceKernelGetProcessTimeWide() - wait_start > 4u * MELEE_PACE_REFRESH_US) {   /* cannot happen with a working clock: never hang */
            vc = s_last_retrace_vc + 1;
            break;
        }
        melee_pace_wait_refresh();
        vc = melee_pace_refresh_count();
    }
    if (melee_pace_net_timesync != NULL) {
        vc = melee_pace_net_timesync(vc);
    }
    s_retrace_count += vc - s_last_retrace_vc;
    s_last_retrace_vc = vc;
    g_melee_vita_vi_wait_us += sceKernelGetProcessTimeWide() - wait_start;
    ++g_melee_vita_vi_calls;
    melee_vita_os_run_alarms();
    melee_vita_card_poll();
    if (hdnet_chat_frame != NULL) hdnet_chat_frame();
    if (s_pre_callback != NULL) s_pre_callback(s_retrace_count);
    s_current_framebuffer = s_next_framebuffer;
    if (s_post_callback != NULL) s_post_callback(s_retrace_count);
    {
        static int s_exit_after_frames = -1;
        if (__builtin_expect(s_exit_after_frames < 0, 0)) {
            const int n = melee_cfg_int("MELEE_EXIT_AFTER_FRAMES", 0);
            s_exit_after_frames = n > 0 ? n : 0;
        }
        if (__builtin_expect(s_exit_after_frames > 0 && g_melee_vita_vi_calls >= (u32) s_exit_after_frames, 0)) {
            extern void gxglue_drain(void) __attribute__((weak));
            melee_vita_log_info("[EXIT] MELEE_EXIT_AFTER_FRAMES=%d reached; draining pipeline and calling sceKernelExitProcess(0)", s_exit_after_frames);
            if (gxglue_drain != NULL) gxglue_drain();
            sceKernelExitProcess(0);
        }
    }
}

u32 VIGetTvFormat(void) { return VI_NTSC; }
u32 VIGetRetraceCount(void) { return s_retrace_count; }
u32 VIGetNextField(void) { return s_retrace_count & 1u; }
u32 VIGetDTVStatus(void) { return 0; }
void* VIGetCurrentFrameBuffer(void) { return s_current_framebuffer; }
void* VIGetNextFrameBuffer(void) { return s_next_framebuffer; }
void VISetNextFrameBuffer(void* framebuffer) { s_next_framebuffer = framebuffer; }
void VISetBlack(BOOL black) { s_black = black; }

VIRetraceCallback VISetPreRetraceCallback(VIRetraceCallback callback)
{
    VIRetraceCallback previous = s_pre_callback;
    s_pre_callback = callback;
    return previous;
}

VIRetraceCallback VISetPostRetraceCallback(VIRetraceCallback callback)
{
    VIRetraceCallback previous = s_post_callback;
    s_post_callback = callback;
    return previous;
}

u16 VIPadFrameBufferWidth(u16 width)
{
    return (u16) ((width + 15u) & ~15u);
}
