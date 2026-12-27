/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef MELEE_HD_VITA_LAG_CORE_H
#define MELEE_HD_VITA_LAG_CORE_H
/* Present governor: keeps the display queue from holding stale pictures.  Pure logic (tests/lag_test.c runs it against a model of the pipeline).
 *
 * The display holds up to two finished pictures behind the one on the panel (vitaGL triple buffering, vsync off in the swap).  At a locked 60 fps the
 * back end swaps one picture per refresh and the panel takes one per refresh; the picture before has been taken when the next is swapped, so `pending`
 * (pictures swapped that the panel has not taken yet, at the moment of a swap) is 0.  After a hitch (a disc read, a shader compile, a slow scene) the
 * back end swaps a burst of pictures; from then on every swap finds one or two of them still waiting, the back end is paced by the panel at exactly the
 * rate the game produces, and that standing queue NEVER drains: every later input reaches the screen one or two refreshes later than before the hitch,
 * until another stall happens to empty it.
 *
 * The cure is to give pictures up, one at a time, while the queue stands.  A queue STANDS when `pending` was at least 1 at each of the last WINDOW
 * swaps (CoDel's rule: the minimum over a window, so a jitter that puts two swaps in one refresh does not count).  The next picture is then drawn but
 * not presented (its copies and passes were already made, they feed later pictures): the queue is one shorter, the window starts again, and the lag is
 * back at its pre-hitch value after one skipped picture per queued one.  Never a picture that carries a movie frame or a black screen.  A back end
 * that is the limit itself (the console's 24 fps today) never has a queue: nothing is ever given up there.
 *
 * A queue that stands again at once was no left-over of a hitch.  When the pictures come close to a refresh's edge, or cost the GPU nearly a whole
 * refresh, one waiting picture is the slack that hides the jitter: giving it up shows the hole, the queue is back a few swaps later, and the next is
 * given up too (HD Settings on the console: 4 to 5 lost pictures a second, a stutter anyone sees, to save 17 ms).  So the governor rests after each
 * queue it has drained: REST swaps, twice as long each time the queue is back soon after the rest, at most REST_MAX.  A hitch still costs what it did
 * (one skipped picture per queued one, all in one run); a screen with jitter costs a few pictures in its first minute and then none. */
#include <stdint.h>

#define MELEE_LAG_WINDOW 6u              /* swaps over which the queue must have stood */
#define MELEE_LAG_GHOST_DROPS 3u         /* a real queue is at most two pictures (triple buffering): if it still stands after this many pictures given up
                                          * the count is wrong (a callback was missed), and the standing part is written off as `ghost` */

#define MELEE_LAG_REST 600u              /* swaps without giving anything up after a drained queue (10 s at 60) */
#define MELEE_LAG_REST_MAX 7200u         /* the longest rest */

typedef struct MeleeLagGov {
    uint32_t window_n, window_min;       /* swaps seen in this window, the smallest pending among them */
    int want_drop;                       /* the window ended with a standing queue: give up the next picture that may be given up */
    uint32_t drops_run;                  /* pictures given up since a window last saw an empty queue */
    uint32_t ghost;                      /* pictures `pending` counts that are not there (a display callback vitaGL never made) */
    uint32_t rest, rest_len;             /* swaps of rest left; how long the last rest was (0: none yet, or long forgotten) */
    uint32_t calm;                       /* swaps since that rest ended */
    uint32_t presented, dropped, max_pending;
} MeleeLagGov;

static inline void melee_lag_init(MeleeLagGov* g) { *g = (MeleeLagGov){ 0 }; g->window_min = 0xFFFFFFFFu; }

static inline void melee_lag_rest(MeleeLagGov* g)
{
    g->rest_len = !g->rest_len ? MELEE_LAG_REST : g->rest_len * 2u < MELEE_LAG_REST_MAX ? g->rest_len * 2u : MELEE_LAG_REST_MAX;
    g->rest = g->rest_len;
    g->calm = 0;
}

/* The back end's present hook, before the swap.  1 = do not present this picture.  `pending` is swaps minus takes; a take that never comes (the display
 * callback is a courtesy of vitaGL, not a guarantee) would leave it one too high for good, so the governor checks its own effect: pictures given up
 * must shorten a real queue.  The caller also sets the takes equal to the swaps after a pause of 3 refreshes without a swap (the display has drained). */
static inline int melee_lag_should_drop(MeleeLagGov* g, uint32_t pending, int droppable)
{
    pending = pending > g->ghost ? pending - g->ghost : 0u;
    if (pending > g->max_pending) g->max_pending = pending;
    if (g->want_drop && droppable) {
        g->want_drop = 0;
        g->window_n = 0;
        g->window_min = 0xFFFFFFFFu;
        ++g->dropped;
        ++g->drops_run;
        return 1;
    }
    if (pending < g->window_min) g->window_min = pending;
    if (g->rest) --g->rest;
    else if (g->rest_len && ++g->calm > 2u * g->rest_len) g->rest_len = 0;   /* a long time without a queue: the next one is a hitch's again */
    if (++g->window_n >= MELEE_LAG_WINDOW) {
        g->want_drop = g->window_min >= 1u && g->rest == 0u;
        if (g->window_min == 0u) {
            if (g->drops_run) melee_lag_rest(g);   /* drained */
            g->drops_run = 0;
        }
        else if (g->drops_run >= MELEE_LAG_GHOST_DROPS) { g->ghost += g->window_min; g->drops_run = 0; g->want_drop = 0; }
        g->window_n = 0;
        g->window_min = 0xFFFFFFFFu;
    }
    ++g->presented;
    return 0;
}

#endif
