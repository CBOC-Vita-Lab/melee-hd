/* host_tour.c: the shader harvest's tour guide (tools/shaderpack/harvest.sh, docs/SHADERPACK.md). Test harness only: nothing here is in the console build.
 *
 * It takes the game to places a scripted pad cannot reach in a bounded run and keeps something new on the screen. Everything is off unless its variable is set.
 *   MELEE_HOST_BOOT_MODE=<GameModeKind>     start in that mode (gm/forward.h; wins over MELEE_BOOT_SCENE)
 *   MELEE_HOST_BOOT_STATE=<GameModeState id> ... and in that state of it (after its character select, where the mode has one and MELEE_HOST_BOOT_CSS=1)
 *   MELEE_HOST_BOOT_CKIND=<CharacterKind>   the 1P modes' pick (character select answers are replaced by it)
 *   MELEE_HOST_BOOT_EVENT=<0..50>           the Event match
 *   MELEE_HOST_APPROACH=<CharacterKind>     who the Challenger Approaching mode shows
 *   MELEE_HOST_SCENE_MAX=<frames>           every scene is ended after that many frames (0: scenes end by themselves)
 *   MELEE_HOST_CSS_SKIP=<frames>            only character / stage select screens are ended after that many frames
 *   MELEE_HOST_CSS_VS=1                     ... in a VS mode, with four fighters picked
 *   MELEE_HOST_STATES=<id,id,...>           the states to visit after the first one, in that order (else the game's own order); the run ends after the last
 *   MELEE_HOST_VS=...  with MELEE_HOST_VS_KINDS=<ckind,ckind,ckind,ckind> MELEE_HOST_VS_COLOR=<n> MELEE_HOST_VS_STAGE=<any StKind, also the 1P ones>
 *                      MELEE_HOST_VS_FLAGS=<bits: 1 metal 2 invisible> MELEE_HOST_VS_SCALE=<f>
 *                      MELEE_HOST_VS_HUMANS=<mask of the ports the monkey plays; the others are level 9 CPUs>
 *   MELEE_HOST_MENU_KIND=<MENU_KIND> MELEE_HOST_MENU_SEL=<n>   the menu page the first menu scene opens on
 *   MELEE_HOST_TOUR_ITEMS=<period>          every <period> frames the next item kind (all common items, monsters, stage items that are loaded) falls on a fighter
 *   MELEE_HOST_TOUR_POKEMON=<period>        every <period> frames a Poke Ball opens with the next Pokemon
 *   MELEE_HOST_TOUR_HATS=<period>           Kirby gets the next copy ability
 *   MELEE_HOST_TOUR_KO=<period>             every <period> frames the next CPU fighter is thrown past a blast line (down, up, side in turn)
 *   MELEE_HOST_TOUR_WALK=<period>           every <period> frames player 1 is moved on through the whole level, column by column
 *   MELEE_HOST_TOUR_TROPHIES=1              every trophy is owned
 *   MELEE_HOST_MONKEY=<seed>                random pads on every connected port (host_pad.c asks host_monkey_pad)
 *   MELEE_HOST_MONKEY_KIND=auto|fight|menu|page (a menu, seldom B)|mash (A and Start)
 *   MELEE_HOST_MONKEY_PAUSE=<n>             the monkey pauses only in the first <n> fights of the run (default 1)
 */
#define _GNU_SOURCE
#include "host.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "pc/compat.h"
#include <dolphin/pad.h>
#include <melee/gm/forward.h>
#include <melee/gm/types.h>
#include <melee/gm/gm_unsplit.h>
#include <melee/gm/gmmain_lib.h>
#include <melee/ft/fighter.h>
#include <melee/gr/stage.h>
#include <melee/ft/ftlib.h>
#include <melee/ft/inlines.h>
#include <melee/ft/types.h>
#include <melee/pl/player.h>
#include <melee/it/forward.h>
#include <melee/it/types.h>
#include <melee/it/inlines.h>
#include <melee/it/item.h>
#include <melee/it/it_26B1.h>
#include <melee/it/it_279C.h>
#include <melee/it/itspawn.h>
#include <melee/lb/lbdvd.h>
#include <melee/lb/types.h>
#include <melee/mn/types.h>
#include <melee/ty/toy.h>

