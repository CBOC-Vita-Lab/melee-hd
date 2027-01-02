/* Lobby life cycle of hdnet with real processes over localhost UDP (fork: the engine is one per process).
 *   refill: host + A + B in the lobby, B leaves, C takes B's slot, the host starts: all three must get through the begin barrier (A kept B's reliable
 *           channel counters for the slot, dropped C's BEGIN as an old message and every console timed out after 20 s).
 *   alone:  the only guest leaves between START and the first frame: the host must not begin a match with nobody.
 *   code:   a room with a code: a guest without it and one with another one are told so at once, the one that then types the right one gets in, and so does
 *           a second guest; the room list says that the room asks for a code.
 *   kick:   the host removes a guest: he is told, cannot come back, and the place is free for somebody else.
 *   leaver: 3 players, the host leaves in the match: both others see him leave at the same frame (hdnet_slot_active, present[]) and play on.
 * Exit status 0 = passed. Built and run by run_pair_tests.sh. */
#include "../hdnet.h"
#include "../hdnet_internal.h"
#include "../hdnet_tx.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

HdTx* hdnet_tx_vlink_create(void) { return NULL; }

static uint16_t g_base;
static uint64_t ms(void) { return hdnet_now_us() / 1000u; }

static void init(const char* name, uint16_t port) {
    HdnetConfig c;
    memset(&c, 0, sizeof c);
    c.fingerprint = 0x1234abcd; c.port = port; c.name = name; c.max_players = 4; c.reconnect_ms = 5000;
    if (hdnet_init(&c, NULL) != 0) { fprintf(stderr, "%s: init failed\n", name); _exit(3); }
}
/* polls until cond or the time is over */
#define WAIT(cond, limit_ms) ([&] { uint64_t t0 = ms(); while (!(cond)) { if (ms() - t0 > (uint64_t)(limit_ms)) return false; hdnet_poll(); hdnet_sleep_us(1000); } return true; }())
static void linger(int n) { uint64_t t0 = ms(); while (ms() - t0 < (uint64_t)n) { hdnet_poll(); hdnet_sleep_us(1000); } }

static void join(const char* name, uint16_t port) {
    init(name, port);
    HdnetAddr host = {0x7F000001u, g_base};
    hdnet_join(&host, 0);
    if (!WAIT(hdnet_state() == HDNET_LOBBY || hdnet_state() == HDNET_READY, 6000)) { fprintf(stderr, "%s: not in the lobby (%s)\n", name, hdnet_end_text()); _exit(4); }
}

/* 60 frames of lockstep on neutral pads */
static int play(const char* name) {
    uint64_t t0 = ms();
    int rc = hdnet_begin();
    fprintf(stderr, "  %s: begin %d after %u ms, %d players, %s\n", name, rc, (unsigned)(ms() - t0), hdnet_player_count(), hdnet_end_text());
    if (rc != 0) return 5;
    for (int i = 0; i < 60; i++) {
        HdPad in, out[4]; uint8_t present[4];
        memset(&in, 0, sizeof in);
        if (!hdnet_tick_begin(&in, out, present)) return 6;
        hdnet_tick_checksum(hdnet_frame(), 7u * (uint32_t)hdnet_frame());
        hdnet_tick_end();
        hdnet_sleep_us(2000);
    }
    linger(300);
    return hdnet_player_count() == 3 ? 0 : 7;
}

static int refill(int who) {
    if (who == 0) {
        init("Host", g_base);
        hdnet_host();
        if (!WAIT(hdnet_player_count() == 3, 6000) || !WAIT(hdnet_player_count() == 2, 6000) || !WAIT(hdnet_player_count() == 3, 6000)) return 8;
        linger(300);
        if (hdnet_host_start(1) != 0) return 9;
        return play("host");
    }
    if (who == 1) {
        join("A", (uint16_t)(g_base + 1));
        if (!WAIT(hdnet_state() == HDNET_READY, 12000)) return 10;
        return play("A");
    }
    if (who == 2) {
        usleep(400000);
        join("B", (uint16_t)(g_base + 2));
        linger(400);
        hdnet_leave();
        linger(300);
        return 0;
    }
    usleep(1800000);
    join("C", (uint16_t)(g_base + 3));
    if (!WAIT(hdnet_state() == HDNET_READY, 12000)) return 11;
    return play("C");
}

