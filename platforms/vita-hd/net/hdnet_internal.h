/* hdnet internals shared by the engine (hdnet_core.cpp), the transports and the game hooks (hdnet_game.c). */
#ifndef HDNET_INTERNAL_H
#define HDNET_INTERNAL_H

#include "hdnet.h"

/* Developer / harness environment switches (HDNET_TEST_*, HDNET_SIM, HDNET_NOAUTH, HDNET_CK_LOG, HDNET_RULE_*, HDSVC_URL, ...). A release build
 * (MELEE_VITA_RELEASE, TC_PLAYER=1) reads none of them and does not even contain their names. */
#ifdef MELEE_VITA_RELEASE
#define HDNET_DEVENV(name) ((const char*) 0)
#else
#include <stdlib.h>
#define HDNET_DEVENV(name) getenv(name)
#endif

#ifdef __cplusplus
extern "C" {
#endif

/* One controller sample on the wire (9 bytes: button16, 4 sticks, 2 triggers, scene-exit mark). */
typedef struct HdPad {
    uint16_t button;
    int8_t sx, sy, cx, cy;
    uint8_t lt, rt;
    uint8_t ex; /* 0, or 0x80 | (scene exit counter & 0x7f): "my scene has asked to end" (see hdnet_scene_hold) */
} HdPad;

/* ---- per-tick entry points for the game hooks (all game thread) ------------------------------------------------------ */
bool hdnet_lockstep(void); /* RUNNING or RECONNECTING */
/* Start of frame f: hand in the local raw sample (ignored for spectators), get the synced pads of ports 0..3
 * (present[i] = a human is on port i). Blocks, bounded, until every remote input for this frame is here; returns false
 * when the session ended meanwhile (the caller then runs the frame on neutral pads and the scene loop leaves). */
bool hdnet_tick_begin(const HdPad* local, HdPad out[4], uint8_t present[4]);
/* The state checksum of the frame just entered (computed by the game hook after the pads were written). */
void hdnet_tick_checksum(int32_t frame, uint32_t ck);
/* After the tick: advances the frame counter; true when another tick should run at once (spectator catching up). */
bool hdnet_tick_end(void);
/* Scene hand-off (see hdnet_core.cpp): true while the scene that asked to end must keep ticking. */
bool hdnet_scene_hold(void);
/* Extra nanoseconds to add to the next frame's pacing wait (time sync: this console is ahead). */
uint64_t hdnet_pace_adjust_ns(void);
/* Signed microsecond pacing adjustment for Vita's phase-accumulating pacer ([-1500, +2500] us). */
int32_t hdnet_pace_adjust_signed_us(void);
bool hdnet_is_spectator(void);
/* Application messages on the reliable channel (type >= 0x10), the game's pc_net_send/recv_reliable. */
bool hdnet_app_send(uint8_t type, const void* payload, int len);
int hdnet_app_recv(uint8_t* type, void* payload, int max); /* >= 0 length, -1 empty */
/* Game-facing: where the engine writes its log lines (the platform's pc_log_line). */
void hdnet_log(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
void hdnet_log_v(const char* fmt, __builtin_va_list ap);
uint64_t hdnet_now_us(void);
void hdnet_sleep_us(unsigned us);
/* Checksum log for the host harness (HDNET_CK_LOG=<file>): one "frame ck" line per frame. */
void hdnet_ck_log(int32_t frame, uint32_t ck);

#ifdef __cplusplus
}
#endif

#endif