extern struct GameSceneInfo* gm_804D6720;
extern StartMeleeData gmVsMelee_StartData;
extern struct ft_80459B88_t ft_80459B88;
extern void ftKb_SpecialN_800F1BAC(Fighter_GObj* gobj, s32 kind, bool arg2);
extern void gm_SetGameModeStateId(u8 id);
extern u8 gm_GetCurrentSceneIndex(void);
extern u8 gm_GetCurrentGameMode(void);
extern void gm_ChangeGameModeAfterCurrentScene(int pending_mode);
extern void gm_SetGameModeOverride(u8 (*mode)(void));
extern void gm_801A4B60(void);
extern u32 gm_801A4BA8(void);
extern bool pc_exit_requested;

static int env_int(const char* k, int d) { const char* e = getenv(k); return e && *e ? (int) strtol(e, NULL, 0) : d; }

/* ---- where to start ---------------------------------------------------------------------------------------------------------------------------------- */
extern u8 __real_pc_boot_scene(void);
static int s_mode = -2, s_state, s_first = 1, s_nstates, s_istate, s_css;
static u8 s_states[256];

static u8 tour_override(void)
{
    /* the state machine asks before every state: the place to choose it */
    const int cur = gm_GetCurrentSceneIndex();
    if (gm_GetCurrentGameMode() != s_mode) return GM_COUNT;
    if (s_first) {
        s_first = 0;
        if (env_int("MELEE_HOST_BOOT_CSS", 0)) s_css = 1;          /* the mode's own first state (its character select), then the wanted one */
        else if (s_state >= 0) gm_SetGameModeStateId((u8) s_state);
    } else if (s_css) {
        s_css = 0;
        if (s_state >= 0) gm_SetGameModeStateId((u8) s_state);
    } else if (s_nstates) {
        if (s_istate >= s_nstates) { host_log("tour: the last state is done"); pc_exit_requested = true; }
        else gm_SetGameModeStateId(s_states[s_istate++]);
    }
    host_log("tour: mode %d state %d (the game's own next was %d)", s_mode, gm_GetCurrentSceneIndex(), cur);
    return GM_COUNT;
}

static void seed_modes(void)
{
    /* what the menus would have left behind: a full VS set-up in every VS mode's data, the Event number */
    const int ck = env_int("MELEE_HOST_BOOT_CKIND", -1), stage = env_int("MELEE_HOST_VS_STAGE", St_Kind_Battle);
    int m, i;
    if (gmMainLib_804D3EE0 == NULL) return;
    for (m = 0; m < GmVsMode_Count; m++) {
        VsModeData* vs = &gmMainLib_804D3EE0->modes.table[m];
        static const s8 kinds[4] = { CKind_Mario, CKind_Fox, CKind_Pikachu, CKind_Kirby };
        for (i = 0; i < 4; i++) {
            struct PlayerInitData* p = &vs->start.players[i];
            p->ckind = ck >= 0 ? (s8) ((ck + i) % CKind_Playable_Count) : kinds[i];
            p->slot_type = i == 0 ? Gm_PKind_Human : Gm_PKind_Cpu;
            p->cpu_level = 9;
            p->stocks = 3;
        }
        vs->start.rules.stkind = (StKind) stage;
    }
    if (getenv("MELEE_HOST_APPROACH")) gm_InitChallengerData(CKind_Mario, 0, 0, GM_NAMETAG_COUNT, (u8) env_int("MELEE_HOST_APPROACH", 7), GM_MENU);
    if (getenv("MELEE_HOST_BOOT_EVENT")) gmMainLib_804D3EE0->vs.unk_530.unk_535 = (u8) env_int("MELEE_HOST_BOOT_EVENT", 0);
}

u8 __wrap_pc_boot_scene(void)
{
    if (s_mode == -2) {
        s_mode = env_int("MELEE_HOST_BOOT_MODE", -1);
        s_state = env_int("MELEE_HOST_BOOT_STATE", -1);
        const char* l = getenv("MELEE_HOST_STATES");
        while (l && *l && s_nstates < 256) {
            s_states[s_nstates++] = (u8) strtol(l, NULL, 0);
            l = strchr(l, ',');
            if (l) l++;
        }
    }
    if (s_mode < 0) return __real_pc_boot_scene();
    if (s_first == 1) { s_first = 2; gm_SetGameModeOverride(tour_override); seed_modes(); }
    return (u8) s_mode;
}

