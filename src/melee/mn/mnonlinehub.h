#ifndef MELEE_MN_MNONLINEHUB_H
#define MELEE_MN_MNONLINEHUB_H

#include <melee/gm/gmonlinemode.h>

/* PC only: the Online Hub and every screen under it (QUICK JOIN, ROOMS, DIRECT,
 * FRIENDS, RANKED, LEADERBOARDS, PROFILE, SETTINGS, CONNECTION TEST, first-run
 * name entry, the stage strike, the results-screen rematch panel and the toast
 * and quick-chat banners).
 *
 * Built like the rest of Melee's menus: the main-menu backdrop (MnMaAll), the
 * game's own SIS font and the button/cursor colours of mnmain.c, drawn on the
 * same ortho canvas the lobby uses. The data comes from online_client.h.
 * docs: reports/p1-onlineui.md.
 *
 * Scene use (gmonlinemode.c, ONLINE_KIND_HUB): Create on scene enter, Frame
 * every frame, Destroy on exit. */

void mnOnlineHub_Create(void);
void mnOnlineHub_Frame(void);
void mnOnlineHub_Destroy(void);
/* true once the player left the hub (B at its top level): the scene returns to the main menu */
bool mnOnlineHub_WantsExit(void);

/* What the hub asks the netplay layer to do (weak default: nothing, the hub
 * shows a notice). `what` is a HubLaunch value; `arg` the room/connect code
 * for the ones that have one. Return true when the launch was taken. */
typedef enum HubLaunch {
    HUB_LAUNCH_UNRANKED, /* a matchmade 1v1 room is ready: go to the CSS */
    HUB_LAUNCH_RANKED,   /* the stage is chosen: start game 1 / the next game */
    HUB_LAUNCH_FFA,
    HUB_LAUNCH_ROOM,     /* the room lobby's match start */
    HUB_LAUNCH_LAN,      /* old LAN flow (kept) */
    HUB_LAUNCH_CALL,     /* arg = a connect code to call (Direct Connect); NULL hangs up */
    HUB_LAUNCH_NEARBY,   /* PS Vita ad hoc ("Nearby"), no router and no internet */
} HubLaunch;
bool gmOnline_HubLaunch(int what, const char* arg);

/* The results-screen panel: REMATCH / SWITCH CHARACTER / NEW OPPONENT. The
 * online results scene creates it, calls Frame with the frame's input
 * (mn_80229624(4) flags) and reads the answer (OcAfter, 0 = undecided). */
/* Opens the hub on the stage strike / pick of the ranked set that is going on (true), or on its main screen (false); read by the next mnOnlineHub_Create. */
void mnOnlineHub_ResumeSet(bool on);
void mnOnlineAfter_Create(void);
int mnOnlineAfter_Frame(void);
void mnOnlineAfter_Destroy(void);

/* The toast / quick-chat banners can be drawn over any scene that owns a SIS
 * canvas; the hub draws them itself. */

#endif
