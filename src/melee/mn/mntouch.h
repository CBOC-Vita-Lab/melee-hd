/* PC / Vita only: the touch screen in Melee's menus (mntouch.c). */
#ifndef MELEE_MN_MNTOUCH_H
#define MELEE_MN_MNTOUCH_H

#include <stdbool.h>
#include <Runtime/platform.h>
#include <dolphin/pad.h>
#include <sysdolphin/baselib/forward.h>

/* Everything a tap does is a press on this console's own controller: a tapped row walks the menu's cursor there and confirms, a tapped fighter or stage
 * moves the hand there.  So menus keep their sounds and rules, and an online session stays in step (only the pad travels).
 *
 * Places are in the 640x480 space of the menus (x 0..640 is the original picture; a wide picture shows about -144..784). */

/* A screen that lists things calls Begin once a frame, then one call for each thing it shows.  A later rectangle lies on top of an earlier one. */
void mnTouch_Begin(void);
void mnTouch_Row(float x, float y, float w, float h, bool selected, u32 press); /* the d-pad walks there, then `press` (PAD_BUTTON_*, 0: only select) */
void mnTouch_RowPart(float x, float w, u32 press);                              /* the same row again: this part of it does something else */
void mnTouch_Tab(float x, float y, float w, float h, bool selected);            /* L / R walk there */
void mnTouch_Button(float x, float y, float w, float h, u32 press);             /* presses it at once */

/* Nothing to list: a tap anywhere presses this (the results).  Every frame; any other screen comes first. */
void mnTouch_Anywhere(u32 press);
/* A page that listed nothing this frame still goes back by a tap on its name at the top. */
void mnTouch_BackTab(void);

/* A screen with a free cursor (character select, stage select) takes the taps itself and steers. */
bool mnTouch_TakeTap(float* x, float* y);            /* call every frame: it also tells the pad side that the taps belong to this screen */
void mnTouch_Drive(int stick_x, int stick_y, u32 press); /* once a frame: for one pad sample */
int mnTouch_Delay(void);                             /* frames between a press and its effect: 1, online the input delay on top */
bool mnTouch_PadBusy(void);                          /* the player used a button or a stick: a steering screen gives up */
bool mnTouch_ToCanvas(HSD_CObj* cobj, float wx, float wy, float wz, float* x, float* y);
bool mnTouch_ToWorld(HSD_CObj* cobj, float wz, float x, float y, float* wx, float* wy);

/* A list of steps for a free cursor.  Glide moves the tracked point to (x, y); its owner says where the point is and how fast the stick moves it. */
typedef struct MnTouchStep { u8 kind; u8 mode; u16 press; float x, y; } MnTouchStep;
enum { MNT_GLIDE, MNT_PRESS, MNT_HOLD };
typedef struct MnTouchPlan {
    MnTouchStep step[6];
    int n, at, t, still;
    float sent[24][2];
    int sent_at;
} MnTouchPlan;
void mnTouch_PlanClear(MnTouchPlan* p);
void mnTouch_PlanAdd(MnTouchPlan* p, int kind, int mode, float x, float y, u32 press);
bool mnTouch_PlanActive(const MnTouchPlan* p);
int mnTouch_PlanMode(const MnTouchPlan* p); /* the mode of a glide in progress, else -1 */
/* One frame.  (x, y): where the point is now; stick_for(want, &stick): the stick throw that moves it by `want` a frame; returns the step it makes. */
void mnTouch_PlanRun(MnTouchPlan* p, float x, float y, float (*stick_for)(float want, float* stick), bool per_axis);

/* The platform's PADRead, once a sample, after the player's own input is in st (the local player's pad). */
void mnTouch_Pads(PADStatus* st);

#endif
