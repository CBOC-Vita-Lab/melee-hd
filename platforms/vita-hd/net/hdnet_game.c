/* SPDX-License-Identifier: GPL-3.0-or-later */
/* hdnet game hooks: the pc_net_* entry points the game's scene loop already calls (src/pc/net.h, src/melee/gm/gmscene.c,
 * axdriver.c, ...), implemented on the hdnet lockstep engine instead of melee-pc's rollback engine. Used by the Vita HD
 * platform and the host harness; the SDL desktop build keeps src/pc/net.c.
 *
 * What lives here (game thread only):
 *   - input injection: the synced pads of all players replace the pad queue head once per tick (qtype 2: a full queue
 *     drops the new raw sample, never the head);
 *   - the per-frame state checksum (inputs, the RNG state the previous frame left BEFORE the reseed, each fighter AND its secondary
 *     (Nana) position/facing/percent/action/stocks/velocities/shield, every item's kind/state/position, the match timer, the rules),
 *     so a divergence is caught on the frame it happens;
 *   - the fight RNG reseed (seed x frame): a divergence that touched only the RNG heals on the next tick;
 *   - the scene hand-off, the audio-answer rules, and a test entry for the host harness (pc_net_test_*). */
#include <pc/compat.h>
#include <pc/net.h>
#include <pc/pc.h>
#include <pc/net_chat.h>

#include "hdnet.h"
#include "hdnet_hub.h"
#include "hdnet_internal.h"
#include "hdsvc.h"
#include "hdnet_ids.h"
#include "hdnet_rules.h"
#if defined(__has_include) && __has_include("melee/mn/online_client.h")
#include "melee/mn/online_client.h"
#else
#include "contract/online_client.h"
#endif

#include <dolphin/gx.h>
#include <dolphin/pad.h>
#include <sysdolphin/baselib/controller.h>
#include <sysdolphin/baselib/gobj.h>
#include <sysdolphin/baselib/initialize.h>
#include <sysdolphin/baselib/random.h>
#include <sysdolphin/baselib/tobj.h>
#include <sysdolphin/baselib/video.h>
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wscalar-storage-order"
#include <melee/ft/fighter.h>
#include <melee/ft/inlines.h>
#include <melee/gm/gm_1A3F.h>
#include <melee/gm/gmresult.h>
#include <melee/gm/gmvs.h>
#include <melee/gm/gmvsmelee.h>
#include <melee/gm/types.h>
#include <melee/gr/stage.h>
#include <melee/it/forward.h>
#include <melee/it/types.h>
#include <melee/pl/player.h>
#pragma GCC diagnostic pop

extern void ifNet_RefreshBanner(void) __attribute__((weak));
extern void melee_skin_begin_frame(void) __attribute__((weak));
extern void melee_skin_end_frame(void) __attribute__((weak));
extern int oc_text_filter(const char* utf8) __attribute__((weak));

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern struct GameSceneInfo* gm_804D6720; /* current scene (gmscene.c) */

/* ---- helpers --------------------------------------------------------------------------------------------------------- */
static int scene_kind(void) {
    return gm_804D6720 != NULL ? gm_804D6720->scene_kind : -1;
}

static bool in_fight(void) {
    int k = scene_kind();
    return k == GS_VS || k == GS_SUDDEN_DEATH;
}

static uint32_t fnv1a(uint32_t h, const void* data, size_t n) {
    const uint8_t* b = (const uint8_t*) data;
    for (size_t i = 0; i < n; i++) {
        h = (h ^ b[i]) * 16777619u;
    }
    return h;
}

static int8_t at_rest(int8_t v) {
    return v >= -2 && v <= 2 ? 0 : v; /* Slippi's clamp: idle stick noise is not an input */
}

static void to_hd(HdPad* w, const PADStatus* p) {
    memset(w, 0, sizeof *w);
    w->button = p->button;
    w->sx = at_rest(p->stickX);
    w->sy = at_rest(p->stickY);
    w->cx = at_rest(p->substickX);
    w->cy = at_rest(p->substickY);
    w->lt = p->triggerLeft;
    w->rt = p->triggerRight;
}

static void from_hd(PADStatus* p, const HdPad* w) {
    memset(p, 0, sizeof *p);
    p->button = w->button;
    p->stickX = w->sx;
    p->stickY = w->sy;
    p->substickX = w->cx;
    p->substickY = w->cy;
    p->triggerLeft = w->lt;
    p->triggerRight = w->rt;
    p->err = PAD_ERR_NONE;
}

static PADStatus* pad_head(void) {
    PadLibData* p = &HSD_PadLibData;
    return p->queue[p->qread].stat;
}

/* Re-expose the slot the last tick consumed (extra ticks while a spectator catches up). */
static PADStatus* unconsume(void) {
    PadLibData* p = &HSD_PadLibData;
    if (p->qcount >= p->qnum) {
        return NULL;
    }
    p->qread = (uint8_t) ((p->qread + p->qnum - 1) % p->qnum);
    p->qcount++;
    return p->queue[p->qread].stat;
}

static uint32_t g_last_ck;
static int32_t g_last_frame = -1;     /* the last lockstep frame simulated (result reports after the session ended) */
static int32_t g_desync_latched = -1; /* the frame of this session's detected desync, kept after the session ended (BL2) */
static void net_end_watch(void);
static bool g_watch_live;           /* lockstep of an online match is (or was until now) running */
static char g_watch_match[24];      /* the service's match id seen while it ran */
static uint16_t g_phys_buttons;
static int g_local_pad_port = 0;
static void service_pump(void);
int hdnet_test_next_game(void);

/* D52: pick the first connected local pad (err == PAD_ERR_NONE) instead of hardcoding port 0
 * so PS TV players with a DualShock on port 2..4 can play online and LAN. */
static int pick_local_pad(const PADStatus* pads) {
    if (g_local_pad_port >= 0 && g_local_pad_port < PAD_MAX_CONTROLLERS &&
        pads[g_local_pad_port].err == PAD_ERR_NONE) {
        return g_local_pad_port;
    }
    for (int i = 0; i < PAD_MAX_CONTROLLERS; i++) {
        if (pads[i].err == PAD_ERR_NONE) {
            g_local_pad_port = i;
            return i;
        }
    }
    g_local_pad_port = 0;
    return 0;
}

#ifndef MELEE_VITA_RELEASE
/* Test builds keep what went into the last checksums, piece by piece, so that a desync can be traced: compare the "hdnet parts" lines of two consoles. */
typedef struct CkParts {
    int32_t frame;
    uint32_t pads, rng, scene, clock, items, n_items, fighter[4], sub[4], rules, ck;
    int32_t stocks[4], stage;
    uint32_t raw[4][13]; /* the bits of position, facing, percent, own speed, knockback, shield, ground speed */
    int32_t motion[4];
} CkParts;
#define CK_RING 64
static CkParts g_parts[CK_RING];
static CkParts g_part;
static void ck_parts_print(int32_t frame) {
    /* through the log, not stderr: on the console only the log reaches the card */
    for (int32_t f = frame - 3; f <= frame + 3; f++) {
        const CkParts* c = &g_parts[(uint32_t) f % CK_RING];
        if (f <= 0 || c->frame != f) continue;
        pc_log_line("hdnet parts %d: pads %08x rng %08x scene %08x clock %08x items %u/%08x stage %d rules %08x = %08x", f, c->pads, c->rng, c->scene, c->clock,
                    c->n_items, c->items, c->stage, c->rules, c->ck);
        for (int i = 0; i < 4; i++) {
            if (c->fighter[i] == 0) continue;
            const uint32_t* w = c->raw[i];
            pc_log_line("hdnet parts %d: p%d %08x sub %08x stocks %d motion %d pos %08x %08x %08x face %08x pct %08x", f, i + 1, c->fighter[i], c->sub[i], c->stocks[i],
                        c->motion[i], w[0], w[1], w[2], w[3], w[4]);
            pc_log_line("hdnet parts %d: p%d vel %08x %08x %08x kb %08x %08x %08x shield %08x gr %08x", f, i + 1, w[5], w[6], w[7], w[8], w[9], w[10], w[11], w[12]);
        }
    }
}
#define CK_PART(field, value) (g_part.field = (value))
#else
#define CK_PART(field, value) ((void) 0)
#endif

static void ck_fighter(uint32_t* ck, HSD_GObj* gobj) {
    if (gobj == NULL || gobj->classifier != HSD_GOBJ_CLASS_FIGHTER) {
        return;
    }
    const Fighter* fp = GET_FIGHTER(gobj);
    uint32_t h = *ck;
    h = fnv1a(h, &fp->cur_pos, sizeof fp->cur_pos);
    h = fnv1a(h, &fp->facing_dir, sizeof fp->facing_dir);
    h = fnv1a(h, &fp->dmg.x1830_percent, sizeof fp->dmg.x1830_percent);
    h = fnv1a(h, &fp->motion_id, sizeof fp->motion_id);
    h = fnv1a(h, &fp->self_vel, sizeof fp->self_vel);
    h = fnv1a(h, &fp->x8c_kb_vel, sizeof fp->x8c_kb_vel);
    h = fnv1a(h, &fp->shield_health, sizeof fp->shield_health);
    *ck = h;
}

