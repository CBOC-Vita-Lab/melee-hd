#include "ifnet.h"

#ifdef TARGET_PC
#include "forward.h"
#include "ifall.h"
#include <sysdolphin/baselib/gobj.h>
#include <sysdolphin/baselib/gobjplink.h>
#include <sysdolphin/baselib/gobjproc.h>
#include <sysdolphin/baselib/sislib.h>

#include "pc/net.h"
#include "pc/net_match.h"
#include "pc/net_chat.h"
#include "pc/widescreen.h"
#include <melee/mn/online_client.h>

extern const char* hdnet_game_player_name(int slot, char* buf, size_t cap) __attribute__((weak));
extern const char* hdnet_game_reconnect_banner(void) __attribute__((weak));
extern bool hdnet_game_stall_can_leave(void) __attribute__((weak));
extern int hdnet_game_player_count(void) __attribute__((weak));

#include <stdlib.h>
#include <stdio.h>
#include <string.h>

/* Same recipe as the score text in if_2FF2.c (un_802FF498/un_802FF364): a
 * SIS canvas on font 2 (SdIntro.dat, loaded by ifnametag.c un_802FD4C8)
 * parented to the HUD camera, one dynamic text with one formatted entry.
 * Entry coordinates are HUD world units, origin at screen centre, y down
 * (hsd_3A76.c negates y), 1 unit = 10 logical px (measured). The line box
 * is measured before the per-entry scale applies (HSD_SisLib_803A8134), so
 * the glyph cell's bottom edge always sits at y + 32 whatever the scale. */
#define IFNET_X -29 /* 30 px in from the 4:3 left edge */
#define IFNET_Y -51 /* cell bottom at -19: 50 px down from the top edge */
#define IFNET_SCALE 0.04f /* 32-unit glyphs -> 12.8 px */

static struct {
    HSD_GObj* gobj;
    HSD_Text* text;
    int entry;
    int chat_entry;
    bool debug;
    char line[160], chat[80];
} ifNet;

/* pc_net_quality() 0/1/2 -> nothing / "!" / "!!". The SIS ASCII encoder
 * (HSD_SisLib_803A67EC) has no '!', so spell the fullwidth SJIS pair. */
#define SJIS_BANG "\x81\x49"
static const char* ifNet_Marker(int quality)
{
    return quality >= 2 ? "  " SJIS_BANG SJIS_BANG
           : quality == 1 ? "  " SJIS_BANG : "";
}

static void ifNet_ResolveName(int slot, bool is_local, char* out, size_t cap)
{
    if (hdnet_game_player_name != NULL) {
        hdnet_game_player_name(slot, out, cap);
        if (out[0]) return;
    }
    {
        const OcRoomView* rv = oc_room();
        if (rv->state == OC_READY) {
            int idx = 0;
            for (int i = 0; i < rv->member_count; i++) {
                const OcMember* m = &rv->members[i];
                if (m->spectator) continue;
                if ((is_local && m->you) || (!is_local && !m->you && idx == slot)) {
                    if (m->name[0]) { snprintf(out, cap, "%s", m->name); return; }
                }
                idx++;
            }
            if (!is_local) {
                for (int i = 0; i < rv->member_count; i++) {
                    if (!rv->members[i].spectator && !rv->members[i].you && rv->members[i].name[0]) {
                        snprintf(out, cap, "%s", rv->members[i].name);
                        return;
                    }
                }
            }
        }
    }
    if (is_local && oc_account()->name[0]) {
        snprintf(out, cap, "%s", oc_account()->name);
        return;
    }
    if (!is_local && pc_net_match_state(NULL) == PC_MATCH_READY) {
        const char* code = pc_net_match_opponent_code();
        if (code && code[0]) { snprintf(out, cap, "%s", code); return; }
    }
    snprintf(out, cap, "P%d", slot + 1);
}

