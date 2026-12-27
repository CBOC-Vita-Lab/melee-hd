#ifndef MELEE_GR_GRSTATICBAKE_H
#define MELEE_GR_GRSTATICBAKE_H

#include <Runtime/platform.h>
#include <sysdolphin/baselib/forward.h>

typedef struct BakeUnbakedNode {
    HSD_JObj* jobj;
    u8 is_subtree;
    u8 pass_mask; /* bit 0 = OPA, bit 1 = TEXEDGE, bit 2 = XLU */
} BakeUnbakedNode;

void grStaticBake_OnStageStart(void);
void grStaticBake_ResetAll(void);
u32 grStaticBake_GetLiveSlotCount(void);
void grStaticBake_FreeGObj(HSD_GObj* gobj);
bool grStaticBake_HasUnbaked(HSD_GObj* gobj, intptr_t code);
bool grStaticBake_GetUnbaked(HSD_GObj* gobj, intptr_t code,
                             const BakeUnbakedNode** out_nodes, u32* out_count);
bool grStaticBake_Draw(HSD_GObj* gobj, intptr_t code, bool* shadow_synced);

#endif