/* the 1P modes read the character select's answer through this one function */
extern void __real_gm_801B0730(CSSData* css, s8* c_kind, u8* stocks, u8* color, u8* nametag, u8* level);
void __wrap_gm_801B0730(CSSData* css, s8* c_kind, u8* stocks, u8* color, u8* nametag, u8* level)
{
    const int ck = env_int("MELEE_HOST_BOOT_CKIND", -1);
    __real_gm_801B0730(css, c_kind, stocks, color, nametag, level);
    if (c_kind && ck >= 0) *c_kind = (s8) ck;
    if (c_kind && ck < 0 && s_mode >= 0 && (*c_kind < 0 || *c_kind >= CKind_Playable_Count)) *c_kind = CKind_Mario;
    if (color && ck >= 0) *color = (u8) env_int("MELEE_HOST_VS_COLOR", 0);
}

/* the debug match's data, after the game filled it (onEnterDebugVs ends with this call) */
extern void __real_gm_LoadAnnouncer(void);
void __wrap_gm_LoadAnnouncer(void)
{
    StartMeleeData* st = &gmVsMelee_StartData;
    const char* k = getenv("MELEE_HOST_VS_KINDS");
    const int flags = env_int("MELEE_HOST_VS_FLAGS", 0), color = env_int("MELEE_HOST_VS_COLOR", 0);
    const char* sc = getenv("MELEE_HOST_VS_SCALE");
    int i;
    if (gm_GetCurrentGameMode() == GM_DEBUG_VS) {
        for (i = 0; k && *k && i < 4; i++) {
            st->players[i].ckind = (s8) strtol(k, NULL, 0);
            k = strchr(k, ',');
            if (k) k++;
        }
        for (i = 0; i < 4; i++) {
            if (color) st->players[i].color = (u8) color;
            if (flags & 1) st->players[i].vs_metal = 1;
            if (flags & 2) st->players[i].vs_invisible = 1;
            if (sc) st->players[i].model_scale = (float) atof(sc);
        }
        if (getenv("MELEE_HOST_VS_STAGE")) st->rules.stkind = (StKind) env_int("MELEE_HOST_VS_STAGE", St_Kind_Battle);
    }
    __real_gm_LoadAnnouncer();
}

/* the scene's data, after the state's on_enter filled it and before the scene reads it */
extern void __real_gm_801A4B88(struct GameSceneInfo* info);
void __wrap_gm_801A4B88(struct GameSceneInfo* info)
{
    if (info != NULL && info->scene_kind == GS_MENU && info->enter_data != NULL && getenv("MELEE_HOST_MENU_KIND")) {
        static int once;
        MenuEnterData* d = info->enter_data;
        if (!once++) {
            d->menu_kind = (u8) env_int("MELEE_HOST_MENU_KIND", 0);
            d->hovered_selection = (u16) env_int("MELEE_HOST_MENU_SEL", 0);
        }
    }
    if (info != NULL && info->scene_kind == GS_VS && info->enter_data != NULL && getenv("MELEE_HOST_VS_HUMANS")) {
        StartMeleeData* st = info->enter_data;
        const int mask = env_int("MELEE_HOST_VS_HUMANS", 0);
        int i;
        for (i = 0; i < 4; i++) {
            if (st->players[i].slot_type == Gm_PKind_NA) continue;
            st->players[i].slot_type = (mask >> i) & 1 ? Gm_PKind_Human : Gm_PKind_Cpu;
            st->players[i].slot = (u8) (i + 1);
            if (!((mask >> i) & 1)) st->players[i].cpu_level = 9;
        }
    }
    __real_gm_801A4B88(info);
}

/* ---- in the scenes ------------------------------------------------------------------------------------------------------------------------------------ */
static int fight_scene(void)
{
    if (gm_804D6720 == NULL) return 0;
    switch (gm_804D6720->scene_kind) {
    case GS_VS: case GS_SUDDEN_DEATH: case GS_TRAINING: case GS_CAMERA_VS: return 1;
    default: return 0;
    }
}

