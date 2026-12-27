/* SPDX-License-Identifier: GPL-3.0-or-later */
/* PORT: one switch for the port's simulation shortcuts (collision broad-phase
 * prechecks, stage-collision culls and the stage-joint matrix cache).
 *
 * Every shortcut is a pure function of simulation state, so a build that has
 * one on is deterministic console-to-console; the switch exists to prove they
 * are also EXACT (same result as the decomp path, i.e. GameCube behaviour) with
 * the per-frame state hash (host/src/host_state.c MELEE_HOST_SIMHASH, tools/simhash)
 * and to keep any that are not proven exact out of netplay / Ranked.
 *
 *   MELEE_SIM_SHORTCUTS=0|1|<mask>  (non-release builds only; default SIM_SC_DEFAULT)
 *
 * Bits that are not in SIM_SC_NET_SAFE are forced off while pc_net_deterministic()
 * is true (netplay, Ranked, recordings). The value is latched once per game tick
 * (pc_sim_shortcuts_refresh(), called from HSD_GObj_RunProcs) so a tick never sees
 * it change half way. Turning a bit off drops the caches it owns. */
#ifndef MELEE_LB_SIMSHORTCUTS_H
#define MELEE_LB_SIMSHORTCUTS_H

#include <stdbool.h>
#include <stdint.h>

enum {
    SIM_SC_FT_GRAB = 1u << 0,    /* ftColl_80078A2C: no catch hitbox -> skip the grab scan */
    SIM_SC_FT_HITAABB = 1u << 1, /* ftColl_80078C70: attacker/defender union AABB reject */
    SIM_SC_FT_HITPOS = 1u << 2,  /* ftColl_8007AE80: hitbox position fast path */
    SIM_SC_IT_AABB = 1u << 3,    /* itcoll.c: item hurt/hit AABB rejects, intangible early-out */
    SIM_SC_LB_PRECHECK = 1u << 4, /* lbcollision.c lbColl_80006E58: capsule distance early-out */
    SIM_SC_MP_SEGCULL = 1u << 5, /* mplib.c: segment-vs-line-box culls in mpCheck* */
    SIM_SC_MP_JOINT = 1u << 6,   /* mplib.c: mpJointMtxCache settled skip, 2D-affine path,
                                    generation (mpColl_804D64AC) bump placement */
    SIM_SC_LB_BONEAABB = 1u << 7, /* lbcollision.c lbColl_8000805C: hurt-bone AABB early-out before caching positions */
    SIM_SC_ALL = 0xFFu,
};

/* Host hash matrix (tools/simhash/run_matrix.sh; Dec 18): with the decomp path as reference, per-bit runs on every combo that
 * diverged showed SIM_SC_MP_JOINT changes stage-collision state on moving stages (Brinstar f906, Mute City f2069: the
 * settled skip leaves out mpJointUpdateDynamics / mpIsland_8005B334 and the 2D path sorts mirrored bounding boxes) and
 * SIM_SC_LB_PRECHECK missed hits on near-singular bones (fixed: radius bound never below the unscaled radius) and
 * SIM_SC_LB_BONEAABB changed which caller filled the per-frame hurtbox position cache (fixed: the reject path fills it the
 * same way). MP_JOINT is therefore off by default; every other bit was bit-exact on all combos after the fixes and is allowed
 * in netplay / Ranked. */
#define SIM_SC_PROVEN_EXACT                                                                     \
    (SIM_SC_FT_GRAB | SIM_SC_FT_HITAABB | SIM_SC_FT_HITPOS | SIM_SC_IT_AABB | SIM_SC_LB_PRECHECK | \
     SIM_SC_MP_SEGCULL | SIM_SC_LB_BONEAABB)
/* Only these stay on in netplay / Ranked. */
#ifndef SIM_SC_NET_SAFE
#define SIM_SC_NET_SAFE SIM_SC_PROVEN_EXACT
#endif
/* Offline default. */
#ifndef SIM_SC_DEFAULT
#define SIM_SC_DEFAULT SIM_SC_PROVEN_EXACT
#endif

extern uint32_t g_sim_shortcuts;

void pc_sim_shortcuts_refresh(void);

static inline bool pc_sim_shortcut(uint32_t bit)
{
    return (g_sim_shortcuts & bit) != 0;
}

static inline bool pc_sim_shortcuts(void)
{
    return g_sim_shortcuts != 0;
}

#endif