static uint32_t frame_checksum(const PADStatus* head, uint32_t pre_rng) {
    uint32_t ck = 2166136261u;
    for (int i = 0; i < 4; i++) {
        ck = fnv1a(ck, &head[i].button, sizeof head[i].button);
        ck = fnv1a(ck, &head[i].stickX, 6); /* stickX, stickY, substickX, substickY, triggerLeft, triggerRight */
        ck = fnv1a(ck, &head[i].err, sizeof head[i].err);
    }
    CK_PART(pads, ck);
    CK_PART(rng, pre_rng);
    /* the RNG state the previous frame's simulation left, read BEFORE fight_reseed replaces it (after the reseed it is a function of seed and
     * frame only and proves nothing) */
    ck = fnv1a(ck, &pre_rng, sizeof pre_rng);
    /* C48: fold scene kind and active simulation rules hash on every lockstep frame. */
    {
        int32_t sk = (int32_t) scene_kind();
        HdnetRules ar;
        const HdnetRules* rp = hdnet_rules_active();
        if (rp != NULL) ar = *rp; else hdnet_rules_default(&ar);
        uint32_t rhash = hdnet_rules_fp(0, &ar);
        ck = fnv1a(ck, &sk, sizeof sk);
        ck = fnv1a(ck, &rhash, sizeof rhash);
        CK_PART(scene, (uint32_t) sk ^ rhash);
    }
    if (in_fight()) {
        /* C48: fold stage ID, deterministic match rules fields, and active item count during fights. */
        int32_t st = (int32_t) Stage_80225194();
        uint8_t mr_kind = (uint8_t) gmVsMelee_StartData.rules.match_kind;
        uint8_t mr_flags = (uint8_t) ((gmVsMelee_StartData.rules.is_stock ? 1u : 0u) |
                                      (gmVsMelee_StartData.rules.is_teams ? 2u : 0u) |
                                      (gmVsMelee_StartData.rules.timer_enabled ? 4u : 0u) |
                                      (gmVsMelee_StartData.rules.friendly_fire ? 8u : 0u) |
                                      (gmVsMelee_StartData.rules.disable_pausing ? 16u : 0u));
        int8_t mr_ifreq = gmVsMelee_StartData.rules.item_freq;
        uint32_t mr_tlim = gmVsMelee_StartData.rules.time_limit;
        uint64_t mr_imask = gmVsMelee_StartData.rules.x20;
        float mr_dmg = gmVsMelee_StartData.rules.x30;
        uint32_t item_count = 0;
        uint32_t item_ck = 2166136261u;
        if (HSD_GObjPLinkHead != NULL) {
            for (HSD_GObj* it = HSD_GObjPLinkHead[HSD_GOBJ_PLINK_ITEM]; it != NULL; it = it->next) {
                item_count++;
                const Item* ip = (const Item*) it->user_data;
                if (ip != NULL) { /* kind, state and position of every item (the list order is the spawn order: the same everywhere) */
                    item_ck = fnv1a(item_ck, &ip->kind, sizeof ip->kind);
                    item_ck = fnv1a(item_ck, &ip->msid, sizeof ip->msid);
                    item_ck = fnv1a(item_ck, &ip->pos, sizeof ip->pos);
                }
            }
        }
        /* the match timer: frames and the seconds the HUD shows */
        uint32_t tm[3] = {gm_GetFrameCount(), gm_8016AEEC(), (uint32_t) gm_8016AEFC()};
        ck = fnv1a(ck, tm, sizeof tm);
        ck = fnv1a(ck, &item_ck, sizeof item_ck);
        CK_PART(clock, fnv1a(2166136261u, tm, sizeof tm));
        CK_PART(items, item_ck);
        CK_PART(n_items, item_count);
        ck = fnv1a(ck, &st, sizeof st);
        ck = fnv1a(ck, &mr_kind, sizeof mr_kind);
        ck = fnv1a(ck, &mr_flags, sizeof mr_flags);
        ck = fnv1a(ck, &mr_ifreq, sizeof mr_ifreq);
        ck = fnv1a(ck, &mr_tlim, sizeof mr_tlim);
        ck = fnv1a(ck, &mr_imask, sizeof mr_imask);
        ck = fnv1a(ck, &mr_dmg, sizeof mr_dmg);
        ck = fnv1a(ck, &item_count, sizeof item_count);
        CK_PART(stage, st);
        CK_PART(rules, (uint32_t) mr_kind * 16777619u ^ (uint32_t) mr_flags << 8 ^ (uint32_t) (uint8_t) mr_ifreq << 16 ^ mr_tlim ^ (uint32_t) mr_imask ^ (uint32_t) (mr_imask >> 32) ^
                           fnv1a(1u, &mr_dmg, sizeof mr_dmg));
    }
    for (int slot = 0; in_fight() && slot < 4; slot++) {
        HSD_GObj* gobj = Player_GetEntity(slot);
        if (gobj == NULL || gobj->classifier != HSD_GOBJ_CLASS_FIGHTER) {
            continue;
        }
        s32 stocks = Player_GetStocks(slot);
        ck = fnv1a(ck, &stocks, sizeof stocks);
        ck_fighter(&ck, gobj);
        /* the secondary fighter of the slot (Nana; Sheik/Zelda's other form), when there is one */
        HSD_GObj* sub = Player_GetEntityAtIndex(slot, 1);
        if (sub != NULL && sub != gobj) {
            ck_fighter(&ck, sub);
        }
#ifndef MELEE_VITA_RELEASE
        {
            const Fighter* fp = GET_FIGHTER(gobj);
            uint32_t one = 2166136261u;
            ck_fighter(&one, gobj);
            CK_PART(fighter[slot], one);
            CK_PART(stocks[slot], stocks);
            if (sub != NULL && sub != gobj) {
                uint32_t two = 2166136261u;
                ck_fighter(&two, sub);
                CK_PART(sub[slot], two);
            }
            uint32_t* w = g_part.raw[slot];
            memcpy(w, &fp->cur_pos, 12);
            memcpy(w + 3, &fp->facing_dir, 4);
            memcpy(w + 4, &fp->dmg.x1830_percent, 4);
            memcpy(w + 5, &fp->self_vel, 12);
            memcpy(w + 8, &fp->x8c_kb_vel, 12);
            memcpy(w + 11, &fp->shield_health, 4);
            memcpy(w + 12, &fp->gr_vel, 4);
            CK_PART(motion[slot], fp->motion_id);
        }
#endif
    }
    return ck;
}

static void fight_reseed(int32_t f) {
    if (f <= 0 || !in_fight()) {
        return;
    }
    uint32_t x = hdnet_seed() ^ ((uint32_t) f * 0x9e3779b9u);
    x ^= x >> 16;
    x *= 0x85ebca6bu;
    x ^= x >> 13;
    x *= 0xc2b2ae35u;
    x ^= x >> 16;
    *HSD_RandSeedPtr = x;
}

void hdnet_game_clear_stall_banner(void);

/* ---- the per-tick hooks --------------------------------------------------------------------------------------------- */
void pc_net_sync(void) {
    static bool in_session;
    if (!hdnet_lockstep()) {
        in_session = false;
        return;
    }
    PadLibData* p = &HSD_PadLibData;
    p->qtype = 2; /* HSD_PadInit resets it; a full queue must drop the NEW sample, never the head this tick reads */
    PADStatus* head = p->qcount > 0 ? pad_head() : unconsume();
    if (head == NULL) {
        head = pad_head();
    }
    HdPad local, out[4];
    uint8_t present[4];
    int local_port = pick_local_pad(head);
    g_phys_buttons = head[local_port].button; /* the quick chat reads the local D-pad here, before the synced pads replace the head */
    to_hd(&local, &head[local_port]);
    bool ok = hdnet_tick_begin(&local, out, present);
    if (ok && hdnet_state() == HDNET_RUNNING) {
        /* Clear any sub-1.5s stall banner immediately once inputs resume. */
        hdnet_game_clear_stall_banner();
    }
    for (int i = 0; i < 4; i++) {
        if (ok && present[i]) {
            from_hd(&head[i], &out[i]);
        } else {
            memset(&head[i], 0, sizeof head[i]);
            head[i].err = PAD_ERR_NO_CONTROLLER;
        }
    }
    if (!ok) {
        net_end_watch(); /* the session ended inside the wait (desync, the link, a leave): report it before the scene loop leaves */
        return;          /* this tick runs neutral and the scene loop leaves */
    }
    if (!g_watch_live || g_watch_match[0] == 0) {
        net_end_watch(); /* arm the end watch (and learn the service's match id) while lockstep runs: the end may come inside a tick */
    }
    int32_t f = hdnet_frame();
    /* the first shared frame of this session (frame 1 from the menus: the lobby's own tick, which began the session, was frame 0) */
    const bool first = !in_session || f <= g_last_frame;
    in_session = true;
    if (first) {
        /* Every console seeded its generator from its own clock at the start of the game (gmmain.c). From here on it is part of the checksum, so it has to be
         * the same one now, not only when the lobby hands over to the character select 30 frames later. */
        *HSD_RandSeedPtr = hdnet_seed();
    }
    uint32_t pre_rng = *HSD_RandSeedPtr;
    g_last_frame = f;
    if (first) {
        g_desync_latched = -1;
    }
    fight_reseed(f);
#ifndef MELEE_VITA_RELEASE
    {
        /* harness: HDNET_TEST_DESYNC_AT=<frame> makes slot 1 diverge on purpose (proves the detector fires in the real game) */
        static int at = -2;
        if (at == -2) {
            at = HDNET_DEVENV("HDNET_TEST_DESYNC_AT") != NULL ? atoi(HDNET_DEVENV("HDNET_TEST_DESYNC_AT")) : -1;
        }
        if (at >= 0 && f == at && hdnet_my_slot() == 1) {
            *HSD_RandSeedPtr ^= 1;
        }
        /* HDNET_TEST_LEAVE_AT=<frame>: slot 0 leaves the match there (the others must play on) */
        static int leave_at = -2;
        if (leave_at == -2) {
            leave_at = HDNET_DEVENV("HDNET_TEST_LEAVE_AT") != NULL ? atoi(HDNET_DEVENV("HDNET_TEST_LEAVE_AT")) : -1;
        }
        if (leave_at >= 0 && f == leave_at && hdnet_my_slot() == 0) {
            hdnet_leave();
            return;
        }
    }
#endif
#ifndef MELEE_VITA_RELEASE
    memset(&g_part, 0, sizeof g_part);
    g_part.frame = f;
#endif
    g_last_ck = frame_checksum(head, pre_rng);
#ifndef MELEE_VITA_RELEASE
    g_part.ck = g_last_ck;
    g_parts[(uint32_t) f % CK_RING] = g_part;
#endif
    hdnet_tick_checksum(f, g_last_ck);
}

