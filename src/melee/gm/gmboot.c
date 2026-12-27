#include "gmboot.h"

#include "gm_unsplit.h"
#include "gmmain_lib.h"
#include "types.h"
#include <melee/lb/lbcardgame.h>
#include <melee/lb/lbcardnew.h>
#include <melee/lb/lblanguage.h>
#include <melee/ty/toy.h>
#ifdef TARGET_PC
#include "gmonlinemode.h"
#ifdef MELEE_HOST32
#include "gm_18A1.h"
#include "gmallstar.h"
#include "gmregclear.h"
#include <stdio.h>
#endif
#include <stdlib.h>
#include <string.h>
#endif

/* 1BF948 */ static void bootOnLoad(GameModeState*);
/* 1BF9A8 */ static void bootOnLeave(GameModeState*);
/* 1BFA3C */ static void memcardOnLoad(GameModeState*);

/// @todo Move to toy header
enum TROPHY {
    TROPHY_PIKMIN = 275,
};

struct loadData {
    u32 x0;
    u8 x4;
    u8 mode_id; ///< Copied to ::BootExitData::mode_id to set next mode
};

struct BootExitData {
    u32 x0;
    u8 mode_id;
};

static struct loadData load_data;
static struct BootExitData leave_data;

#ifdef TARGET_PC
/* MELEE_BOOT_SCENE=<title|vs|classic|training|credits|menu|howto|hub|unranked|direct|ranked>: skip the whole menu walk and
 * boot into one scene with a fixed setup. Menu navigation here can only be
 * driven by synthetic input, which misses keypresses often enough that an
 * automated run cannot rely on it (see tools/smoke_test.py).
 *
 * vs maps to GM_DEBUG_VS because that mode already *is* a fixed direct start
 * (onEnterDebugVs in gmvsmode.c fills the StartMeleeData itself). classic and
 * training still open on a character-select state, so their on_load hooks
 * seed the pick and jump past it. */
u8 pc_boot_scene(void)
{
    static int done;
    static u8 scene = GM_COUNT;

    if (!done) {
        const char* want = getenv("MELEE_BOOT_SCENE");
        done = 1;
        if (want == NULL || want[0] == '\0') {
            /* nothing */
        } else if (strcmp(want, "title") == 0) {
            scene = GM_TITLE;
        } else if (strcmp(want, "vs") == 0) {
            scene = GM_DEBUG_VS;
        } else if (strcmp(want, "classic") == 0) {
            scene = GM_CLASSIC;
        } else if (strcmp(want, "training") == 0) {
            scene = GM_TRAINING;
        } else if (strcmp(want, "credits") == 0) {
            scene = GM_CLASSIC_GOVER;
        } else if (strcmp(want, "menu") == 0) {
            scene = GM_MENU;
        } else if (strcmp(want, "howto") == 0) {
            scene = GM_OPENING_MV; /* state 4 (the How to Play scene) is selected in runGameMode */
        } else if (strcmp(want, "hub") == 0) {
            scene = GM_ONLINE;
            gmOnline_SetKind(ONLINE_KIND_HUB);
        } else if (strcmp(want, "unranked") == 0) {
            scene = GM_ONLINE;
            gmOnline_SetKind(ONLINE_KIND_UNRANKED);
        } else if (strcmp(want, "direct") == 0) {
            scene = GM_ONLINE;
            gmOnline_SetKind(ONLINE_KIND_DIRECT);
        } else if (strcmp(want, "ranked") == 0) {
            scene = GM_ONLINE;
            gmOnline_SetKind(ONLINE_KIND_RANKED);
#ifndef MELEE_VITA_RELEASE
        } else if (strcmp(want, "lan") == 0) {
            scene = GM_ONLINE; /* test builds: the Same Wi-Fi lobby */
            gmOnline_SetKind(ONLINE_KIND_LAN);
#endif
#ifdef MELEE_HOST32
        } else if (strncmp(want, "mode:", 5) == 0 && atoi(want + 5) >= 0 && atoi(want + 5) < GM_COUNT) {
            scene = (u8) atoi(want + 5); /* host harness: any game mode by GM_* number */
#endif
        } else {
            OSReport("MELEE_BOOT_SCENE: unknown scene '%s'; valid values are "
                     "title, vs, classic, training, credits, menu, howto, hub, unranked, direct, ranked\n",
                     want);
        }
    }
    return scene;
}

