extern unsigned int aurora_draw_tag; /* aurora: which GX link is rendering */
/* Renderer metadata (sdk GXMisc.c, PORT_GX builds only; weak so every host variant links): the interface link's draws are marked as the HUD so the
 * present's edge smoothing leaves them alone (vgx PORT_GX_MARK_HUD_BEGIN / END = 1 / 2). */
extern void PortGXMark(unsigned int kind) __attribute__((weak));
#define HSD_GXLINK_HUD 11
#include "gobj.h"

#include "fog.h"
#include "gobjplink.h"
#include "gobjproc.h"
#include "lobj.h"

HSD_GObjProc** HSD_GObj_ProcList;
HSD_GObjProc** HSD_GObj_GObjProcHead;
s32 HSD_GObj_804D783C;
HSD_GObjProc* HSD_GObj_CurrentInvokedProc;
s32 HSD_GObj_CurrentInvokedSLink;
HSD_GObjProc* HSD_GObj_NextInvokedProc;
HSD_GObj** HSD_GObjPLinkHead;
HSD_GObj** plinklow_gobjs;
HSD_GObj** HSD_GObjGXLinkHead;
HSD_GObj** HSD_GObj_804D7820;
HSD_GObj* HSD_GObj_CurrentInvokedProcGObj;
HSD_GObj* HSD_GObj_804D7818;
HSD_GObj* HSD_GObj_804D7814;
GObjFunc* HSD_GObj_804D7810;

int HSD_GObj_804085F0[] = { 1, 4, 2, 0 };

static inline void GObj_SetFlag1_inline(HSD_GObjProc* proc, u8 value)
{
    while (proc != NULL) {
        proc->flags_1 = value;
        proc = proc->child;
    }
}

static inline void GObj_SetFlag2_inline(HSD_GObjProc* proc, u8 value)
{
    while (proc != NULL) {
        proc->flags_2 = value;
        proc = proc->child;
    }
}

void HSD_GObj_80390C5C(HSD_GObj* gobj)
{
    GObj_SetFlag1_inline(gobj->proc, 1);
}

void HSD_GObj_80390C84(HSD_GObj* gobj)
{
    GObj_SetFlag1_inline(gobj->proc, 0);
}

void HSD_GObj_80390CAC(HSD_GObj* gobj)
{
    GObj_SetFlag2_inline(gobj->proc, 0);
}

void HSD_GObj_80390CD4(HSD_GObj* gobj)
{
    HSD_GObjProc* p = gobj->proc;

    while (p != NULL) {
        p->flags_3 = HSD_GObj_804D783C;
        p = p->child;
    }
}

/* PORT: src/melee/lb/lbsimshortcuts.h; latched once per tick so a tick never sees the switch change. */
extern void pc_sim_shortcuts_refresh(void);
#if defined(TARGET_VITA) && !defined(MELEE_VITA_RELEASE)
/* PORT (L-simperf): the on-device sampler's game-thread hook (platforms/vita-hd/src/vgx_gxm_sampler.cpp, GXV_SAMPLER_GAME=1). */
extern void melee_sampler_game_hook(void) __attribute__((weak));
extern volatile int melee_game_phase;   /* gmscene.c */
#endif