/* Online (service) matches: tell the service how the game ended, once per match id. The fields the service compares are all deterministic (every console
 * simulated the same frames): winner by stocks, placements by stocks, the last frame checksum. Characters and the stage go through hdnet_ids.h (the game's
 * CharacterKind / StKind are the service's ids; anything that is not a playable fighter or a real stage reports -1). */
_Static_assert(CKind_Captain == 0 && CKind_Fox == 2 && CKind_Mario == 8 && CKind_Ganon == 25 && CKind_Playable_Count == HDNET_EXT_CHARS, "character ids moved");
_Static_assert(St_Kind_Izumi == 2 && St_Kind_PStadium == 3 && St_Kind_Story == 8 && St_Kind_OldPupupu == 28 && St_Kind_Battle == 31 && St_Kind_Last == 32, "stage ids moved");
static int g_tdone;   /* harness: games of the multi-game run that are over */
static char g_reported_match_id[24];

/* B10: report authoritative MatchEnd after the deciding scene (VS or Sudden Death).
 * A finished game is always result 0 (a true draw: winner -1); 3 is the service's own "agreed draw / replay" and is never sent; a lost link is 4
 * (net_end_watch below). */
void hdnet_game_report_match_end(const MatchEnd* vs_end, const MatchEnd* sd_end) {
    const char* id = hdsvc_match_id();
    if (vs_end == NULL || id[0] == 0 || strcmp(id, g_reported_match_id) == 0 ||
        hdnet_hub_mode() != HDNET_LINK_ONLINE || hdnet_hub_engine_slot() < 0 || hdnet_hub_engine_slot() >= 4) {
        return;
    }
    int n = hdnet_player_count();
    if (n < 2 || n > 4) {
        return;
    }
    HdnetMatchResult r;
    memset(&r, 0, sizeof r);
    for (int i = 0; i < 4; i++) {
        r.placements[i] = -1;
        r.chars[i] = -1;
    }
    const MatchEnd* dec = sd_end != NULL ? sd_end : vs_end;
    int winner = -1;
    if (!gm_WasMatchCanceled(dec->outcome)) {
        if (dec->n_winners == 1 && dec->winners[0] < (u8) n) {
            winner = (int) dec->winners[0];
        } else {
            int win_count = 0, win_slot = -1;
            for (int i = 0; i < n; i++) {
                if (vs_end->player_standings[i].pkind != Gm_PKind_NA &&
                    vs_end->player_standings[i].is_big_loser == 0) {
                    win_count++;
                    win_slot = i;
                }
            }
            if (win_count == 1) winner = win_slot;
        }
    }
    for (int i = 0; i < n; i++) {
        int st = (sd_end != NULL) ? (int) sd_end->player_standings[i].stocks : (int) vs_end->player_standings[i].stocks;
        if (st < 0) st = 0;
        r.stocks[i] = st;
        int ck_id = hdnet_ext_char((int) vs_end->player_standings[i].ckind);
        if (ck_id < 0) ck_id = hdnet_ext_char((int) Player_GetPlayerCharacter(i));
        r.chars[i] = ck_id;
    }
    r.result = HDNET_RESULT_NORMAL; /* winner -1 for an unresolved true draw; a lost link is 4 (net_end_watch), never 3 */
    r.winner = winner;
    for (int k = 0; k < n; k++) {
        int pick = -1;
        for (int i = 0; i < n; i++) {
            int used = 0;
            for (int q = 0; q < k; q++) used |= r.placements[q] == i;
            if (used) continue;
            if (pick < 0) { pick = i; continue; }
            int rank_i = (int) vs_end->player_standings[i].is_big_loser;
            int rank_p = (int) vs_end->player_standings[pick].is_big_loser;
            if (rank_i < rank_p || (rank_i == rank_p && r.stocks[i] > r.stocks[pick])) {
                pick = i;
            }
        }
        r.placements[k] = pick;
    }
    int ext_stage = hdnet_ext_stage((int) Stage_80225194());
    if (ext_stage < 0) ext_stage = hdnet_ext_stage((int) gmVsMelee_StartData.rules.stkind);
    r.stage = ext_stage;
    r.frames = hdnet_frame();
    r.checksum = g_last_ck;
    char body[512];
    int jn_ = (int) hdnet_hub_result_json(&r, body, sizeof body);
    if (jn_ > 0 && hdsvc_report_result(body)) {
        snprintf(g_reported_match_id, sizeof g_reported_match_id, "%s", id);
        pc_log_line("hdnet: result of match %s sent (winner %d, sd %d)", id, r.winner, sd_end != NULL ? 1 : 0);
    }
}

/* ---- abnormal ends of an online match (BL4 / BL5): what this console tells the service ---------------------------------------------------------
 * The service's result table (melee-online-server src/core/matches.js): 0 normal, 2 desync, 3 agreed draw / link replay (never sent here), 4 connection
 * lost, 5 the player conceded. When lockstep of an online match ends WITHOUT the game's own result (hdnet_game_report_match_end / report_match):
 *   desync (detected here or told by the peer's BYE)     -> 2, plus a problem report (hdnet_report_json) when one can go
 *   the link timed out, the peer left / vanished, the player gave up waiting in the stall banner (B / START after 3 s)   -> 4
 *   this player left on purpose WITHOUT a forfeit confirm (CSS B, the hub's back)   -> nothing (the room leave sends "{}"; the service settles it)
 * A deliberate concede is hdnet_game_concede() (5 + leave with forfeit:true), called only from a confirmed UI action. */
static bool g_left_on_stall;        /* the player gave up on a silent peer (stall banner): a lost link, not a concede */

static bool online_reportable(const char* id) {
    return id != NULL && id[0] != 0 && strcmp(id, g_reported_match_id) != 0 && hdnet_hub_mode() == HDNET_LINK_ONLINE &&
           hdnet_hub_engine_slot() >= 0 && hdnet_hub_engine_slot() < 4 && (g_watch_match[0] == 0 || strcmp(id, g_watch_match) == 0);
}

static bool report_abnormal(int code) {
    const char* id = hdsvc_match_id();
    if (!online_reportable(id)) {
        return false;
    }
    int n = hdnet_player_count();
    if (n < 2 || n > 4) {
        return false;
    }
    HdnetMatchResult r;
    memset(&r, 0, sizeof r);
    bool fight = in_fight();
    for (int i = 0; i < 4; i++) {
        r.placements[i] = i < n ? i : -1;   /* not a ranking: the service only needs every slot once */
        r.stocks[i] = (fight && i < n) ? Player_GetStocks(i) : 0;
        if (r.stocks[i] < 0) r.stocks[i] = 0;
        r.chars[i] = i < n ? hdnet_ext_char((int) Player_GetPlayerCharacter(i)) : -1;
    }
    r.result = code;
    r.winner = -1;
    r.stage = fight ? hdnet_ext_stage((int) Stage_80225194()) : -1;
    r.frames = g_last_frame > 0 ? g_last_frame : 0;
    r.checksum = g_last_ck;
    char body[512];
    int jn = (int) hdnet_hub_result_json(&r, body, sizeof body);
    if (jn > 0 && hdsvc_report_result(body)) {
        snprintf(g_reported_match_id, sizeof g_reported_match_id, "%s", id);
        pc_log_line("hdnet: result %d of match %s sent (the match did not finish)", code, id);
        return true;
    }
    return false;
}

static void report_desync_problem(void) {
    if (hdnet_hub_mode() != HDNET_LINK_ONLINE) {
        return; /* only for service matches: the account and the report endpoint belong to them */
    }
    static char rep[2048];
    size_t n = hdnet_report_json(rep, sizeof rep);
    if (n == 0) {
        return;
    }
    char conn[96];
    snprintf(conn, sizeof conn, "desync frame %d, path %d, players %d", (int) g_desync_latched, hdnet_hub_path_kind(), hdnet_player_count());
    int rc = hdsvc_report_problem("automatic: netplay desync (frame checksums disagreed)", rep, conn);
    pc_log_line("hdnet: desync report %s", rc == 0 ? "sent" : "not possible now");
}

/* Called every frame (pc_net_poll), at every tick that ended the session, and by the hub before it tears a session down. */
static void net_end_watch(void) {
    if (hdnet_lockstep()) {
        if (!g_watch_live) {
            g_watch_live = true;
            g_left_on_stall = false;
            g_watch_match[0] = 0;
        }
        if (g_watch_match[0] == 0 && hdnet_hub_mode() == HDNET_LINK_ONLINE && hdsvc_match_id()[0] != 0) {
            snprintf(g_watch_match, sizeof g_watch_match, "%s", hdsvc_match_id());
        }
        return;
    }
    if (!g_watch_live || hdnet_state() != HDNET_ENDED) {
        return;
    }
    g_watch_live = false;
    int why = hdnet_end_reason();
    if (why == HDNET_END_DESYNC) {
        if (g_desync_latched < 0) g_desync_latched = hdnet_desync_frame() >= 0 ? hdnet_desync_frame() : g_last_frame;
        report_abnormal(HDNET_RESULT_DESYNC);
        report_desync_problem();
    } else if (why == HDNET_END_CANCELLED) {
        if (g_left_on_stall) report_abnormal(HDNET_RESULT_LOST);
    } else if (why != HDNET_END_NONE) {
        report_abnormal(HDNET_RESULT_LOST); /* timeout, the other player left or vanished, an incompatible peer */
    }
    g_watch_match[0] = 0;
}