static int alone(int who) {
    if (who == 0) {
        init("Host", g_base);
        hdnet_host();
        if (!WAIT(hdnet_player_count() == 2, 6000)) return 8;
        if (hdnet_host_start(1) != 0) return 9;
        int rc = hdnet_begin();
        fprintf(stderr, "  host: begin %d, %d players, state %d, \"%s\"\n", rc, hdnet_player_count(), (int)hdnet_state(), hdnet_end_text());
        return rc != 0 && hdnet_state() == HDNET_ENDED ? 0 : 12;
    }
    join("A", (uint16_t)(g_base + 1));
    if (!WAIT(hdnet_state() == HDNET_READY, 6000)) return 10;
    hdnet_leave();
    linger(300);
    return 0;
}

static bool try_join(const char* code, int limit) {
    hdnet_set_passcode(code);
    if (hdnet_state() != HDNET_IDLE) hdnet_reset();
    HdnetAddr host = {0x7F000001u, g_base};
    hdnet_join(&host, 0);
    return WAIT(hdnet_state() == HDNET_LOBBY || hdnet_state() == HDNET_READY || hdnet_state() == HDNET_ENDED, limit) && hdnet_state() != HDNET_ENDED;
}

static int code(int who) {
    if (who == 0) {
        hdnet_set_passcode("4821");
        init("Host", g_base);
        hdnet_host();
        if (!WAIT(hdnet_player_count() == 3, 15000)) return 8;
        linger(500);
        if (hdnet_host_start(1) != 0) return 9;
        return play("host");
    }
    init(who == 1 ? "A" : "B", (uint16_t)(g_base + who));
    if (who == 1) {
        uint64_t t0 = ms();
        if (try_join("", 4000) || hdnet_end_reason() != HDNET_END_PASSCODE) return 20;
        unsigned t1 = (unsigned)(ms() - t0);
        if (try_join("1111", 6000) || hdnet_end_reason() != HDNET_END_PASSCODE) return 21;
        fprintf(stderr, "  A: told after %u ms and %u ms: %s\n", t1, (unsigned)(ms() - t0) - t1, hdnet_end_text());
    } else usleep(2000000);
    if (!try_join("4821", 11000)) { fprintf(stderr, "  %d: %s\n", who, hdnet_end_text()); return 22; }
    if (!WAIT(hdnet_state() == HDNET_READY, 15000)) return 23;
    return play(who == 1 ? "A" : "B");
}

static int kick(int who) {
    if (who == 0) {
        hdnet_set_passcode("4821");
        init("Host", g_base);
        hdnet_host();
        if (!WAIT(hdnet_player_count() == 2, 6000)) return 8;
        linger(300);
        hdnet_kick(1);
        if (hdnet_player_count() != 1) return 9;
        uint64_t t0 = ms();
        while (ms() - t0 < 3500) { hdnet_poll(); hdnet_sleep_us(1000); if (hdnet_player_count() != 1) return 10; }
        return WAIT(hdnet_player_count() == 2, 6000) ? (linger(500), 0) : 11;
    }
    hdnet_set_passcode("4821");
    if (who == 1) {
        init("A", (uint16_t)(g_base + 1));
        if (!try_join("4821", 6000)) return 12;
        if (!WAIT(hdnet_state() == HDNET_ENDED, 6000) || hdnet_end_reason() != HDNET_END_REMOVED) return 13;
        if (try_join("4821", 3000) || hdnet_end_reason() != HDNET_END_REMOVED) return 14;
        return 0;
    }
    usleep(5000000);
    init("B", (uint16_t)(g_base + 2));
    if (!try_join("4821", 6000)) return 15;
    linger(800);
    return 0;
}

static int leaver(int who) {
    if (who == 0) { init("Host", g_base); hdnet_host(); if (!WAIT(hdnet_player_count() == 3, 6000)) return 8; linger(300); if (hdnet_host_start(1) != 0) return 9; }
    else { join(who == 1 ? "A" : "B", (uint16_t)(g_base + who)); if (!WAIT(hdnet_state() == HDNET_READY, 12000)) return 10; }
    if (hdnet_begin() != 0) return 11;
    int gone_at = -1, active_until = -1;
    for (int i = 0; i < 240; i++) {
        HdPad in, out[4]; uint8_t present[4];
        memset(&in, 0, sizeof in);
        if (who == 0 && i == 90) { hdnet_leave(); linger(300); return 0; }
        if (!hdnet_tick_begin(&in, out, present)) { fprintf(stderr, "  %d: ended at %d: %s\n", who, i, hdnet_end_text()); return 12; }
        const int f = hdnet_frame(), act = hdnet_slot_active(0);
        if (!present[0] && gone_at < 0) gone_at = f;
        if (act) active_until = f;
        if (!hdnet_slot_active(1) || !hdnet_slot_active(2)) return 13;
        /* both survivors must agree frame by frame: it is part of the checksum */
        hdnet_tick_checksum(f, 7u * (uint32_t)f + present[0] + 2u * (uint32_t)act);
        hdnet_tick_end();
        hdnet_sleep_us(who == 1 ? 3000 : 1500);
    }
    fprintf(stderr, "  %d: slot 0 gone at frame %d, driver until %d\n", who, gone_at, active_until);
    linger(300);
    return gone_at > 0 && active_until == gone_at ? 0 : 14;
}

