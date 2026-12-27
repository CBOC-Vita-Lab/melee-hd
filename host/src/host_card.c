/* melee_host32: memory card. No card is ever present (CARD_RESULT_NOCARD): the game's own
 * "no memory card" handling runs and the match boots with default rules/unlocks.
 * Every CARD entry point is a generated stub (gen_stubs.py) returning CARD_RESULT_NOCARD (-3). */
#include <dolphin/card.h>
#include <stdbool.h>

static bool s_present;
void aurora_card_set_present(bool p) { (void)p; s_present = false; }
bool aurora_card_is_present(void) { return s_present; }
void aurora_card_set_callback_dispatch(void (*d)(CARDCallback, s32, s32)) { (void)d; }

/* Referenced by src/sysdolphin/baselib/card.c (x86-64 links the whole object; armhf's gc-sections happened to drop it). */
s32 CARDRead(const CARDFileInfo* fileInfo, void* addr, s32 length, s32 offset) { (void)fileInfo; (void)addr; (void)length; (void)offset; return CARD_RESULT_NOCARD; }
s32 CARDWrite(const CARDFileInfo* fileInfo, const void* addr, s32 length, s32 offset) { (void)fileInfo; (void)addr; (void)length; (void)offset; return CARD_RESULT_NOCARD; }