static HSD_GObj* fighter(int slot)
{
    HSD_GObj* g;
    if (Player_GetPlayerSlotType(slot) == Gm_PKind_NA) return NULL;
    g = Player_GetEntity(slot);
    return g != NULL && g->classifier == HSD_GOBJ_CLASS_FIGHTER && g->user_data != NULL ? g : NULL;
}

static int s_pkmn = 0;
PokemonKind __real_db_GetCurrentlySelectedPokemon(void);
PokemonKind __wrap_db_GetCurrentlySelectedPokemon(void)
{
    return s_pkmn > 0 ? (PokemonKind) s_pkmn : __real_db_GetCurrentlySelectedPokemon();
}

static HSD_GObj* drop_item(ItemKind kind, HSD_GObj* at, float dy)
{
    SpawnItem s;
    Fighter* fp = GET_FIGHTER(at);
    memset(&s, 0, sizeof s);
    s.kind = kind;
    s.prev_pos = fp->cur_pos;
    s.prev_pos.y += dy;
    s.prev_pos.z = 0.0F;
    s.pos = s.prev_pos;
    s.facing_dir = it_8026B684(&s.prev_pos);
    s.x44_flag.x0.b0 = 1;
    return Item_80268B18(&s);
}

static void tour_items(unsigned age)
{
    static int next, who;
    const int period = env_int("MELEE_HOST_TOUR_ITEMS", 0);
    HSD_GObj* g;
    int kind, n;
    if (period <= 0 || age % (unsigned) period != 0) return;
    for (n = 0; n < 4 && (g = fighter(who++ & 3)) == NULL; n++) {}
    if (g == NULL) return;
    kind = next++ % (It_Kind_Common_End + (It_Kind_Monster_End - It_Kind_Monster_Start));
    if (kind >= It_Kind_Common_End) kind = It_Kind_Monster_Start + (kind - It_Kind_Common_End);
    if (kind < It_Kind_Common_End && Item_80266F3C() == false) return;
    drop_item((ItemKind) kind, g, kind == It_Kind_M_Ball ? 30.0F : 12.0F);
}

static void tour_pokemon(unsigned age)
{
    static int next, who;
    const int period = env_int("MELEE_HOST_TOUR_POKEMON", 0);
    HSD_GObj *g, *ball;
    int n;
    if (period <= 0 || age % (unsigned) period != 0) return;
    for (n = 0; n < 4 && (g = fighter(who++ & 3)) == NULL; n++) {}
    if (g == NULL || Item_80266F3C() == false) return;
    ball = drop_item(It_Kind_M_Ball, g, 20.0F);
    if (ball == NULL) return;
    GET_ITEM(ball)->owner = g;
    s_pkmn = 2 + next++ % (Pokemon_Total - 2);
    it_8027AB64(ball);
    s_pkmn = 0;
    Item_8026A8EC(ball);
}

static void tour_hats(unsigned age)
{
    static int next;
    const int period = env_int("MELEE_HOST_TOUR_HATS", 0);
    int i, n;
    if (period <= 0 || age % (unsigned) period != 0) return;
    for (i = 0; i < 4; i++) {
        HSD_GObj* g = fighter(i);
        if (g == NULL || GET_FIGHTER(g)->kind != Ft_Kind_Kirby || ftLib_IsDead(g)) continue;
        for (n = 0; n < Ft_Kind_MasterH; n++) {
            const int k = next++ % Ft_Kind_MasterH;
            if (k == Ft_Kind_Kirby || k == Ft_Kind_Nana || ((void**) ft_80459B88.copies)[k] == NULL) continue;
            ftKb_SpecialN_800F1BAC(g, k, true);
            break;
        }
    }
}

static void tour_ko(unsigned age)
{
    static int who, dir;
    const int period = env_int("MELEE_HOST_TOUR_KO", 0);
    int n;
    if (period <= 0 || age < 300 || age % (unsigned) period != 0) return;
    for (n = 0; n < 5; n++) {
        const int slot = 1 + who++ % 5;
        HSD_GObj* g = fighter(slot);
        Fighter* fp;
        if (g == NULL || ftLib_IsDead(g)) continue;
        fp = GET_FIGHTER(g);
        if (fp->kind == Ft_Kind_MasterH || fp->kind == Ft_Kind_CrezyH) continue;   /* never outside in the real game: a hand's lasers would be deleted out there and its own state still holds them */
        switch (dir++ % 4) {
        case 0: fp->cur_pos.y = -3000.0F; break;
        case 1: fp->cur_pos.y = 3000.0F; fp->self_vel.y = 5.0F; fp->x8c_kb_vel.y = 8.0F; break;
        case 2: fp->cur_pos.x = 4000.0F; break;
        default: fp->cur_pos.x = -4000.0F; break;
        }
        break;
    }
}

