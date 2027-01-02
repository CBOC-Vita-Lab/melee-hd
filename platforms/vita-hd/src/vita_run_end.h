/* SPDX-License-Identifier: GPL-3.0-or-later */
/* "The game starts over after the LiveArea": the lines that let a player's log tell "came back" from "was closed while away".  A game the system or
 * the player closes from the home screen writes nothing, so all there is to see is a "to the background" line with no answer after it.  (The idea is
 * Galaxy 3.2.5's port/suspend_watch.h.)  clocks.c writes the lines; vita_log.c looks at the previous run's last lines.  tests/run_end_test.c. */
#ifndef MELEE_HD_VITA_RUN_END_H
#define MELEE_HD_VITA_RUN_END_H

#include <string.h>

#define MELEE_LOG_AWAY "power: to the background"          /* PS button or sleep */
#define MELEE_LOG_BACK "power: back from the background"
#define MELEE_LOG_KEPT "power: no return message"          /* the process went on running, so it was not away after all */

/* `tail`: the end of a log, NUL-terminated.  1 when its last "to the background" line has no "back" (or "went on") line and no FATAL after it. */
static inline int melee_run_ended_away(const char* tail)
{
    const char* away = NULL;
    const char* p = tail;
    while ((p = strstr(p, MELEE_LOG_AWAY)) != NULL) {
        away = p;
        p += sizeof MELEE_LOG_AWAY - 1u;
    }
    return away != NULL && strstr(away, MELEE_LOG_BACK) == NULL && strstr(away, MELEE_LOG_KEPT) == NULL && strstr(away, "FATAL") == NULL;
}

#endif