#ifndef MELEE_VITA_RELEASE
/* PORT (L-simperf): MELEE_SIMPROF=1 times every proc call of the simulation tick (by the gobj's classifier and by the proc's
 * s_link) and every render callback of the draw walk (by classifier and by GX link), and prints the per-tick means every 600
 * ticks. Two OSGetTime reads per call (~0.2 ms a tick in total): profiling only. Never changes what runs. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dolphin/os.h>
#define SIMPROF_N 64
static int s_simprof = -1;
static u64 s_sp_cls[SIMPROF_N], s_sp_link[SIMPROF_N], s_dp_cls[SIMPROF_N], s_dp_link[SIMPROF_N];
static u32 s_sp_ncls[SIMPROF_N], s_dp_ncls[SIMPROF_N];
static u32 s_sp_ticks;
static inline int simprof_on(void)
{
    if (s_simprof < 0) {
        const char* e = getenv("MELEE_SIMPROF");
        s_simprof = e != NULL && e[0] == '1';
    }
    return s_simprof;
}
static void simprof_print(const char* what, u64* by_cls, u32* n_cls, u64* by_link, u32 ticks)
{
    char line[900];
    int n = 0, i;
    u64 tot = 0;
    for (i = 0; i < SIMPROF_N; i++) tot += by_cls[i];
    n += snprintf(line + n, sizeof line - n, "[SIMPROF] %s per tick %.3f ms; by class:", what, (double) OSTicksToMicroseconds(tot) / 1000.0 / ticks);
    for (i = 0; i < SIMPROF_N && n < (int) sizeof line - 40; i++) {
        if (by_cls[i] != 0) {
            n += snprintf(line + n, sizeof line - n, " c%d=%.3f(%u)", i, (double) OSTicksToMicroseconds(by_cls[i]) / 1000.0 / ticks, n_cls[i] / ticks);
        }
    }
    OSReport("%s\n", line);
    n = 0;
    n += snprintf(line + n, sizeof line - n, "[SIMPROF] %s by link:", what);
    for (i = 0; i < SIMPROF_N && n < (int) sizeof line - 40; i++) {
        if (by_link[i] != 0) {
            n += snprintf(line + n, sizeof line - n, " l%d=%.3f", i, (double) OSTicksToMicroseconds(by_link[i]) / 1000.0 / ticks);
        }
    }
    OSReport("%s\n", line);
}
static void simprof_tick_done(void)
{
    if (++s_sp_ticks == 600) {
        simprof_print("sim", s_sp_cls, s_sp_ncls, s_sp_link, 600);
        simprof_print("draw", s_dp_cls, s_dp_ncls, s_dp_link, 600);
        {
            extern u32 hsd_pobj_jprod_stats[3];
            OSReport("[SIMPROF] joint products per tick: %u lookups, %u from the memo\n", hsd_pobj_jprod_stats[0] / 600,
                     hsd_pobj_jprod_stats[1] / 600);
            hsd_pobj_jprod_stats[0] = hsd_pobj_jprod_stats[1] = 0;
            {
                extern u32 hsd_pobj_envsnap_stats[3];
                OSReport("[SIMPROF] skinned PObj redraws per tick: %u tried, %u reused, %u snapshots\n", hsd_pobj_envsnap_stats[0] / 600,
                         hsd_pobj_envsnap_stats[1] / 600, hsd_pobj_envsnap_stats[2] / 600);
                hsd_pobj_envsnap_stats[0] = hsd_pobj_envsnap_stats[1] = hsd_pobj_envsnap_stats[2] = 0;
            }
            {
                extern u32 hsd_mobj_try_stats[2];
                OSReport("[SIMPROF] native material set-ups per tick: %u calls, %u cache slots checked\n", hsd_mobj_try_stats[0] / 600,
                         hsd_mobj_try_stats[1] / 600);
                hsd_mobj_try_stats[0] = hsd_mobj_try_stats[1] = 0;
            }
        }
        memset(s_sp_cls, 0, sizeof s_sp_cls); memset(s_sp_link, 0, sizeof s_sp_link); memset(s_sp_ncls, 0, sizeof s_sp_ncls);
        memset(s_dp_cls, 0, sizeof s_dp_cls); memset(s_dp_link, 0, sizeof s_dp_link); memset(s_dp_ncls, 0, sizeof s_dp_ncls);
        s_sp_ticks = 0;
    }
}
#define SIMPROF_CALL(call, gobj, link, tcls, tncls, tlink)                     \
    do {                                                                     \
        if (__builtin_expect(s_simprof > 0, 0)) {                            \
            OSTime t0_ = OSGetTime();                                        \
            int c_ = (gobj)->classifier & (SIMPROF_N - 1);                   \
            int l_ = (link) & (SIMPROF_N - 1);                               \
            call;                                                            \
            t0_ = OSGetTime() - t0_;                                         \
            tcls[c_] += t0_; tncls[c_]++; tlink[l_] += t0_;                  \
        } else {                                                             \
            call;                                                            \
        }                                                                    \
    } while (0)
#else
#define SIMPROF_CALL(call, gobj, link, tcls, tncls, tlink) call
static inline int simprof_on(void) { return 0; }
static inline void simprof_tick_done(void) {}
#endif

/// GObj_RunProcs
void HSD_GObj_RunProcs(void)
{
    s32 i;
    HSD_GObjProc* proc;
    HSD_GObj* gobj;

    u64 var_r31 =
        HSD_GObjLibInitData.unk_2 != NULL ? *HSD_GObjLibInitData.unk_2 : 0;
    HSD_GObj_804D783C += 1;
    if (HSD_GObj_804D783C > 2) {
        HSD_GObj_804D783C = 0;
    }
    pc_sim_shortcuts_refresh();
    if (simprof_on()) {
        simprof_tick_done();
    }
#if defined(TARGET_VITA) && !defined(MELEE_VITA_RELEASE)
    if (melee_sampler_game_hook != NULL) {
        melee_sampler_game_hook();
    }
#endif

    for (i = 0; i <= HSD_GObjLibInitData.gproc_pri_max; i++) {
        HSD_GObj_CurrentInvokedSLink = i;
        proc = HSD_GObj_GObjProcHead[i];
        while (proc != NULL) {
            HSD_GObj_NextInvokedProc = proc->next;
            if (proc->flags_3 != HSD_GObj_804D783C) {
                proc->flags_3 = HSD_GObj_804D783C;
                gobj = proc->gobj;
                /* p_link_max defaults to 0x3F, so the shift can reach bit 63;
                 * 1LL << 63 is signed overflow. */
                if (!(var_r31 & (1ULL << gobj->p_link)) &&
                    !(proc->flags_1) &&
                    !(proc->flags_2))
                {
                    HSD_GObj_CurrentInvokedProcGObj = gobj;
                    HSD_GObj_CurrentInvokedProc = proc;
#if defined(TARGET_VITA) && !defined(MELEE_VITA_RELEASE)
                    if (gobj->classifier == 4) {
                        melee_game_phase = 4;   /* (sampler split: a fighter's simulation proc, "game-fsim") */
                    }
#endif
                    SIMPROF_CALL(proc->on_invoke(proc->gobj), gobj, i, s_sp_cls, s_sp_ncls, s_sp_link);
#if defined(TARGET_VITA) && !defined(MELEE_VITA_RELEASE)
                    melee_game_phase = 1;
#endif
                    HSD_GObj_NextInvokedProc = proc->next;
                    if (HSD_GObj_DelayedProcInfo.x0.flags != 0) {
                        HSD_GObj_DelayedProcInfo.x0.x0.in_delayed_proc = 1;
                        if (HSD_GObj_DelayedProcInfo.x0.x0.delay_remove_gobj) {
                            HSD_GObjFree(proc->gobj);
                        } else {
                            if (HSD_GObj_DelayedProcInfo.x0.x0
                                    .delay_change_gobj_pri)
                            {
                                HSD_GObjPLink_ChangeGObjPri_Unk(
                                    HSD_GObj_DelayedProcInfo.type, proc->gobj,
                                    HSD_GObj_DelayedProcInfo.p_link,
                                    HSD_GObj_DelayedProcInfo.p_prio,
                                    HSD_GObj_DelayedProcInfo.gobj);
                            }
                            if (HSD_GObj_DelayedProcInfo.x0.x0
                                    .delay_remove_proc)
                            {
                                HSD_GObjProc_RemoveProc(proc);
                            }
                        }
                        HSD_GObj_DelayedProcInfo.x0.flags = 0;
                    }
                    HSD_GObj_CurrentInvokedProcGObj = NULL;
                    HSD_GObj_CurrentInvokedProc = NULL;
                }
            }
            proc = HSD_GObj_NextInvokedProc;
        }
    }
}

