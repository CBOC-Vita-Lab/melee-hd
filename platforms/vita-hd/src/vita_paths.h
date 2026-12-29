/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Where Melee HD keeps its files on the Vita.  Every path of the platform layer comes from here. */
#ifndef MELEE_HD_VITA_PATHS_H
#define MELEE_HD_VITA_PATHS_H

#ifndef MELEE_HD_ROOT
#define MELEE_HD_ROOT "ux0:data/melee-hd"
#endif

/* The player's own game, in one of two layouts (see docs/DISC.md):
 *   raw ISO     ux0:data/melee-hd/GALE01.iso            (1,459,978,240 bytes, NTSC-U 1.02)
 *   cooked tree ux0:data/melee-hd/game/{sys,files}/...  (tools/cook_melee.py; Dolphin "Extract Entire Disc" also works)
 * PS TV / USB storage (uma0:, imc0:) and the legacy melee-Vita locations are also searched automatically. */
#define MELEE_HD_DISC_ISO             MELEE_HD_ROOT "/GALE01.iso"
#define MELEE_HD_DISC_ISO_UMA0        "uma0:data/melee-hd/GALE01.iso"
#define MELEE_HD_DISC_ISO_IMC0        "imc0:data/melee-hd/GALE01.iso"
#define MELEE_HD_DISC_ISO_LEGACY      "ux0:data/melee/GALE01.iso"
#define MELEE_HD_DISC_ISO_UMA0_LEGACY "uma0:data/melee/GALE01.iso"
#define MELEE_HD_GAME_DIR             MELEE_HD_ROOT "/game"
#define MELEE_HD_GAME_DIR_UMA0        "uma0:data/melee-hd/game"
#define MELEE_HD_GAME_DIR_IMC0        "imc0:data/melee-hd/game"
#define MELEE_HD_MODS_DIR             MELEE_HD_ROOT "/mods"      /* drop-in mods (skins, audio, stages, balance): wins over overlay/ */
#define MELEE_HD_MODS_DIR_UMA0        "uma0:data/melee-hd/mods"
#define MELEE_HD_OVERLAY_DIR          MELEE_HD_ROOT "/overlay"   /* legacy fallback: a file here replaces the disc's file of the same path */
#define MELEE_HD_SAVE_DIR             MELEE_HD_ROOT "/save"
#define MELEE_HD_SETTINGS             MELEE_HD_ROOT "/settings.bin"
#define MELEE_HD_CONFIG_TXT           MELEE_HD_ROOT "/config.txt"  /* tester switches, key=value per line */
#define MELEE_HD_CONTROLS             MELEE_HD_ROOT "/control-settings.bin"
#define MELEE_HD_LOG                  MELEE_HD_ROOT "/melee-hd.log"
#define MELEE_HD_LOG_PREV             MELEE_HD_ROOT "/melee-hd.log.prev"

#endif
