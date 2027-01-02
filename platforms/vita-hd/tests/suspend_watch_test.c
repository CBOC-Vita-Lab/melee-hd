/* A suspend report with no resume report: presenting comes back after the process has run for a while (vita_suspend_watch.h). */
#include "vita_suspend_watch.h"
#include <assert.h>
#include <stdio.h>

int main(void)
{
    MeleeSuspendWatch w = { 0u, 0u };
    uint32_t i;
    /* never suspended: never fires */
    for (i = 0; i < 1000u; ++i) assert(!melee_suspend_watch_tick(&w, 0, 0u));
    /* suspended, no resume: fires once, on the last of the ticks */
    for (i = 1; i < MELEE_SUSPEND_STALE_TICKS; ++i) assert(!melee_suspend_watch_tick(&w, 1, 1u));
    assert(melee_suspend_watch_tick(&w, 1, 1u));
    assert(!melee_suspend_watch_tick(&w, 0, 1u));
    /* a resume in time cancels the count, and the next suspend starts from nothing */
    for (i = 0; i < 10u; ++i) assert(!melee_suspend_watch_tick(&w, 1, 2u));
    assert(!melee_suspend_watch_tick(&w, 0, 2u));
    for (i = 1; i < MELEE_SUSPEND_STALE_TICKS; ++i) assert(!melee_suspend_watch_tick(&w, 1, 3u));
    assert(melee_suspend_watch_tick(&w, 1, 3u));
    /* a second suspend report while counting restarts the count */
    for (i = 0; i < 40u; ++i) assert(!melee_suspend_watch_tick(&w, 1, 4u));
    for (i = 1; i < MELEE_SUSPEND_STALE_TICKS; ++i) assert(!melee_suspend_watch_tick(&w, 1, 5u));
    assert(melee_suspend_watch_tick(&w, 1, 5u));
    puts("suspend watch: ok");
    return 0;
}
