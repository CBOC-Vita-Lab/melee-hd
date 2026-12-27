// melee_host32 internal interface between the host service files (not used by game code).
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <dolphin/types.h>
#ifdef __cplusplus
extern "C" {
#endif
void host_log(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
/* Boot timeline on the REAL clock ("[boot +N ms] name", N = ms since main()); the virtual clock cannot time start-up.  MELEE_HOST_BOOT_LOG=0 silences it. */
void host_boot_mark(const char* name);
void host_bootui_shots(const char* dir);   /* host_bootui.c: the loading / error screens as PPM files (MELEE_HOST_BOOTUI_SHOTS) */
u32 host_mem1_size(void);

/* clock (host_os.cpp) */
int host_clock_is_virtual(void);
void host_clock_advance(s64 ticks);
void host_clock_set_min(s64 ticks);
s64 host_clock_now(void);

/* completions: everything the real hardware delivers from interrupts is queued and delivered on
 * the game thread when interrupts are enabled (OSRestoreInterrupts / frame boundary / waits). */
void host_deliver(void);
void host_arq_deliver(void);
int host_arq_pending(void);
void host_dvd_deliver(void);
int host_dvd_pending(void);
void host_gx_deliver_drawdone(void);
void host_audio_pump(void);

/* frame accounting (host_vi.c) */
u32 host_frame_count(void);

/* pad script (host_pad.c) */
void host_pad_init_script(void);

/* disc (host_dvd.c) */
int host_disc_open(const char* path); /* 0 ok, else a message was printed */
const u8* host_disc_dol(s32* size);

/* GX boundary hooks, implemented by the GX library (gx/gx_stub.cpp: counting stub; gxsdk/host_gx_sdk.cpp: SDK -> vgx) */
void host_gx_init(void);                                     /* after OSInit (MEM1 exists), before the game's GXInit */
void host_gx_notify_write(const void* p, size_t n);          /* CPU wrote memory the GPU may read (DVD/ARQ completion, heap free, archive parse, DCFlush/Store) */
void host_gx_frame_boundary(u32 frame);                      /* VIWaitForRetrace, after the frame counter advanced to `frame` */
const char* host_gx_csv_columns(void);                       /* extra timing-CSV header columns (",a,b" or "") */
int host_gx_csv_row(char* buf, int n);                       /* the matching row fragment; call before host_gx_stats_frame */

/* GX statistics (gx/gx_stub.cpp) */
void host_gx_stats_frame(void);
void host_gx_stats_dump(void);
unsigned long long host_gx_draw_calls(void);
#ifdef __cplusplus
}
#endif