static void ifNet_Think(HSD_GObj* gobj)
{
    (void)gobj;
    int ping, delay;
    unsigned rollbacks;
    if (!pc_net_stats(&ping, &delay, &rollbacks)) {
        /* BL2: a desync ENDS the session at once, so the stats are gone the same frame; the HUD still says why for the frames the scene keeps
         * running (pc_net_desync() is latched by hdnet_game.c) */
        if (ifNet.text != NULL && pc_net_desync() && strcmp(ifNet.line, "DESYNC") != 0) {
            HSD_SisLib_803A70A0(ifNet.text, ifNet.entry, "%s", "DESYNC");
            snprintf(ifNet.line, sizeof ifNet.line, "%s", "DESYNC");
        }
        return;
    }
    char line[160], me_name[24], opponent[24], debug[32] = "";
    const char* reconn = hdnet_game_reconnect_banner != NULL ? hdnet_game_reconnect_banner() : "";
    bool show_ping = ifNet.debug || oc_account()->ping_hud;
    if (reconn && reconn[0]) {
        snprintf(line, sizeof line, "%s", reconn);
    } else if (show_ping) {
        int me = pc_net_local_player();
        int nplayers = hdnet_game_player_count != NULL ? hdnet_game_player_count() : 2;
        ifNet_ResolveName(me, true, me_name, sizeof me_name);
        if (ifNet.debug) snprintf(debug, sizeof debug, "  rb %u", rollbacks);
        if (nplayers > 2) {
            snprintf(line, sizeof line, "%s  %dP  delay %d  ping %dms%s%s%s",
                     me_name, nplayers, delay, ping, debug,
                     pc_net_desync() ? "  DESYNC" : "",
                     ifNet_Marker(pc_net_quality()));
        } else {
            int opp_slot = me == 0 ? 1 : 0;
            ifNet_ResolveName(opp_slot, false, opponent, sizeof opponent);
            snprintf(line, sizeof line, "%s vs %s  delay %d  ping %dms%s%s%s",
                     me_name, opponent, delay, ping, debug,
                     pc_net_desync() ? "  DESYNC" : "",
                     ifNet_Marker(pc_net_quality()));
        }
    } else if (pc_net_desync()) {
        snprintf(line, sizeof line, "DESYNC");
    } else {
        snprintf(line, sizeof line, " ");
    }
    if (strcmp(line, ifNet.line)) {
        HSD_SisLib_803A70A0(ifNet.text, ifNet.entry, "%s", line);
        memcpy(ifNet.line, line, strlen(line) + 1);
    }
    const char* chat = pc_net_chat_line();
    if (reconn && reconn[0]) {
        if (hdnet_game_stall_can_leave != NULL && hdnet_game_stall_can_leave()) {
            chat = "PRESS B OR START TO LEAVE";
        } else if (chat && strcmp(chat, reconn) == 0) {
            chat = "";
        }
    }
    if (strcmp(chat, ifNet.chat)) {
        HSD_SisLib_803A70A0(ifNet.text, ifNet.chat_entry, "%s", chat[0] ? chat : " ");
        snprintf(ifNet.chat, sizeof ifNet.chat, "%s", chat);
    }
}

void ifNet_RefreshBanner(void)
{
    if (ifNet.text != NULL && ifNet.gobj != NULL) {
        ifNet_Think(ifNet.gobj);
    }
}

void ifNet_Create(void)
{
    int ping, delay;
    unsigned rollbacks;
    ifNet.text = NULL;
    ifNet.gobj = NULL;
    if (!pc_net_stats(&ping, &delay, &rollbacks)) return;
    const char* debug = getenv("MELEE_NET_DEBUG");
    ifNet.debug = debug && debug[0] && strcmp(debug, "0");
    ifNet.line[0] = ifNet.chat[0] = 0;
    int canvas = HSD_SisLib_803A611C(2, ifAll_GetHUDGObj(), HSD_GOBJ_CLASS_UI, 15,
                                  0, 11, 0, 19);
    ifNet.text = HSD_SisLib_803A6754(2, canvas);
    ifNet.text->default_kerning = 1;
    ifNet.entry = HSD_SisLib_803A6B98(ifNet.text,
        pc_widescreen_hud_player_x(0, 2, IFNET_X), IFNET_Y, " ");
    ifNet.chat_entry = HSD_SisLib_803A6B98(ifNet.text,
        pc_widescreen_hud_player_x(0, 2, IFNET_X), IFNET_Y + 1.6f, " ");
    HSD_SisLib_803A7548(ifNet.text, ifNet.entry, IFNET_SCALE, IFNET_SCALE);
    HSD_SisLib_803A7548(ifNet.text, ifNet.chat_entry, IFNET_SCALE, IFNET_SCALE);
    ifNet_Think(NULL);
    ifNet.gobj = GObj_Create(HSD_GOBJ_CLASS_UI, 15, 0);
    HSD_GObj_SetupProc(ifNet.gobj, ifNet_Think, 17);
}

void ifNet_Free(void)
{
    if (ifNet.gobj != NULL) {
        HSD_GObjFree(ifNet.gobj);
        ifNet.gobj = NULL;
    }
    if (ifNet.text != NULL) {
        HSD_SisLib_803A5CC4(ifNet.text);
        ifNet.text = NULL;
    }
}
#endif
