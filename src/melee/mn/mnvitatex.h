/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef MN_VITA_TEX_H
#define MN_VITA_TEX_H
#include <sysdolphin/baselib/forward.h>
#ifdef __cplusplus
extern "C" {
#endif
void melee_vita_tex_scan(HSD_JObj* root, const char* tag); /* host dev tool, see mnvitatex.c */
void melee_vita_tex_patch_pause(HSD_JObj* root); /* repaint the pause overlay button plates from the live mapping */
void melee_vita_tex_patch_options(HSD_JObj* root);
void melee_vita_tex_patch_snap(HSD_JObj* root, int in_arrows);
#ifdef __cplusplus
}
#endif
#endif