/* the hub calls this before hdnet_shutdown (hdnet_hub_stop / hdnet_hub_end_game): the ended session's verdict must go out before the room is left */
void hdnet_game_session_closing(void) {
    net_end_watch();
}

void hdnet_game_concede(void) {
    if (hdnet_lockstep() && hdnet_hub_mode() == HDNET_LINK_ONLINE) {
        report_abnormal(HDNET_RESULT_CONCEDE);   /* 409 "match_not_started" for a pending match is fine: then only the leave counts */
        g_watch_live = false;                   /* this end is the concede, not a lost link */
    } else if (g_watch_live || hdsvc_match_id()[0] != 0) {
        report_abnormal(HDNET_RESULT_CONCEDE);
        g_watch_live = false;
    }
    pc_log_line("hdnet: the player conceded (forfeit)");
    hdsvc_room_forfeit();
}

static void report_match(void) {
    const char* id = hdsvc_match_id();
    if (id[0] == 0 || strcmp(id, g_reported_match_id) == 0 || hdnet_hub_mode() != HDNET_LINK_ONLINE || hdnet_hub_engine_slot() < 0 || hdnet_hub_engine_slot() >= 4) {
        if (HDNET_DEVENV("HDNET_TEST_REPORT_AT") != NULL) {
            pc_log_line("hdnet: result not sent (match id '%s', mode %d, engine slot %d)", id, hdnet_hub_mode(), hdnet_hub_engine_slot());
        }
        return;
    }
    HdnetMatchResult r;
    memset(&r, 0, sizeof r);
    int n = hdnet_player_count();
    if (n < 2 || n > 4) {
        return;
    }
    int best = -1, bestStocks = -1, tie = 0;
    for (int i = 0; i < 4; i++) {
        r.placements[i] = -1;
        r.stocks[i] = i < n ? Player_GetStocks(i) : 0;
        r.chars[i] = i < n ? hdnet_ext_char((int) Player_GetPlayerCharacter(i)) : -1;
    }
    if (HDNET_DEVENV("HDNET_TEST_WINNERS") != NULL) {   /* harness: the winner of game g_tdone + 1 is named (see the multi-game harness); the same on every console */
        const char* q = HDNET_DEVENV("HDNET_TEST_WINNERS");
        for (int k = 0; k < g_tdone && q != NULL; k++) { q = strchr(q, ','); if (q != NULL) q++; }
        if (q != NULL && *q >= '0' && *q < '0' + n) for (int i = 0; i < n; i++) r.stocks[i] = i == *q - '0' ? 3 : 1;
    }
    for (int i = 0; i < n; i++) {
        if (r.stocks[i] > bestStocks) {
            best = i; bestStocks = r.stocks[i]; tie = 0;
        } else if (r.stocks[i] == bestStocks) {
            tie = 1;
        }
    }
    /* B10: if GS_VS ended tied (proceeding to Sudden Death), wait for Sudden Death instead of reporting early! */
    if (tie && scene_kind() == GS_VS && HDNET_DEVENV("HDNET_TEST_REPORT_AT") == NULL) {
        return;
    }
    r.result = HDNET_RESULT_NORMAL; /* winner -1 for a true draw; a lost link is 4 (net_end_watch), never 3 */
    r.winner = tie ? -1 : best;
    for (int k = 0; k < n; k++) { /* placements: stocks descending, ties by slot */
        int pick = -1;
        for (int i = 0; i < n; i++) {
            int used = 0;
            for (int q = 0; q < k; q++) used |= r.placements[q] == i;
            if (!used && (pick < 0 || r.stocks[i] > r.stocks[pick])) pick = i;
        }
        r.placements[k] = pick;
    }
    r.stage = hdnet_ext_stage((int) Stage_80225194());
    r.frames = hdnet_frame();
    r.checksum = g_last_ck;
    char body[512];
    int jn_ = (int) hdnet_hub_result_json(&r, body, sizeof body);
    if (jn_ <= 0 && HDNET_DEVENV("HDNET_TEST_REPORT_AT") != NULL) pc_log_line("hdnet: result json failed (%d)", jn_);
    if (jn_ > 0 && hdsvc_report_result(body)) {
        snprintf(g_reported_match_id, sizeof g_reported_match_id, "%s", id);
        pc_log_line("hdnet: result of match %s sent (winner %d)", id, r.winner);
    }
}

bool pc_net_after_tick(bool scene_ending) {
    static int extra;
    service_pump();
    /* GM_ONLINE reports via hdnet_game_report_match_end() once the deciding scene (VS or Sudden Death) finishes. */
    if (scene_ending && hdnet_lockstep() && in_fight() && gm_GetCurrentGameMode() != GM_ONLINE) {
        report_match();
    }
    {
        static int test_at = -2;
        if (test_at == -2) {
            test_at = HDNET_DEVENV("HDNET_TEST_REPORT_AT") != NULL ? atoi(HDNET_DEVENV("HDNET_TEST_REPORT_AT")) : -1; /* harness: send the result at this frame */
        }
        if (test_at >= 0 && hdnet_lockstep() && hdnet_frame() == test_at) {
            report_match();
            if (HDNET_DEVENV("HDNET_TEST_ONLINE") != NULL) hdnet_test_next_game();   /* the multi-game harness: the next game of the room / set starts here */
        }
    }
    if (!hdnet_lockstep()) {
        extra = 0;
        return false;
    }
    bool again = hdnet_tick_end();
    if (again && !scene_ending && extra < 3) {
        extra++;
        pc_net_sync(); /* prepare the extra tick the loop is about to run */
        return true;
    }
    extra = 0;
    return false;
}

bool pc_net_scene_hold(void) {
    return hdnet_scene_hold();
}

/* ---- queries --------------------------------------------------------------------------------------------------------- */
bool pc_net_active(void) {
    return hdnet_lockstep();
}

bool pc_net_deterministic(void) {
    HdnetState s = hdnet_state();
#ifdef MELEE_HOST32
    static int test = -1; /* the host's heap-fill test runs a match on the network's rules (tools/simhash) */
    if (test < 0) test = getenv("MELEE_TEST_DETERMINISTIC") != NULL;
    if (test) return true;
#endif
    return s == HDNET_READY || s == HDNET_RUNNING || s == HDNET_RECONNECTING;
}

/* offline: the fixed behaviour; online: only when every console in the match has it (decided before the first tick) */
bool melee_game_fixes(void) {
    return !pc_net_deterministic() || hdnet_fixes_level() >= 1;
}

int pc_net_local_player(void) {
    int s = hdnet_my_slot();
    return s >= 0 && s < 4 ? s : 0;
}

int32_t pc_net_frame(void) {
    return hdnet_frame();
}

uint32_t pc_net_seed(void) {
    return hdnet_seed();
}

/* ---- quick chat (D-pad phrases in the lobby, the CSS and the results; the banner is ifnetchat.c) ---------------------------------------------------------
 * The same rules as melee-pc's net_chat.c: two D-pad presses (a group, then a phrase), one phrase every 2 s each way, shown for 6 s. The phrase goes over
 * hdnet's reliable chat channel (hdnet_chat_phrase), arrives through the on_chat callback, and the game draws it with ifNetChat_Update() from the frame
 * boundary (hdnet_chat_frame, called by VIWaitForRetrace: it never touches the simulation). */
extern void ifNetChat_Update(bool eligible);
static const char* const k_phrases[PC_NET_CHAT_COUNT] = {"Hello", "Good luck", "Have fun", "Ready",
    "Good game", "Well played", "Nice combo", "That was close", "One more", "Last game",
    "Need a moment", "Thanks for waiting", "Thanks for playing", "See you", "Sorry", "No problem"};
static const char* const k_choices[4] = {"UP Hello  RIGHT Good luck  DOWN Have fun  LEFT Ready",
    "UP Good game  RIGHT Well played  DOWN Nice combo  LEFT That was close",
    "UP One more  RIGHT Last game  DOWN Need a moment  LEFT Thanks for waiting",
    "UP Thanks for playing  RIGHT See you  DOWN Sorry  LEFT No problem"};
static struct {
    uint16_t buttons;
    int group;
    bool eligible, sent, received;
    uint64_t selected_at, sent_at, received_at, show_until;
    char line[96];
} g_chat = { .group = -1 };

static struct {
    bool active;
    int peer_slot;
    int stalled_ms;
    uint16_t prev_btn;
    int cancel_hold_ms;
    int last_draw_ms;
    char banner[96];
} g_reconn = { .peer_slot = -1 };

void hdnet_game_clear_stall_banner(void) {
    if (g_reconn.active) {
        g_reconn.active = false;
        g_reconn.peer_slot = -1;
        g_reconn.stalled_ms = 0;
        g_reconn.cancel_hold_ms = 0;
        g_reconn.last_draw_ms = 0;
        g_reconn.banner[0] = 0;
    }
}

int hdnet_game_slot_present(int slot) {
    return hdnet_slot_active(slot);
}

bool hdnet_game_stall_can_leave(void) {
    return g_reconn.active && g_reconn.stalled_ms >= 3000;
}

static uint64_t chat_now_ms(void) { return hdnet_now_us() / 1000u; }