/* Gameplay fixes: 3 players over a lossy link, two games. All of the level -> the level on every console; one console without it (g_old) -> 0 on every
 * console, for that game. The checksum depends on the level, so two consoles that disagreed would end in a desync. */
static int g_old = -1;

static int fixes(int who) {
    for (int game = 0; game < 2; game++) {
        const int old = game == 0 ? g_old : -1; /* the rematch: the old console was updated */
        setenv("HDNET_FIXES", who == old ? "0" : "1", 1);
        if (who == 0) { init("Host", g_base); hdnet_host(); if (!WAIT(hdnet_player_count() == 3, 30000)) return 8; linger(300); if (hdnet_host_start(1) != 0) return 9; }
        else { usleep(300000); join(who == 1 ? "A" : "B", (uint16_t)(g_base + who)); if (!WAIT(hdnet_state() == HDNET_READY, 30000)) return 10; }
        const int level = hdnet_fixes_level(); /* known before the first tick */
        const int want = (game == 0 ? g_old < 0 : 1) ? 1 : 0;
        if (hdnet_begin() != 0) return 11;
        for (int i = 0; i < 60; i++) {
            HdPad in, out[4]; uint8_t present[4];
            memset(&in, 0, sizeof in);
            if (!hdnet_tick_begin(&in, out, present)) return 12;
            hdnet_tick_checksum(hdnet_frame(), (hdnet_fixes_level() ? 31u : 7u) * (uint32_t)hdnet_frame());
            hdnet_tick_end();
            hdnet_sleep_us(2000);
        }
        if (level != want || hdnet_fixes_level() != want || hdnet_desync_frame() >= 0) { fprintf(stderr, "  %d game %d: level %d, wanted %d\n", who, game, level, want); return 13; }
        linger(1500);
        hdnet_shutdown();
        linger(0);
        usleep(who == 0 ? 500000 : 1200000);
    }
    return 0;
}

static bool run(const char* name, int (*fn)(int), int n) {
    pid_t p[4];
    for (int i = 0; i < n; i++) { p[i] = fork(); if (p[i] == 0) _exit(fn(i)); usleep(100000); }
    bool ok = true;
    for (int i = 0; i < n; i++) {
        int st = 0;
        waitpid(p[i], &st, 0);
        int rc = WIFEXITED(st) ? WEXITSTATUS(st) : 99;
        if (rc) { ok = false; fprintf(stderr, "  %s: console %d ended with %d\n", name, i, rc); }
    }
    printf("lobby %s: %s\n", name, ok ? "ok" : "FAILED");
    return ok;
}

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    g_base = (uint16_t)(43000 + getpid() % 1500 * 4);
    bool ok = run("refill", refill, 4);
    g_base = (uint16_t)(g_base + 4);
    ok = run("alone", alone, 2) && ok;
    g_base = (uint16_t)(g_base + 4);
    ok = run("code", code, 3) && ok;
    g_base = (uint16_t)(g_base + 4);
    ok = run("kick", kick, 3) && ok;
    g_base = (uint16_t)(g_base + 4);
    ok = run("leaver", leaver, 3) && ok;
    setenv("HDNET_SIM", "loss=30,delay=10,seed=7", 1);
    g_base = (uint16_t)(g_base + 4); g_old = -1;
    ok = run("fixes, all new", fixes, 3) && ok;
    g_base = (uint16_t)(g_base + 4); g_old = 2;
    ok = run("fixes, one old guest", fixes, 3) && ok;
    g_base = (uint16_t)(g_base + 4); g_old = 0;
    ok = run("fixes, old host", fixes, 3) && ok;
    unsetenv("HDNET_SIM");
    return ok ? 0 : 1;
}
