/* SPDX-License-Identifier: GPL-3.0-or-later */
/* PORT: see lbsimshortcuts.h. */
#include "lbsimshortcuts.h"

#include <stdlib.h>
#include <dolphin/os.h>

__attribute__((weak)) extern bool pc_net_deterministic(void);
extern void mpLib_SimShortcutsChanged(uint32_t old_mask, uint32_t new_mask);

uint32_t g_sim_shortcuts = SIM_SC_DEFAULT;
static int s_env_read;
static uint32_t s_env_mask = SIM_SC_DEFAULT;

static uint32_t sim_shortcuts_env(void)
{
    if (!s_env_read) {
        s_env_read = 1;
#ifndef MELEE_VITA_RELEASE
        {
            const char* e = getenv("MELEE_SIM_SHORTCUTS");
            if (e != NULL && e[0] != '\0') {
                char* end;
                unsigned long v = strtoul(e, &end, 0);
                if (end != e) {
                    /* "1" = every shortcut; anything else (0, 0x24, 36, ...) is the bit mask itself */
                    s_env_mask = (e[0] == '1' && e[1] == '\0') ? SIM_SC_ALL : (uint32_t) v & SIM_SC_ALL;
                }
            }
        }
#endif
    }
    return s_env_mask;
}

void pc_sim_shortcuts_refresh(void)
{
    uint32_t m = sim_shortcuts_env();
    if (pc_net_deterministic != NULL && pc_net_deterministic()) {
        m &= SIM_SC_NET_SAFE;
    }
    if (m != g_sim_shortcuts) {
        uint32_t old = g_sim_shortcuts;
        g_sim_shortcuts = m;
        mpLib_SimShortcutsChanged(old, m);
        OSReport("[sim] shortcuts 0x%02x -> 0x%02x\n", (unsigned) old, (unsigned) m);
    }
}