void pc_net_chat_reset(void) {
    memset(&g_chat, 0, sizeof g_chat);
    g_chat.group = -1;
    memset(&g_reconn, 0, sizeof g_reconn);
    g_reconn.peer_slot = -1;
}
const char* pc_net_chat_phrase(unsigned id) { return id < PC_NET_CHAT_COUNT ? k_phrases[id] : NULL; }
const char* pc_net_chat_line(void) { return (g_reconn.active && g_reconn.banner[0]) ? g_reconn.banner : g_chat.line; }
const char* hdnet_game_reconnect_banner(void) { return (g_reconn.active && g_reconn.banner[0]) ? g_reconn.banner : ""; }
int hdnet_game_player_count(void) { return hdnet_player_count(); }
const char* pc_net_chat_prompt(void) {
    if (g_reconn.active) {
        return g_reconn.stalled_ms >= 3000 ? "PRESS B OR START TO LEAVE" : "WAITING FOR CONNECTION...";
    }
    if (!g_chat.eligible) return "";
    return g_chat.group < 0 ? "CHAT: D-PAD twice  UP Greetings  RIGHT GG  DOWN Set  LEFT Thanks" : k_choices[g_chat.group];
}
bool pc_net_chat_available(void) {
    int k = scene_kind();
    static int any = -1;
    if (any < 0) any = HDNET_DEVENV("HDNET_TEST_CHAT_ANY") != NULL;   /* harness: chat in the fight scene too, so a scripted fight can show the banner */
    return hdnet_lockstep() && (any || k == GS_CSS || k == GS_RESULTS || k == GS_ONLINE_LOBBY);
}
static bool sis_safe_name_char(unsigned char c) {
    return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
           c == ' ' || c == '-' || c == '.' || c == '_' || c == '#';
}

static bool sanitize_player_name(char* dst, size_t cap, const char* src) {
    if (dst == NULL || cap == 0) return false;
    dst[0] = '\0';
    if (src == NULL || src[0] == '\0') return false;
    size_t w = 0;
    for (const unsigned char* p = (const unsigned char*) src; *p != '\0' && w + 1 < cap; ++p) {
        if (sis_safe_name_char(*p)) {
            if (*p == ' ' && w == 0) continue;
            dst[w++] = (char) *p;
        }
    }
    while (w > 0 && dst[w - 1] == ' ') --w;
    dst[w] = '\0';
    if (w == 0) return false;
    if (oc_text_filter != NULL && oc_text_filter(dst) != 0) {
        dst[0] = '\0';
        return false;
    }
    return true;
}

/* the name of the player in an hdnet slot: hdnet peer info, else the service's room name, else local account, else a plain word */
const char* hdnet_game_player_name(int from, char* buf, size_t cap) {
    HdnetPeerInfo pi;
    if (from >= 0 && hdnet_peer_info(from, &pi) && sanitize_player_name(buf, cap, pi.name)) {
        return buf;
    }
    int srv = hdnet_hub_server_slot(from);
    const OcRoomView* rv = oc_room();
    for (int i = 0; srv >= 0 && i < rv->member_count; i++) {
        if (rv->members[i].slot == srv && sanitize_player_name(buf, cap, rv->members[i].name)) {
            return buf;
        }
    }
    if (from == hdnet_my_slot() && sanitize_player_name(buf, cap, oc_account()->name)) {
        return buf;
    }
    snprintf(buf, cap, "P%d", from >= 0 ? from + 1 : 1);
    return buf;
}
static const char* chat_name(int from, char* buf, size_t cap) {
    return hdnet_game_player_name(from, buf, cap);
}
static void chat_show(int from, unsigned id, bool remote, uint64_t now) {
    char nm[32];
    snprintf(g_chat.line, sizeof g_chat.line, "%s: %s", remote ? chat_name(from, nm, sizeof nm) : "You", k_phrases[id]);
    g_chat.show_until = now + 6000;
    pc_log_line("hdnet chat: %s", g_chat.line);
}
static void on_chat_cb(int from, int phrase, const char* text, void* ud) {
    (void) text; (void) ud;
    uint64_t now = chat_now_ms();
    if (phrase < 0 || phrase >= PC_NET_CHAT_COUNT || !g_chat.eligible) return;
    if (g_chat.received && now - g_chat.received_at < 2000) return;
    g_chat.received = true;
    g_chat.received_at = now;
    chat_show(from, (unsigned) phrase, true, now);
}
extern int np_vita_wifi_grace_left_ms(void) __attribute__((weak)); /* vlink_vita.cpp; not in host builds */

static void format_reconnect_banner(void) {
    char nm[32];
    int wifi_ms = np_vita_wifi_grace_left_ms != NULL ? np_vita_wifi_grace_left_ms() : -1;
    if (wifi_ms >= 0) { /* it is this console that is cut off */
        snprintf(g_reconn.banner, sizeof g_reconn.banner, "YOUR WI-FI DROPPED - RECONNECTING... (%ds)", (wifi_ms + 999) / 1000);
        return;
    }
    /* how long the wait can last: the start of a match 20 s (hdnet_begin); in it 25 s online (the transport's limit), else 30 s */
    int limit = hdnet_state() == HDNET_READY ? 20000 : hdnet_hub_mode() == HDNET_LINK_ONLINE ? 25000 : 30000;
    int rem = (limit - g_reconn.stalled_ms + 999) / 1000;
    if (rem < 0) rem = 0;
    if (g_reconn.peer_slot >= 0) hdnet_game_player_name(g_reconn.peer_slot, nm, sizeof nm);
    else snprintf(nm, sizeof nm, "%s", hdnet_player_count() > 2 ? "THE OTHER PLAYERS" : "THE OTHER PLAYER");
    if (g_reconn.stalled_ms >= 1000) snprintf(g_reconn.banner, sizeof g_reconn.banner, "WAITING FOR %s... (%ds)", nm, rem);
    else snprintf(g_reconn.banner, sizeof g_reconn.banner, "WAITING FOR %s...", nm);
}
static void on_event_cb(int ev, int arg, void* ud) {
    (void) ud;
    char nm[32];
    switch (ev) {
    case HDNET_EV_RECONNECTING:
        g_reconn.active = true;
        g_reconn.peer_slot = arg;
        g_reconn.stalled_ms = 0;
        format_reconnect_banner();
        pc_log_line("hdnet event: %s", g_reconn.banner);
        break;
    case HDNET_EV_RECONNECTED:
        hdnet_game_clear_stall_banner();
        hdnet_game_player_name(arg, nm, sizeof nm);
        pc_log_line("hdnet event: reconnected to %s", nm);
        if (g_chat.eligible) {
            snprintf(g_chat.line, sizeof g_chat.line, "RECONNECTED TO %s", nm);
            g_chat.show_until = chat_now_ms() + 2500;
        }
        break;
    case HDNET_EV_STATE:
        if (arg == HDNET_ENDED || arg == HDNET_IDLE) {
            hdnet_game_clear_stall_banner();
        } else if (arg == HDNET_RECONNECTING && !g_reconn.active) {
            g_reconn.active = true;
            format_reconnect_banner();
        }
        break;
    case HDNET_EV_DESYNC:
        g_desync_latched = arg;
        pc_log_line("hdnet event: desync at frame %d", arg);
#ifndef MELEE_VITA_RELEASE
        ck_parts_print(arg);
#endif
        break;
    default:
        break;
    }
}
static void on_stall_cb(int stalled_ms, void* ud) {
    (void) ud;
    if (stalled_ms < 200) {
        g_reconn.cancel_hold_ms = 0;
        g_reconn.last_draw_ms = 0;
    }
    g_reconn.stalled_ms = stalled_ms;

    /* B11: poll local pad during stalls so player can press B / START cleanly after 3 s to Leave. */
    {
        PADStatus pads[PAD_MAX_CONTROLLERS];
        memset(pads, 0, sizeof pads);
        PADRead(pads);
        int local_port = pick_local_pad(pads);
        uint16_t btn = pads[local_port].button;
        if (stalled_ms < 500) {
            g_reconn.prev_btn = btn;
            g_reconn.cancel_hold_ms = 0;
        } else {
            uint16_t pressed = (uint16_t) (btn & ~g_reconn.prev_btn);
            g_reconn.prev_btn = btn;
            if (stalled_ms >= 3000) {
                bool leave_now = (pressed & (PAD_BUTTON_B | PAD_BUTTON_START)) != 0;
                if (!leave_now && (btn & (PAD_BUTTON_B | PAD_BUTTON_START)) != 0) {
                    g_reconn.cancel_hold_ms += 16;
                    if (g_reconn.cancel_hold_ms >= 1000) leave_now = true;
                } else if (!leave_now) {
                    g_reconn.cancel_hold_ms = 0;
                }
                if (leave_now) {
                    pc_log_line("hdnet: user left stalled session via B/START at %d ms", stalled_ms);
                    g_left_on_stall = true;   /* the other side stopped answering: report a lost link (4), never a concede */
                    hdnet_leave();
                    net_end_watch();
                    return;
                }
            }
        }
    }

    if (stalled_ms >= 500 || g_reconn.active || hdnet_state() == HDNET_RECONNECTING) {
        g_reconn.active = true;
        format_reconnect_banner();
        /* B11: re-present the scene with the live Reconnecting / Stall banner every ~100 ms so the
         * player sees the live countdown & leave hint instead of a frozen picture. */
        if (gm_804D6720 != NULL && HSD_GObjGXLinkHead != NULL && HSD_VIGetNbXFB() >= 2 &&
            (g_reconn.last_draw_ms == 0 || stalled_ms - g_reconn.last_draw_ms >= 100)) {
            g_reconn.last_draw_ms = stalled_ms;
            if (in_fight()) {
                if (ifNet_RefreshBanner != NULL) ifNet_RefreshBanner();
            } else {
                ifNetChat_Update(true);
            }
            u32 saved_rng = *HSD_RandSeedPtr;
            GXInvalidateVtxCache();
            GXInvalidateTexAll();
            HSD_TObjCacheInvalidate();
            HSD_StartRender(HSD_RP_SCREEN);
            if (melee_skin_begin_frame != NULL) melee_skin_begin_frame();
            HSD_GObj_80390FC0();
            if (melee_skin_end_frame != NULL) melee_skin_end_frame();
            HSD_Init_803755A8();
            HSD_VICopyXFBAsync(HSD_RP_SCREEN);
            *HSD_RandSeedPtr = saved_rng;
        }
    }
}
void pc_net_chat_receive(const void* payload, size_t length) { (void) payload; (void) length; }   /* hdnet's own chat channel replaces the reliable-message type */
void pc_net_chat_poll(uint16_t buttons, bool eligible, uint64_t now) {
    uint16_t held = buttons & 15, pressed = held & ~g_chat.buttons;
    g_chat.buttons = held;
    if (g_chat.line[0] && now >= g_chat.show_until) g_chat.line[0] = 0;
    g_chat.eligible = eligible && hdnet_lockstep();
    if (!g_chat.eligible) { g_chat.group = -1; return; }
    if (g_chat.group >= 0 && now - g_chat.selected_at >= 3000) g_chat.group = -1;
    if (!pressed) return;
    if ((held & (held - 1)) != 0) { g_chat.group = -1; return; }   /* no diagonal chords */
    int direction = pressed == 8 ? 0 : pressed == 2 ? 1 : pressed == 4 ? 2 : 3;
    if (g_chat.group < 0) { g_chat.group = direction; g_chat.selected_at = now; return; }
    unsigned id = (unsigned) (g_chat.group * 4 + direction);
    g_chat.group = -1;
    if (g_chat.sent && now - g_chat.sent_at < 2000) return;
    if (hdnet_chat_phrase((int) id) == 0) { g_chat.sent = true; g_chat.sent_at = now; chat_show(hdnet_my_slot(), id, false, now); }
}
/* harness: HDNET_TEST_CHAT=<frame>:<phrase> makes this console send that phrase at that net frame (a scripted D-pad press); MELEE_NETCHAT_DEMO still shows ifnetchat's fixed demo line */
static void test_chat(void) {
    static int at = -2, id = 0;
    if (at == -2) {
        const char* e = HDNET_DEVENV("HDNET_TEST_CHAT");
        at = e != NULL ? atoi(e) : -1;
        if (e != NULL && strchr(e, ':') != NULL) id = atoi(strchr(e, ':') + 1);
    }
    if (at >= 0 && hdnet_lockstep() && hdnet_frame() == at && (HDNET_DEVENV("HDNET_TEST_CHAT_ALL") != NULL || hdnet_my_slot() == 0)) {
        if (hdnet_chat_phrase(id) == 0) chat_show(hdnet_my_slot(), (unsigned) id, false, chat_now_ms());
        at = -1;
    }
}
/* once per frame from the frame boundary (VIWaitForRetrace) */
void hdnet_chat_frame(void) {
    static bool cb_set;
    if (!cb_set) {
        HdnetCallbacks cb;
        memset(&cb, 0, sizeof cb);
        cb.on_chat = on_chat_cb;
        cb.on_event = on_event_cb;
        cb.on_stall = on_stall_cb;
        hdnet_hub_set_callbacks(&cb);
        cb_set = true;
    }
    if (!hdnet_lockstep() && g_reconn.active) {
        hdnet_game_clear_stall_banner();
    }
    bool avail = pc_net_chat_available();
    test_chat();
    pc_net_chat_poll(avail ? g_phys_buttons : 0, avail, chat_now_ms());
    ifNetChat_Update(avail || (g_reconn.active && !in_fight()));
}

