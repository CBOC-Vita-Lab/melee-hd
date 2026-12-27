#ifndef MELEE_LB_LBWIDE_H
#define MELEE_LB_LBWIDE_H

/* 16:9 pictures of the screens outside a match (PC / Vita only).
 *
 * pc_widescreen_scale() widens every camera, so art keeps its proportions and
 * the picture gains a strip on both sides.  Backdrops, masks and frames were
 * modelled for 640x480 with a small margin and end inside those strips.
 * These helpers carry them on to the new edges: a joint is scaled or moved,
 * or only the outermost vertices of a flat frame are pulled outwards (its
 * inner shape stays as it is).  All of them do nothing while the picture is
 * the original one. */

#include <Runtime/platform.h>

#include <sysdolphin/baselib/forward.h>

#ifdef TARGET_PC
/// The widening of the picture being shown: 1 = the original 73:60, about 1.45 in 16:9.
f32 lbWide_Scale(void);

/// A joint whose animation may rewrite its scale and position every tick.
typedef struct LbWideJoint {
    HSD_JObj* jobj;
    f32 kx, ky;         ///< factors for scale x and scale y
    f32 kt, pivot;      ///< factor for the distance of translation x from pivot
    f32 sx, sy, tx;     ///< what lbWide_JointUpdate() wrote last
    bool seen;
} LbWideJoint;

/// Start widening joint @p idx (lb_80011E24 numbering) of the tree @p root.
/// Its children are scaled with it: give those that must keep their shape a joint with the inverse factors.
void lbWide_JointInit(LbWideJoint* w, HSD_JObj* root, int idx, f32 kx, f32 ky, f32 kt, f32 pivot);
/// The same for a panel that waits outside the picture and slides to @p pivot: it waits (and starts) further out.
void lbWide_ParkedInit(LbWideJoint* w, HSD_JObj* root, int idx, f32 parked, f32 further, f32 pivot);
/// Call after the animation of the tick; multiplies only values the animation has written since.
void lbWide_JointUpdate(LbWideJoint* w);

/// Repeat the textures of joint @p idx @p k times as often across: for a tiled wall whose joint was scaled by @p k.
void lbWide_TexRepeat(HSD_JObj* root, int idx, f32 k);

/// Pull the outer vertices of all shapes of joint @p idx outwards: local x <= @p lo becomes @p new_lo, x >= @p hi becomes @p new_hi.
/// Call once, after the joints are loaded and before they are drawn.
void lbWide_ExtendShape(HSD_JObj* root, int idx, f32 lo, f32 new_lo, f32 hi, f32 new_hi);
#endif

#endif