static int s_fights;   /* fight scenes seen so far */

/* the player hops through the whole level (the Adventure levels scroll, the maze has rooms): 24 columns by 5 rows between the camera's limits */
static void tour_walk(unsigned age)
{
    static unsigned at;
    const int period = env_int("MELEE_HOST_TOUR_WALK", 0);
    HSD_GObj* g;
    if (period <= 0 || age % (unsigned) period != 0 || (g = fighter(0)) == NULL || ftLib_IsDead(g)) return;
    {
        Fighter* fp = GET_FIGHTER(g);
        const float l = Stage_GetCamBoundsLeftOffset(), r = Stage_GetCamBoundsRightOffset(), t = Stage_GetCamBoundsTopOffset(), b = Stage_GetCamBoundsBottomOffset();
        const unsigned col = at % 24, row = at / 24 % 5;
        const float x = l + (r - l) * ((float) (row & 1 ? 23 - col : col) + 0.5F) / 24.0F, y = b + (t - b) * ((float) row + 0.7F) / 5.0F;
        at++;
        fp->cur_pos.x = fp->prev_pos.x = x;
        fp->cur_pos.y = fp->prev_pos.y = y;
        fp->coll_data.cur_pos = fp->coll_data.prev_pos = fp->coll_data.last_pos = fp->cur_pos;
    }
}

/* MELEE_HOST_ITEM_TEST=<first kind>-<last kind>: every 400 ticks the next item lies in front of player 1; what the fighter does with it is logged.  The pad
 * script (or nobody) picks it up and throws it. */
static void item_test(unsigned age)
{
    static int kind = -1, motion = -1, held = -2;
    static unsigned t0;
    static HSD_GObj* item;
    const char* e = getenv("MELEE_HOST_ITEM_TEST");
    int first, last;
    HSD_GObj* g = fighter(0);
    Fighter* fp;
    if (e == NULL || sscanf(e, "%d-%d", &first, &last) != 2 || g == NULL || age < 300) return;
    fp = GET_FIGHTER(g);
    if ((age - 300) % 400 == 0) {
        kind = kind < 0 ? first : kind + 1;
        if (kind > last) return;
        if (fp->item_gobj != NULL) fprintf(stderr, "[item] still holding the last one\n");
        fp->cur_pos.x = 0;
        item = drop_item((ItemKind) kind, g, 6.0F);
        t0 = age;
        fprintf(stderr, "[item] kind %d: %s\n", kind, item != NULL ? "placed" : "not made");
    }
    if (kind < 0 || kind > last) return;
    if (fp->motion_id != motion || (fp->item_gobj != NULL ? (int) itGetKind(fp->item_gobj) : -1) != held) {
        motion = fp->motion_id;
        held = fp->item_gobj != NULL ? (int) itGetKind(fp->item_gobj) : -1;
        fprintf(stderr, "[item] kind %d +%u: motion %d holds %d\n", kind, age - t0, motion, held);
    }
}

