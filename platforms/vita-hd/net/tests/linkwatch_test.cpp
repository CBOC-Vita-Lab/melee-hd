/* The Wi-Fi link watch's decision (vlink/np_linkwatch.h), one look a second as vlink_vita.cpp makes them. Exit status 0 = passed. */
#include "../vlink/np_linkwatch.h"
#include <stdio.h>

static int bad;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "linkwatch_test: line %d: %s\n", __LINE__, #c); bad = 1; } } while (0)

/* Wi-Fi away for `down` looks; the look (1-based) at which the link is declared lost, 0 = never */
static int lost_at(int down, bool inMatch) {
    VlinkWatch::WifiWatch w;
    uint64_t t = 5000000;
    for (int i = 1; i <= down; i++, t += 1000000)
        if (w.Look(false, inMatch, t)) return i;
    CHECK(!w.Look(true, inMatch, t));
    CHECK(w.GraceLeftMs(t) == -1 && w.strikes == 0);
    return 0;
}

int main(void) {
    CHECK(lost_at(1, false) == 0);
    CHECK(lost_at(30, false) == 2);       /* lobby and menus: unchanged */
    CHECK(lost_at(8, true) == 0);         /* a short drop in a match is waited out */
    CHECK(lost_at(15, true) == 0);
    CHECK(lost_at(30, true) == 16);       /* first look + 15 s */
    VlinkWatch::WifiWatch w;
    CHECK(w.GraceLeftMs(0) == -1);
    CHECK(!w.Look(false, true, 1000000));
    CHECK(w.GraceLeftMs(6000000) == 10000);
    CHECK(w.GraceLeftMs(60000000) == 0);
    CHECK(!w.Look(false, true, 2000000));
    CHECK(w.Look(false, false, 3000000));  /* the match ended while the Wi-Fi was away */
    /* the socket check (times in us, totals of datagrams heard and of send errors) */
    VlinkWatch::SocketCheck s;
    CHECK(!s.Step(1, 5, 5, true));         /* never armed: nothing happens */
    s.Arm(0, 10, 0);
    for (uint64_t u = 0; u <= 60000000; u += 16000) CHECK(!s.Step(u, 10 + (unsigned)(u / 50000), 0, true)); /* a good socket */
    CHECK(!s.armed);
    s.Arm(0, 10, 0);                        /* deaf: reopened after 2 s, again every 2 s, given up after 30 s */
    int n = 0;
    uint64_t first = 0;
    for (uint64_t u = 0; u <= 60000000; u += 16000)
        if (s.Step(u, 10, 0, true)) { if (!n++) first = u; }
    CHECK(first >= 2000000 && first < 2100000 && n >= 12 && n <= 15 && !s.armed);
    s.Arm(0, 10, 0);                        /* failing sends, while it still hears: reopened after 1 s */
    CHECK(!s.Step(500000, 20, 3, true) && s.armed);
    CHECK(s.Step(1000000, 30, 6, true));
    CHECK(!s.Step(1400000, 40, 6, true) && !s.armed);
    if (!bad) puts("linkwatch_test: passed");
    return bad;
}