/// GObj_GetFlagFromArray
u32 HSD_GObj_80390EB8(s32 i)
{
    return HSD_GObj_804085F0[i];
}

static inline void render_gobj(HSD_GObj* cur, int i)
{
    HSD_GObj* saved = HSD_GObj_804D7814;
    HSD_GObj_804D7814 = cur;
    cur->render_cb(cur, i);
    HSD_GObj_804D7814 = saved;
}

/// GObj_SetTextureCamera
void HSD_GObj_80390ED0(HSD_GObj* gobj, u32 mask)
{
    s32 i = 0;
    while (mask) {
        if (mask & 1) {
            u64 prios = gobj->gxlink_prios;
            s32 j = 0;
            while (prios) {
                if (prios & 1) {
                    HSD_GObj* cur;
                    aurora_draw_tag = (unsigned int) j;
                    if (j == HSD_GXLINK_HUD && PortGXMark != NULL) {
                        PortGXMark(1);
                    }
                    for (cur = HSD_GObjGXLinkHead[j]; cur != NULL;
                         cur = cur->next_gx)
                    {
                        if (cur->render_cb != NULL) {
#if defined(TARGET_VITA) && !defined(MELEE_VITA_RELEASE)
                            /* (sampler split: a fighter's render callback is phase 3, "game-fdraw") */
                            if (cur->classifier == 4) {
                                melee_game_phase = 3;
                            }
#endif
                            SIMPROF_CALL(render_gobj(cur, i), cur, j, s_dp_cls, s_dp_ncls, s_dp_link);
#if defined(TARGET_VITA) && !defined(MELEE_VITA_RELEASE)
                            melee_game_phase = 2;
#endif
                        }
                    }
                    if (j == HSD_GXLINK_HUD && PortGXMark != NULL) {
                        PortGXMark(2);
                    }
                    /* Clear the tag so draws issued outside this loop are
                     * reported as unattributed rather than inheriting the
                     * last link we happened to iterate. */
                    aurora_draw_tag = 0xFFFFu;
                }
                j++;
                prios >>= 1;
            }
        }
        i++;
        mask >>= 1;
    }
}

/// GObj_RunGXLinkMaxCallbacks
void HSD_GObj_80390FC0(void)
{
    HSD_GObj* saved;
    HSD_GObj* cur = HSD_GObjGXLinkHead[HSD_GObjLibInitData.gx_link_max + 1];
    aurora_draw_tag = 0xF000u | (HSD_GObjLibInitData.gx_link_max + 1);
    while (cur != NULL) {
        if (cur->render_cb != NULL) {
            saved = HSD_GObj_804D7818;
            HSD_GObj_804D7818 = cur;
            cur->render_cb(cur, 0);
            HSD_GObj_804D7818 = saved;
        }
        cur = cur->next_gx;
    }
}

struct _unk_gobj_struct HSD_GObj_DelayedProcInfo;
HSD_ObjAllocData gobjproc_alloc_data;
HSD_ObjAllocData gobj_alloc_data;
HSD_GObjLibInitDataType HSD_GObjLibInitData;
