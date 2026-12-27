#include "ifnetchat.h"
#ifdef TARGET_PC
#include "forward.h"
#include "pc/net_chat.h"
#include "pc/net.h"
#include <melee/gm/types.h>
#include <dolphin/gx.h>
#include <sysdolphin/baselib/gobj.h>
#include <sysdolphin/baselib/gobjgxlink.h>
#include <sysdolphin/baselib/hsd_3915.h>
#include <sysdolphin/baselib/sislib.h>
#include <melee/lb/lblanguage.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
extern struct GameSceneInfo* gm_804D6720; /* the current scene (gmscene.c) */
static HSD_Text* text;
/* a draw link no screen uses: on 14 the results keep their own texts, which this camera then drew a second time as specks in the corner */
#define CHAT_GXLINK 45
static int entries[2];
static char last[2][192];
/* The banner plate behind a quick-chat line: the dark strip with the orange
 * edge the online menus use (mnonlinehub.c). Only while a line is showing, so
 * the prompt alone stays a plain caption. Never takes input. */
static void drawBanner(UNUSED HSD_GObj* gobj, int pass)
{
    static const GXColor top = { 0x00, 0x04, 0x18, 0xC8 }, bot = { 0x00, 0x00, 0x08, 0xE8 }, edge = { 0xF7, 0x94, 0x1D, 0xFF };
    if (pass != 2 || last[0][0] == '\0') return;
    hsd_80391A04(1.0f, 1.0f, 1);
    GXBegin(0x80, 0, 4);
    GXPosition2f32(-240.0f, -368.0f); GXColor4u8(top.r, top.g, top.b, top.a);
    GXPosition2f32(880.0f, -368.0f); GXColor4u8(top.r, top.g, top.b, top.a);
    GXPosition2f32(880.0f, -420.0f); GXColor4u8(bot.r, bot.g, bot.b, bot.a);
    GXPosition2f32(-240.0f, -420.0f); GXColor4u8(bot.r, bot.g, bot.b, bot.a);
    GXEnd();
    DrawRectangle(-240.0f, -370.0f, 1120.0f, 2.0f, (GXColor*) &edge);
}

/* SIS owns the text's gobj. Preserve its destructor while clearing our
 * handle when scene teardown frees it; never retain a freed scene pointer. */
static void destroy(void* ptr) {
    if (text==ptr) { text=NULL; memset(last,0,sizeof last); }
    HSD_SisLib_803A5A2C(ptr);
}
/* preloadState resets the SIS pool/list without running entity destructors.
 * A VI wait may run us during that reset, and the new pool may reuse the old
 * address. Find the pointer in the current list before dereferencing it and
 * verify ownership rather than mistaking a new scene label for our text. */
static void validate_text(void) {
    if (!text) return;
    for (HSD_Text* current=HSD_SisLib_804D7978; current; current=current->next) {
        if (current==text && current->entity &&
            current->entity->user_data_remove_func==destroy) return;
    }
    text=NULL;
    memset(last,0,sizeof last);
}
void ifNetChat_Free(void) {
    validate_text();
    if (text) HSD_SisLib_803A5CC4(text);
}
void ifNetChat_Update(bool eligible) {
    validate_text();
    /* FontSymbol is cached metadata, not a loaded-font readiness check. */
    static int dbg=-1; if(dbg<0) dbg=getenv("MELEE_NETCHAT_LOG")!=NULL;
    if (dbg && eligible && pc_net_chat_line()[0]) { static int n; if (n++%60==0) fprintf(stderr,"ifnetchat: eligible line '%s' font %p text %p\n",pc_net_chat_line(),(void*)HSD_SisLib_804D1124[0],(void*)text); }
    /* The fight scene loads no SIS font in slot 0 (CSS and menus do), and the other slots hold other tables: when the first line arrives there, load the menu font ourselves. */
    static const int font=0;
    if (!HSD_SisLib_804D1124[0]) {
        if (!(eligible && pc_net_active() && pc_net_chat_line()[0]) || getenv("MELEE_NETCHAT_NOLOAD")) return;
        if (lbLang_IsSavedLanguageUS()) HSD_SisLib_803A62A0(0,"SdMenu.usd","SIS_MenuData");
        else HSD_SisLib_803A62A0(0,"SdMenu.dat","SIS_MenuData");
        if (!HSD_SisLib_804D1124[0]) return;
    }
    static int demo=-1; /* host harness only (MELEE_NETCHAT_DEMO): a fixed phrase, for screenshots */
    if (demo<0) demo=getenv("MELEE_NETCHAT_DEMO")!=NULL;
    eligible=demo || (eligible && pc_net_active());
    if (!text && eligible) {
        int canvas=HSD_SisLib_803A611C(font,NULL,HSD_GOBJ_CLASS_UI,15,0,CHAT_GXLINK,0,25);
        {
            /* the plate is made first so it draws under the text */
            HSD_GObj* plate=GObj_Create(HSD_GOBJ_CLASS_UI,15,0);
            GObj_SetupGXLink(plate,(GObj_RenderFunc) drawBanner,CHAT_GXLINK,0);
        }
        text=HSD_SisLib_803A6754(0,canvas);
        if (!text) return;
        text->default_kerning=1;
        if (text->entity) text->entity->user_data_remove_func=destroy;
        for(int i=0;i<2;i++) {
            /* glyphs are bottom-anchored in the 32-unit line box (mnonlinehub.c):
             * positioned above chromeFooter (y=424..480) and below afterPanel (y=100..358).
             * line 0 is the phrase, line 1 the D-pad prompt */
            float scale=i==0?0.48f:0.34f, top=i==0?374.0f:398.0f;
            /* the character select has its name plates there: the prompt goes into the free strip below the cards */
            if (i==1 && gm_804D6720!=NULL && gm_804D6720->scene_kind==GS_CSS) top=454.0f;
            /* the results: below the frame, off the players' cards */
            if (i==1 && gm_804D6720!=NULL && gm_804D6720->scene_kind==GS_RESULTS) top=463.0f;
            entries[i]=HSD_SisLib_803A6B98(text,40.0f,top+28.3f*scale-31.5f," ");
            HSD_SisLib_803A7548(text,entries[i],scale,scale);
        }
    }
    if (!text) return;
    const char* lines[2]={eligible?(demo?"Kaze: Good game!":pc_net_chat_line()):"",eligible?(demo?"D-PAD: QUICK CHAT":pc_net_chat_prompt()):""};
    for(int i=0;i<2;i++) if(strcmp(last[i],lines[i])) {
        HSD_SisLib_803A70A0(text,entries[i],"%s",lines[i]);
        strncpy(last[i],lines[i],sizeof last[i]-1); last[i][sizeof last[i]-1]=0;
    }
}
#else
void ifNetChat_Update(bool eligible) { (void)eligible; }
void ifNetChat_Free(void) {}
#endif