/* after each simulation tick (host_phase.c's HSD_GObj_RunProcs wrap) */
void host_tour_tick(void)
{
    static struct GameSceneInfo* last;
    static unsigned age, total, ticks;
    static int on = -1;
    if (on < 0) on = getenv("MELEE_HOST_SCENE_MAX") || getenv("MELEE_HOST_CSS_SKIP") || getenv("MELEE_HOST_TOUR_ITEMS") || getenv("MELEE_HOST_TOUR_POKEMON") ||
                     getenv("MELEE_HOST_TOUR_HATS") || getenv("MELEE_HOST_TOUR_KO") || getenv("MELEE_HOST_TOUR_WALK") || getenv("MELEE_HOST_TOUR_TROPHIES") || getenv("MELEE_HOST_BOOT_MODE") || getenv("MELEE_HOST_ITEM_TEST");
    if (!on || gm_804D6720 == NULL) return;
    if (gm_801A4BA8() < ticks || gm_804D6720 != last) { last = gm_804D6720; age = 0; s_fights += fight_scene(); }   /* a new scene: its tick counter starts again */
    ticks = gm_801A4BA8();
    ++age;
    ++total;
    if (total == 1 && env_int("MELEE_HOST_TOUR_TROPHIES", 0)) {
        u16* t = gmMainLib_GetTrophyFlags();
        int i;
        for (i = 0; i < TY_TROPHY_COUNT; i++) t[i] = (u16) (t[i] | 1);
    }
    {
        const int max = env_int("MELEE_HOST_SCENE_MAX", 0), css = env_int("MELEE_HOST_CSS_SKIP", 0);
        const int k = gm_804D6720->scene_kind;
        if ((max > 0 && age >= (unsigned) max) || (css > 0 && age >= (unsigned) css && (k == GS_CSS || (k == GS_SSS && !env_int("MELEE_HOST_CSS_VS", 0))))) {
            if (css > 0 && k == GS_CSS && s_mode >= 0) {   /* a pick, for the preload cache: its files must be the ones the match loads */
                struct GameCache* gc = &lbDvd_GetPreloadCacheScene()->game_cache;
                CSSData* cd = gm_804D6720->exit_data;
                const int ck = env_int("MELEE_HOST_BOOT_CKIND", -1);
                int i;
                gc->entries[0].char_id = ck >= 0 ? ck : CKind_Mario;
                gc->entries[0].color = ck >= 0 ? env_int("MELEE_HOST_VS_COLOR", 0) : 0;
                if (cd != NULL && env_int("MELEE_HOST_CSS_VS", 0)) {   /* the VS modes: four fighters, the first one the monkey's */
                    for (i = 0; i < 4; i++) {
                        struct PlayerInitData* p = &cd->vs.start.players[i];
                        p->ckind = (s8) (((ck >= 0 ? ck : 0) + i * 5) % CKind_Playable_Count);
                        p->slot_type = i == 0 ? Gm_PKind_Human : Gm_PKind_Cpu;
                        p->cpu_level = 9;
                        p->color = (u8) (i ? i % 3 : 0);
                        gc->entries[i].char_id = p->ckind;
                        gc->entries[i].color = p->color;
                    }
                }
                lbDvd_80018254();
            }
            age = 0;
            gm_801A4B60();
            return;
        }
    }
    if (fight_scene() && age > 240) {
        tour_items(age);
        tour_pokemon(age);
        tour_hats(age);
        tour_ko(age);
        tour_walk(age);
        item_test(age);
    }
}

/* ---- the monkey --------------------------------------------------------------------------------------------------------------------------------------- */
static u32 s_rng[4];
static u32 rnd(int p) { u32 x = s_rng[p]; x ^= x << 13; x ^= x >> 17; x ^= x << 5; return s_rng[p] = x; }