/* The service client (hdsvc) is pumped by the screens' oc_tick() while a menu runs; during the match nobody does, so the netplay hooks do: it learns the
 * match id the service made when the match started, and keeps the result report going until the service answered. */
static void service_pump(void) {
    static int last_state;
    int rs = hdsvc_result_state(NULL, NULL);
    if (rs == 1 || hdsvc_match_active()) {
        hdsvc_pump();
    }
    if (rs != last_state) {
        last_state = rs;
        int fin = 0, chg = 0;
        hdsvc_result_state(&fin, &chg);
        pc_log_line("hdnet: result report state %d (final %d, rating change %d)", rs, fin, chg);
    }
}

void pc_net_poll(void) {
    hdnet_poll();
    net_end_watch();
    {   /* the room's gameplay options end with the match: ENDED after lockstep ran (a stale ENDED of the game before must not undo a fresh launch) */
        static int ran;
        if (hdnet_lockstep()) ran = 1;
        else if (ran && hdnet_state() == HDNET_ENDED) { ran = 0; hdnet_hub_rules_release(); }
    }
    service_pump();
}

void pc_net_disconnect(void) {
    net_end_watch();
    hdnet_leave();
    hdnet_hub_rules_release();
}

int pc_net_peer_status(void) {
    if (hdnet_state() != HDNET_ENDED) {
        return PC_NET_PEER_OK;
    }
    int r = hdnet_end_reason();
    return r >= HDNET_END_LEFT && r <= HDNET_END_RESUME ? r : PC_NET_PEER_LEFT;
}

void pc_net_peer_status_clear(void) {
    g_desync_latched = -1;
    hdnet_reset();
}

bool pc_net_stats(int* ping_ms, int* delay_frames, unsigned* rollbacks) {
    if (!hdnet_lockstep()) {
        return false;
    }
    HdnetStats s;
    hdnet_stats(&s);
    if (ping_ms) {
        *ping_ms = s.rtt_ms < 0 ? 0 : s.rtt_ms;
    }
    if (delay_frames) {
        *delay_frames = s.delay_frames;
    }
    if (rollbacks) {
        *rollbacks = 0; /* lockstep: nothing is ever rolled back */
    }
    return true;
}

int pc_net_quality(void) {
    HdnetStats s;
    hdnet_stats(&s);
    return s.quality;
}

/* ifnet.c's HUD asks whether the frame checksums disagreed (src/pc/net.c owns this on PC; the Vita build links hdnet instead). BL2: latched the moment
 * the mismatch is found (the session then ENDS at once, so a test of the live state would never be true while the HUD still runs); cleared when the
 * next session's frame 0 runs or the end is acknowledged (pc_net_peer_status_clear). */
bool pc_net_desync(void) {
    if (g_desync_latched < 0 && hdnet_state() == HDNET_ENDED && hdnet_end_reason() == HDNET_END_DESYNC) {
        g_desync_latched = hdnet_desync_frame() >= 0 ? hdnet_desync_frame() : g_last_frame;
    }
    return g_desync_latched >= 0;
}

void pc_net_set_manual_delay(int frames) {
    hdnet_set_manual_delay(frames);
}

int pc_net_get_manual_delay(void) {
    return hdnet_get_manual_delay();
}

void pc_net_set_input_delay(int frames) {
    hdnet_set_manual_delay(frames);
}

uint64_t pc_net_pace_adjust_ns(void) {
    return hdnet_pace_adjust_ns();
}

int32_t pc_net_pace_adjust_signed_us(void) {
    return hdnet_pace_adjust_signed_us();
}

uint64_t pc_net_catch_up_ns(uint64_t late_ns) {
    return late_ns;
}

bool pc_net_send_reliable(uint8_t type, const void* payload, int len) {
    return hdnet_app_send(type, payload, len);
}

int pc_net_recv_reliable(uint8_t* type, void* payload, int max) {
    return hdnet_app_recv(type, payload, max);
}

/* ---- rules that only matter to the rollback engine (none here) -------------------------------------------------------- */
bool pc_net_resim(void) {
    return false;
}

bool pc_net_sfx_on(void) {
    return false;
}

void pc_net_note_io(void) {
}

bool pc_net_pure_load(const char* filename) {
    (void) filename;
    return false;
}

void pc_net_rumble_command(unsigned port, unsigned command) {
    if (port >= PAD_MAX_CONTROLLERS) return;
    if (!hdnet_lockstep()) {
        PADControlMotor((u32) port, (u32) command);
        return;
    }
    if (hdnet_is_spectator()) {
        PADControlMotor((u32) port, PAD_MOTOR_STOP);
        return;
    }
    int local_slot = pc_net_local_player();
    int phys = (g_local_pad_port >= 0 && g_local_pad_port < PAD_MAX_CONTROLLERS) ? g_local_pad_port : 0;
    if ((int) port == local_slot) {
        PADControlMotor((u32) phys, (u32) command);
    } else if ((int) port != phys) {
        PADControlMotor((u32) port, PAD_MOTOR_STOP);
    }
}

void pc_net_render_audit(bool after) {
    (void) after;
}

/* The simulation asks the audio engine whether a voice is still playing; every console's engine answers on its own wall
 * clock. During a session the answer is fixed ("it finished"), as in melee-pc (src/pc/net.h). */
bool pc_net_audio_replay(int32_t* out) {
    (void) out;
    return false;
}

int32_t pc_net_audio_record(int32_t v) {
    return v;
}

bool pc_net_audio_deaf(bool* answer) {
    if (!hdnet_lockstep()) {
        return false;
    }
    *answer = false;
    return true;
}

void pc_net_audio_deaf_note(bool live) {
    (void) live;
}

#ifndef MELEE_VITA_RELEASE
/* ---- host harness / test entry -------------------------------------------------------------------------------------------
 * HDNET_TEST_PLAYERS=<n>   n >= 2 starts a netplay test: the debug VS match (gmvsmode.c) is played by n human ports whose
 *                          pads come from the harness scripts; every player is a separate process on localhost.
 * HDNET_TEST_ROLE=host|join|spec, HDNET_TEST_HOST=ip:port, HDNET_PORT=<local port>, HDNET_DELAY=0|1..6,
 * HDNET_TEST_SEED, HDNET_SIM (link simulator), HDNET_CK_LOG=<file> (per-frame checksums).                                 */
int pc_net_test_players(void) {
    const char* s = HDNET_DEVENV("HDNET_TEST_PLAYERS");
    int n = s != NULL ? atoi(s) : 0;
    return n >= 2 && n <= 4 ? n : 0;
}

