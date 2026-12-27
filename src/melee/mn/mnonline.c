#include "mnonline.h"

#include "forward.h"
#include "inlines.h"
#include "mnmain.h"
#include "types.h"
#include <melee/gm/gmonlinemode.h>
#include <melee/gm/gmscene.h>
#include <melee/gm/types.h>
#include <melee/lb/lbaudio_ax.h>
#include <sysdolphin/baselib/gobj.h>

/* VS Mode > ONLINE is a single entry in the VS. Mode list that opens the Online Hub (mnonlinehub.c). The five-entry submenu that
 * used to sit behind it (MENU_KIND_ONLINE) is gone; its table slot in mnmain.c only forwards here. */

const char* mnOnline_Label(MenuKind kind, int selection)
{
    if (kind == MENU_KIND_VS && selection == SEL_VS_ONLINE) {
        return "ONLINE";
    }
    return NULL;
}

const char* mnOnline_Description(MenuKind kind, int selection)
{
    if (kind == MENU_KIND_VS && selection == SEL_VS_ONLINE) {
        return "Play against other players over the network.";
    }
    return NULL;
}

const char* mnOnline_TakeNotice(void) { return NULL; }

static void enterOnline(OnlineKind kind)
{
    MenuExitData* data = gm_GetCurrentSceneExitData();
    sfxForward();
    gmOnline_SetKind(kind);
    data->pending_mode = GM_ONLINE;
    gm_801A4B60();
}

/* VS Mode > ONLINE goes straight to the Online Hub (mnonlinehub.c), which
 * replaces the five-entry submenu below as the way in. */
void mnOnline_EnterHub(void)
{
    enterOnline(ONLINE_KIND_HUB);
}

/// @brief The retired submenu's think proc (mnmain.c still has its table slot): never reached; if it is, go to the hub.
void mnOnline_Think(UNUSED HSD_GObj* gp)
{
    mnOnline_EnterHub();
}