#ifdef MELEE_HOST32
/* Picture harness only: MELEE_BOOT_SCENE=mode:<GameModeKind>:<state id> opens any screen of any mode (the state's own on_enter fills its data), and
 * MELEE_BOOT_CKIND / MELEE_BOOT_COLOR pick the 1P fighter.  -1: the mode's own first state. */
int pc_boot_state(u8 mode_kind)
{
    static int used;
    const char* want = getenv("MELEE_BOOT_SCENE");
    const char* st;
    if (used || want == NULL || strncmp(want, "mode:", 5) != 0 || pc_boot_scene() != mode_kind) {
        return -1;
    }
    used = 1;
    {   /* MELEE_DEBUG_SET=<word>=<value>,...: words of the debug menu's value block, which the states of GM_DEBUG (mode 6) read */
        extern int un_803FA258[];
        const char* e = getenv("MELEE_DEBUG_SET");
        int w, v;
        while (e != NULL && sscanf(e, "%i=%i", &w, &v) == 2) {
            if (w >= 0 && w < 0x190 / 4) un_803FA258[w] = v;
            e = strchr(e, ',');
            if (e != NULL) e++;
        }
    }
    if (mode_kind == GM_ADVENTURE || mode_kind == GM_ALLSTAR) {   /* Classic: gm_Mode_Classic_OnLoad does it */
        struct gmm_x0_528_t* pick = mode_kind == GM_ADVENTURE ? gmMainLib_8015CDD4() : gmMainLib_8015CDE0();
        void* data = mode_kind == GM_ADVENTURE ? (void*) gm_GetAdventureData() : (void*) &gm_80473A18;
        UnkAllstarData* d = data;
        const char* e;
        pick->c_kind = (e = getenv("MELEE_BOOT_CKIND")) != NULL ? atoi(e) : CKind_Mario;
        pick->color = (e = getenv("MELEE_BOOT_COLOR")) != NULL ? atoi(e) : 0;
        pick->stocks = 3;
        pick->cpu_level = 0;
        pick->nametag = 0x78;
        pick->x5 = 0;
        d->x0.x0.ckind = pick->c_kind;
        d->x0.x0.color = pick->color;
        d->x0.x0.cpu_level = pick->cpu_level;
        d->x0.x0.stocks = pick->stocks;
        d->x0.x0.nametag = pick->nametag;
        if (mode_kind == GM_ALLSTAR) {
            gm_801B5324(d, 0);
        }
    }
    st = strchr(want + 5, ':');
    return st != NULL ? atoi(st + 1) : -1;
}
#endif
#endif

GameModeState gm_Mode_Boot_States[] = {
    {
        0,
        1,
        0,
        bootOnLoad,
        bootOnLeave,
        GS_MEMCARD,
        &load_data,
        &leave_data,
    },
    {
        -1,
    },
};

void bootOnLoad(GameModeState* scene)
{
    struct loadData* scene_data = gm_GetGameModeStateEnterData(scene);
    scene_data->x4 = 0;
    scene_data->x0 = 0;
    if (gmMainLib_8046B0F0.skip_intro == true) {
        scene_data->mode_id = GM_TITLE;
    } else {
        gm_801BF708(0);
        scene_data->mode_id = GM_OPENING_MV;
    }
}

void bootOnLeave(GameModeState* data)
{
    struct BootExitData* scene_data = gm_GetGameModeStateExitData(data);

    if (!Toy_803048C0(TROPHY_PIKMIN)) {
        if (!lb_8001C2D8(0, "01",
                         lbLang_GetLanguageSetting() == LANG_JP ? "GPIJ"
                                                                : "GPIE",
                         "Pikmin dataFile"))
        {
            Toy_803124BC();
            Toy_SetUnlockState(TROPHY_PIKMIN, true);
        }
    }

    gm_SetGameModeOverride(lbCardGame_DecideGameMode);

    // Enter mode
    // Gekko "boot to CSS" code changes scene_id to a hardcoded 2 (::GM_VS)
    gm_ChangeGameModeAfterCurrentScene(scene_data->mode_id);
}

GameModeState gm_Mode_MemCard_States[] = {
    {
        0,
        3,
        0,
        memcardOnLoad,
        NULL,
        {
            GS_MEMCARD,
            &load_data,
            &leave_data,
        },
    },
    { -1 },
};

void memcardOnLoad(GameModeState* scene)
{
    struct loadData* temp_r3 = gm_GetGameModeStateEnterData(scene);
    temp_r3->x4 = 0;
    temp_r3->x0 = 1;
}