/* HDNET_TEST_ONLINE=1: the same test match, started through the SERVICE (a local copy of the server, HDSVC_URL=http://host:port): each process registers
 * (MELEE_ONLINE_DIR = its own account folder), then HDNET_TEST_FLOW=quick (unranked queue) or room (host creates a room and writes its code to
 * HDNET_TEST_ROOMFILE; the others read it and join; HDNET_TEST_ROLE=spec joins as spectator), the room's players start the match through
 * hdnet_hub_launch, and at the end of the fight the result goes to the service (report_match). */
static void test_pump(void) {
    oc_tick();
    hdnet_hub_poll();
    hdnet_sleep_us(2000);
}

/* ---- the multi-game harness: HDNET_TEST_GAMES=<n> plays n games of the same room / set (the result of each goes to the service, then the loser's pick or the
 * host's start press, then the same room is launched again over the kept paths), HDNET_TEST_WINNERS=0,1,0 names the winner of each game (the scripted
 * fight itself always ends alike, so this overrides the stocks both sides report; it is the same on every console) ------------------------------------ */
static int g_tgames = 1;
static const char* g_tflow = "quick";
static int g_tn = 2;
static bool g_trole_host;
static bool g_tspec;
static int g_t_last_key = -1;

#define TWAIT(cond, secs, what)                                                                        \
    do {                                                                                               \
        uint64_t tw0_ = hdnet_now_us();                                                                \
        while (!(cond)) {                                                                              \
            test_pump();                                                                               \
            if (hdnet_now_us() - tw0_ > (uint64_t) (secs) * 1000000ull) {                              \
                pc_log_line("hdnet online test: timeout (%s)", what);                                  \
                return -1;                                                                             \
            }                                                                                          \
        }                                                                                              \
    } while (0)

/* one strike or pick of a ranked set when it is this account's turn (once per state of the set) */
static void test_set_move(void) {
    const OcSet* st = oc_set();
    if (st->state != OC_READY || !st->your_turn || (st->phase != OC_SET_STRIKE && st->phase != OC_SET_PICK)) return;
    int bans = 0;
    for (int i = 0; i < st->pool_n; i++) bans += st->banned[i] ? 1 : 0;
    int key = st->game * 10000 + st->phase * 1000 + st->pool_n * 10 + bans;
    if (key == g_t_last_key) return;
    g_t_last_key = key;
    for (int k = 0; k < st->pool_n; k++) {
        int i = (k + g_tdone) % st->pool_n;
        if (st->banned[i]) continue;
        pc_log_line("hdnet online test: %s stage %d (game %d, pool %d, bans %d)", st->phase == OC_SET_PICK ? "pick" : "strike", st->pool[i], st->game, st->pool_n, bans);
        if (st->phase == OC_SET_PICK) oc_set_pick(st->pool[i]); else oc_set_strike(st->pool[i]);
        return;
    }
}

/* the ranked queue: pairing, the strike, up to the READY phase of the next game */
static int test_ranked_ready(int game) {
    uint64_t t0 = hdnet_now_us();
    for (;;) {
        test_pump();
        test_set_move();
        const OcSet* st = oc_set();
        if (st->state == OC_READY && st->phase == OC_SET_READY && st->game == game && st->stage >= 0) return 0;
        if (st->state == OC_READY && st->phase == OC_SET_DONE) return 1;
        if (hdnet_now_us() - t0 > 150000000ull) { pc_log_line("hdnet online test: timeout (ranked set, phase %d game %d)", st->phase, st->game); return -1; }
    }
}

static int online_test_launch(int what) {
    int rc = hdnet_hub_launch(what, oc_room()->code);
    if (rc != 0) {
        pc_log_line("hdnet online test: launch failed (%d) %s", rc, hdnet_hub_why());
        return -1;
    }
    hdsvc_start_consume();
    hdsvc_game_begin();
    uint64_t t0 = hdnet_now_us();
    while (hdnet_hub_state() != HDNET_HUB_RUNNING) {
        test_pump();
        if (hdnet_hub_state() == HDNET_HUB_FAILED || hdnet_now_us() - t0 > 120000000ull) {
            pc_log_line("hdnet online test: match did not start (%s)", hdnet_hub_why());
            return -1;
        }
    }
    if (!g_tspec) {   /* the service starts its match record once every player confirmed the links: the id is needed before the fight so its result can go out at any frame */
        static char prev_id[24];
        TWAIT(hdsvc_match_id()[0] != 0 && strcmp(hdsvc_match_id(), prev_id) != 0, 30, "this game's match id");
        snprintf(prev_id, sizeof prev_id, "%s", hdsvc_match_id());
    }
    *HSD_RandSeedPtr = hdnet_seed();
    pc_log_line("hdnet online test: lockstep running via service, slot %d, seed %08x, path %d, game %d", hdnet_my_slot(), hdnet_seed(), hdnet_hub_path_kind(), g_tdone + 1);
    return 0;
}

/* Called at the end of a game's scripted fight (the result was just reported): the next game of the room / set, all blocking, so both consoles stand at the same
 * tick when the next lockstep session begins. */
int hdnet_test_next_game(void) {
    g_tdone++;
    if (g_tdone >= g_tgames) return 0;
    char lastid[24];
    int fin = 0, chg = 0;
    if (!g_tspec) TWAIT(hdsvc_match_id()[0] != 0, 30, "the match id");
    snprintf(lastid, sizeof lastid, "%s", hdsvc_match_id());
    if (!g_tspec) report_match();   /* the id can arrive after the scripted report frame; send it now (once per id) */
    if (!g_tspec) TWAIT(hdsvc_result_state(&fin, &chg) == 2 && fin, 60, "the game's result settled");
    pc_log_line("hdnet online test: game %d settled (rating change %d)", g_tdone, chg);
    pc_log_line("hdnet online test: next game: room %s you_host %d starting %d spec %d", oc_room()->code, (int) oc_room()->you_host, (int) oc_room()->starting, (int) g_tspec);
    int what = HDNET_LAUNCH_ROOM;
    if (strcmp(g_tflow, "ranked") == 0) {
        what = HDNET_LAUNCH_RANKED;
        int r = test_ranked_ready(g_tdone + 1);
        if (r != 0) { if (r > 0) pc_log_line("hdnet online test: the set is over after game %d (%d - %d)", g_tdone, oc_set()->wins[0], oc_set()->wins[1]); return r; }
    } else if (strcmp(g_tflow, "room") == 0 || strcmp(g_tflow, "call") == 0 ? oc_room()->you_host && !g_tspec : (oc_room()->you_host && !g_tspec)) {
        oc_room_start();
        { uint64_t t0_ = hdnet_now_us(); while (hdnet_now_us() - t0_ < 2500000ull) test_pump(); }   /* the START line must reach the service before the host blocks in its own launch */
    } else {
        TWAIT(oc_room()->starting, 90, "start signal of the next game");
    }
    if (online_test_launch(what) != 0) return -1;
    if (g_tspec) return 0;
    TWAIT(hdsvc_match_id()[0] && strcmp(hdsvc_match_id(), lastid) != 0, 30, "the next game's match id");
    pc_log_line("hdnet online test: game %d has match %s", g_tdone + 1, hdsvc_match_id());
    return 0;
}

