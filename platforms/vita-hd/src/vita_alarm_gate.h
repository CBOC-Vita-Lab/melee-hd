/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef MELEE_HD_VITA_ALARM_GATE_H
#define MELEE_HD_VITA_ALARM_GATE_H
/* The gate in front of the alarm walk at OSRestoreInterrupts(TRUE) (os.c).  The walk reads the display count and the clock, so doing it on every
 * restore cost the game thread (hd/hsdwalk 92ae86f): it runs when a disc completion is pending and otherwise on every 16th restore.
 *
 * The gate is NOT a place a frame clock may be waited on: after the pace wait wakes at a refresh the next restore is only the 16th one with
 * probability 1/16, so the pad sampler's alarm (due at exactly that refresh) was missed 15 times in 16 and the scene loop slept one more refresh
 * (16.7 ms of input lag, and a late tick the pacer then forgave).  Every place that WAITS for the display count to move therefore runs the walk
 * itself right after it wakes (pc_os_wait_alarm, VIWaitForRetrace); the gate only serves the polls in between. */
typedef struct MeleeAlarmGate { unsigned calls; } MeleeAlarmGate;

/* One OSRestoreInterrupts(TRUE) at depth 0: 1 = walk the alarms now. */
static inline int melee_alarm_gate_due(MeleeAlarmGate* g, int dvd_pending)
{
    return dvd_pending || (++g->calls & 15u) == 0;
}
#endif