int host_monkey_pad(int port, u32 sample, PADStatus* st)
{
    static int on = -1, kind;
    static struct { int left, neutral; u16 b; s8 sx, sy, cx, cy; u8 lt; } a[4];
    if (on < 0) {
        const char* e = getenv("MELEE_HOST_MONKEY");
        const char* k = getenv("MELEE_HOST_MONKEY_KIND");
        on = e != NULL && *e != '\0' && strcmp(e, "0") != 0;
        for (int i = 0; i < 4; i++) s_rng[i] = 0x9E3779B9u * (u32) (env_int("MELEE_HOST_MONKEY", 1) * 7 + i + 1) | 1u;
        kind = !k || !strcmp(k, "auto") ? 0 : !strcmp(k, "fight") ? 1 : !strcmp(k, "menu") ? 2 : !strcmp(k, "page") ? 4 : 3;
    }
    if (!on || sample < 60) return 0;
    const int fight = kind == 1 || (kind == 0 && fight_scene());
    if (a[port].left <= 0) {
        const u32 r = rnd(port);
        memset(&a[port], 0, sizeof a[port]);
        if (fight) {
            static const s8 d[9][2] = { { 0, 0 }, { 80, 0 }, { -80, 0 }, { 0, 80 }, { 0, -80 }, { 57, 57 }, { -57, 57 }, { 57, -57 }, { -57, -57 } };
            const u32 what = r % 100, dir = (r >> 8) % 9;
            a[port].sx = d[dir][0];
            a[port].sy = d[dir][1];
            a[port].left = 3 + (int) ((r >> 16) % 14);
            a[port].neutral = (int) ((r >> 24) % 5);
            if (what < 32) { static const s8 s4[5][2] = { { 0, 0 }, { 80, 0 }, { -80, 0 }, { 0, 80 }, { 0, -80 } };
                a[port].b = PAD_BUTTON_B; a[port].sx = s4[dir % 5][0]; a[port].sy = s4[dir % 5][1]; if (r & 0x80000000u) a[port].left += 40; }
            else if (what < 48) a[port].b = PAD_BUTTON_A;
            else if (what < 56) { a[port].cx = d[1 + dir % 4][0]; a[port].cy = d[1 + dir % 4][1]; if (r & 0x80000000u) a[port].b = PAD_BUTTON_A, a[port].left += 25; }
            else if (what < 66) a[port].b = PAD_BUTTON_X;
            else if (what < 72) a[port].b = PAD_TRIGGER_Z;
            else if (what < 80) { a[port].b = PAD_TRIGGER_L; a[port].lt = 255; a[port].left += 10; }
            else if (what < 83) { a[port].b = PAD_BUTTON_UP; a[port].sx = a[port].sy = 0; a[port].left = 5; a[port].neutral = 60; }
            else if (what < 84 && port == 0 && s_fights <= env_int("MELEE_HOST_MONKEY_PAUSE", 1)) { a[port].b = PAD_BUTTON_START; a[port].sx = a[port].sy = 0; a[port].left = 4; a[port].neutral = 20; }
            else a[port].left += 10;
        } else {
            const u32 what = r % 100, dir = (r >> 8) % 4;
            a[port].left = 3;
            a[port].neutral = 4 + (int) ((r >> 16) % 8);
            if (kind == 3) a[port].b = what < 70 ? PAD_BUTTON_A : what < 90 ? PAD_BUTTON_START : 0;
            else if (kind == 4 && what >= 72 && what < 82 && (r & 0x3000000u)) a[port].cy = 80;   /* page: seldom back out */
            else if (what < 45) { a[port].sx = dir == 0 ? 80 : dir == 1 ? -80 : 0; a[port].sy = dir == 2 ? 80 : dir == 3 ? -80 : 0; if (r & 0x40000000u) a[port].left = 3 + (int) ((r >> 20) % 30); }
            else if (what < 74) a[port].b = PAD_BUTTON_A;
            else if (what < 82) a[port].b = PAD_BUTTON_B;
            else if (what < 88) a[port].b = PAD_BUTTON_START;
            else if (what < 91) a[port].b = PAD_BUTTON_X;
            else if (what < 94) a[port].b = PAD_BUTTON_Y;
            else if (what < 96) a[port].b = PAD_TRIGGER_Z;
            else if (what < 98) { a[port].b = PAD_TRIGGER_L; a[port].lt = 255; }
            else a[port].cx = 80;
        }
        a[port].left += a[port].neutral;
    }
    a[port].left--;
    if (a[port].left < a[port].neutral) return 1;
    st->button |= a[port].b;
    st->stickX = a[port].sx;
    st->stickY = a[port].sy;
    st->substickX = a[port].cx;
    st->substickY = a[port].cy;
    if (a[port].lt) st->triggerLeft = a[port].lt;
    return 1;
}

/* The harness clock stands still while the game waits inside a frame, so a wait for something an alarm finishes (lbMemory's block copies, 3 ms a slice, while
 * a file queues behind them: Classic's splash after Continue) never ended. After 20,000 polls within one frame the clock goes on, 1 ms a poll; shorter waits
 * keep their timing, and with it the reference hashes of the other tests. */
extern void __real_pc_os_yield(void);
extern u32 host_frame_count(void);
extern int host_clock_is_virtual(void);
extern void host_wait_alarm_hook(void);
void __wrap_pc_os_yield(void)
{
    static u32 frame, polls;
    if (frame != host_frame_count()) { frame = host_frame_count(); polls = 0; }
    __real_pc_os_yield();
    if (++polls > 20000 && host_clock_is_virtual()) host_wait_alarm_hook();
}