static int online_test_begin(int n) {
    const char* flow = HDNET_DEVENV("HDNET_TEST_FLOW") != NULL ? HDNET_DEVENV("HDNET_TEST_FLOW") : "quick";
    const char* role = HDNET_DEVENV("HDNET_TEST_ROLE") != NULL ? HDNET_DEVENV("HDNET_TEST_ROLE") : "host";
    const char* name = HDNET_DEVENV("HDNET_NAME") != NULL ? HDNET_DEVENV("HDNET_NAME") : "Tester";
    const char* rfile = HDNET_DEVENV("HDNET_TEST_ROOMFILE");
    g_tflow = flow;
    g_tn = n;
    g_trole_host = strcmp(role, "host") == 0;
    g_tspec = strcmp(role, "spec") == 0;
    g_tgames = HDNET_DEVENV("HDNET_TEST_GAMES") != NULL ? atoi(HDNET_DEVENV("HDNET_TEST_GAMES")) : 1;
    if (g_tgames < 1) g_tgames = 1;
    /* the harness pairs with the real build header unless HDNET_TEST_BUILD names another (never a fixed dummy: the service records it) */
    hdsvc_configure(NULL, NULL, HDNET_DEVENV("HDNET_TEST_BUILD"), NULL);
    for (int i = 0; i < 100; i++) test_pump();
    if (!oc_account()->registered) {
        oc_register(name);
        TWAIT(oc_op() != OC_LOADING, 20, "register");
        if (oc_op() != OC_READY) {
            pc_log_line("hdnet online test: register failed: %s", oc_error());
            return -1;
        }
    }
    pc_log_line("hdnet online test: account %s", oc_account()->code);
    oc_friends_request();   /* what the hub screen does on entering: the friends / invites watch starts (a call arrives through it) */
    int what = HDNET_LAUNCH_ROOM;
    if (strcmp(flow, "quick") == 0 || strcmp(flow, "ranked") == 0) {
        bool ranked = strcmp(flow, "ranked") == 0;
        oc_queue_start(ranked ? OC_Q_RANKED : OC_Q_UNRANKED);
        TWAIT(oc_queue()->matched && oc_room()->state == OC_READY || oc_queue()->state == OC_ERROR, 60, "queue");
        if (oc_queue()->state == OC_ERROR) {
            pc_log_line("hdnet online test: queue failed: %s", oc_error());
            return -1;
        }
        pc_log_line("hdnet online test: matched with %s, room %s", oc_queue()->opponent, oc_room()->code);
        oc_queue_cancel();   /* what the screens do right after the pairing */
        if (ranked) {
            what = HDNET_LAUNCH_RANKED;
            int r = test_ranked_ready(1);
            if (r != 0) return -1;
            pc_log_line("hdnet online test: stage %d chosen by the strike", oc_set()->stage);
        }
    } else if (strcmp(flow, "call") == 0) {
        /* CALL BY CODE: the callee (role join) writes its connect code to the room file, the caller (role host) dials it; the callee's friends poll shows
         * the call, it answers by joining the call's room, the caller starts it */
        if (g_trole_host) {
            char code[24] = {0};
            uint64_t t0 = hdnet_now_us();
            for (;;) {
                FILE* f = rfile != NULL ? fopen(rfile, "r") : NULL;
                if (f != NULL) {
                    if (fgets(code, sizeof code, f) != NULL) { size_t l = strlen(code); while (l > 0 && (code[l - 1] == '\n' || code[l - 1] == ' ')) code[--l] = 0; }
                    fclose(f);
                }
                if (code[0]) break;
                test_pump();
                if (hdnet_now_us() - t0 > 90000000ull) return -1;
            }
            pc_log_line("hdnet online test: calling %s", code);
            if (!hdsvc_call(code)) return -1;
            TWAIT(oc_op() != OC_LOADING, 20, "call");
            if (oc_op() != OC_READY || oc_room()->state != OC_READY) { pc_log_line("hdnet online test: call failed: %s", oc_error()); return -1; }
            pc_log_line("hdnet online test: call room %s (%s)", oc_room()->code, oc_room()->name);
            TWAIT(oc_room()->member_count >= 2, 90, "the callee answering");
            oc_room_start();
        } else {
            if (rfile != NULL) { FILE* f = fopen(rfile, "w"); if (f != NULL) { fprintf(f, "%s\n", oc_account()->code); fclose(f); } }
            char toast[64], room[8] = {0};
            uint64_t t0 = hdnet_now_us();
            for (;;) {
                test_pump();
                if (oc_toast_take(toast, sizeof toast, room) && room[0]) break;
                if (hdnet_now_us() - t0 > 90000000ull) { pc_log_line("hdnet online test: nobody called"); return -1; }
            }
            pc_log_line("hdnet online test: toast \"%s\" (room %s)", toast, room);
            oc_room_join(room, false);
            TWAIT(oc_op() != OC_LOADING, 20, "answer");
            if (oc_op() != OC_READY || oc_room()->state != OC_READY) { pc_log_line("hdnet online test: answer failed: %s", oc_error()); return -1; }
            TWAIT(oc_room()->starting, 90, "start signal");
        }
    } else if (g_trole_host) {
        OcRoomCreate c;
        memset(&c, 0, sizeof c);
        c.visibility = OC_PRIVATE_CODE;
        c.mode = n > 2 ? OC_MODE_FFA : OC_MODE_1V1;
        c.max_players = n;
        c.ruleset = 3;   /* custom: the room carries the host's gameplay options block */
        c.max_spectators = HDNET_DEVENV("HDNET_TEST_SPECS") != NULL ? atoi(HDNET_DEVENV("HDNET_TEST_SPECS")) : 0;
        oc_room_create(&c);
        TWAIT(oc_op() != OC_LOADING, 20, "room create");
        if (oc_op() != OC_READY || oc_room()->state != OC_READY) {
            pc_log_line("hdnet online test: room create failed: %s", oc_error());
            return -1;
        }
        if (rfile != NULL) {
            FILE* f = fopen(rfile, "w");
            if (f != NULL) {
                fprintf(f, "%s\n", oc_room()->code);
                fclose(f);
            }
        }
        TWAIT(oc_room()->member_count >= n, 90, "players joining");
        oc_room_start();
    } else {
        char code[16] = {0};
        uint64_t t0 = hdnet_now_us();
        for (;;) {
            FILE* f = rfile != NULL ? fopen(rfile, "r") : NULL;
            if (f != NULL) {
                if (fgets(code, sizeof code, f) != NULL) {
                    size_t l = strlen(code);
                    while (l > 0 && (code[l - 1] == '\n' || code[l - 1] == ' ')) code[--l] = 0;
                }
                fclose(f);
            }
            if (code[0]) break;
            test_pump();
            if (hdnet_now_us() - t0 > 90000000ull) return -1;
        }
        oc_room_join(code, g_tspec);
        TWAIT(oc_op() != OC_LOADING, 20, "room join");
        if (oc_op() != OC_READY || oc_room()->state != OC_READY) {
            pc_log_line("hdnet online test: join failed: %s", oc_error());
            return -1;
        }
        if (!g_tspec) {
            TWAIT(oc_room()->starting, 90, "start signal");
        }
    }
    return online_test_launch(what);
}
#undef TWAIT

void pc_net_test_begin(void) {
    int n = pc_net_test_players();
    if (n == 0 || hdnet_lockstep()) {
        return;
    }
    if (HDNET_DEVENV("HDNET_TEST_ONLINE") != NULL) {
        online_test_begin(n);
        return;
    }
    const char* role = HDNET_DEVENV("HDNET_TEST_ROLE");
    if (role == NULL) {
        role = "host";
    }
    HdnetConfig cfg;
    memset(&cfg, 0, sizeof cfg);
    cfg.fingerprint = HDNET_DEVENV("HDNET_TEST_FP") != NULL ? (uint32_t) strtoul(HDNET_DEVENV("HDNET_TEST_FP"), NULL, 0) : 0x4d4c4844u;
    cfg.port = HDNET_DEVENV("HDNET_PORT") != NULL ? (uint16_t) atoi(HDNET_DEVENV("HDNET_PORT")) : 0;
    cfg.name = HDNET_DEVENV("HDNET_NAME") != NULL ? HDNET_DEVENV("HDNET_NAME") : role;
    cfg.max_players = n;
    cfg.max_spectators = HDNET_DEVENV("HDNET_TEST_SPECS") != NULL ? atoi(HDNET_DEVENV("HDNET_TEST_SPECS")) : 0;
    cfg.delay = HDNET_DEVENV("HDNET_DELAY") != NULL ? atoi(HDNET_DEVENV("HDNET_DELAY")) : 0;
    cfg.reconnect_ms = HDNET_DEVENV("HDNET_RECONNECT_MS") != NULL ? atoi(HDNET_DEVENV("HDNET_RECONNECT_MS")) : 30000;
    if (hdnet_init(&cfg, NULL) != 0) {
        pc_log_line("hdnet test: init failed");
        return;
    }
    int rc = 0;
    if (strcmp(role, "host") == 0) {
        hdnet_host();
        uint64_t t0 = hdnet_now_us();
        for (;;) {
            hdnet_poll();
            HdnetPeerInfo pi;
            int have = 0, specs = 0;
            for (int i = 0; i < 4; i++) {
                have += hdnet_peer_info(i, &pi);
            }
            for (int i = 0; i < cfg.max_spectators; i++) {
                specs += hdnet_peer_info(0x80 | i, &pi);
            }
            if (have >= n && specs >= cfg.max_spectators) {
                break;
            }
            if (hdnet_now_us() - t0 > 180000000ull) {
                pc_log_line("hdnet test: lobby timeout");
                return;
            }
            hdnet_sleep_us(1000);
        }
        uint32_t seed = HDNET_DEVENV("HDNET_TEST_SEED") != NULL ? (uint32_t) strtoul(HDNET_DEVENV("HDNET_TEST_SEED"), NULL, 0) : 0x13579bdfu;
        rc = hdnet_host_start(seed);
    } else {
        HdnetAddr host = {0x7F000001u, 42100};
        const char* h = HDNET_DEVENV("HDNET_TEST_HOST");
        if (h != NULL) {
            unsigned a, b, c, d, port;
            if (sscanf(h, "%u.%u.%u.%u:%u", &a, &b, &c, &d, &port) == 5) {
                host.ip = (a << 24) | (b << 16) | (c << 8) | d;
                host.port = (uint16_t) port;
            }
        }
        hdnet_join(&host, strcmp(role, "spec") == 0);
        uint64_t t0 = hdnet_now_us();
        while (hdnet_state() != HDNET_READY) {
            hdnet_poll();
            if (hdnet_state() == HDNET_ENDED || hdnet_now_us() - t0 > 180000000ull) {
                pc_log_line("hdnet test: join failed (%s)", hdnet_end_text());
                return;
            }
            hdnet_sleep_us(1000);
        }
    }
    if (rc == 0 && hdnet_begin() == 0) {
        *HSD_RandSeedPtr = hdnet_seed();
        pc_log_line("hdnet test: lockstep running, slot %d, seed %08x", hdnet_my_slot(), hdnet_seed());
    } else {
        pc_log_line("hdnet test: begin failed (%s)", hdnet_end_text());
    }
}
#else  /* MELEE_VITA_RELEASE: no harness entry points in a release build (H11) */
int pc_net_test_players(void) { return 0; }
void pc_net_test_begin(void) {}
int hdnet_test_next_game(void) { return 0; }
#endif

/* Pace hook: pace.c asks whether netplay owns tick pacing (no catch-up ticks while in lockstep). */
int hdnet_pace_owns_ticks(void) {
    return hdnet_lockstep();
}

/* This console's own simulation options (the controls work's store); the room's values replace them for the length of a match. */
#if defined(__has_include)
#if __has_include("vita_options.h")
#include "vita_options.h"
#define HDNET_HAVE_OPTIONS 1
#endif
#endif
void melee_net_local_rules(HdnetRules* out) {
    hdnet_rules_default(out);
#ifdef HDNET_HAVE_OPTIONS
    out->wide = melee_options_get()->widescreen != 0;
    out->ucf = melee_options_get()->ucf != 0;
    out->opt[0] = 1; /* B8: frozen_stadium forced for all networked matches */
    out->opt[1] = 1; /* B4: unlock_all forced for all networked matches */
#endif
}
