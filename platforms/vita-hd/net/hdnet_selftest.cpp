/* hdnet self-test without the game: a synthetic deterministic "game" driven through the same per-tick entry points as
 * the real hooks (hdnet_tick_begin / checksum / end / scene_hold). Several processes (fork) play each other over
 * localhost UDP with a simulated link. Exit status 0 = every process finished with identical per-frame checksums.
 *   hdnet_selftest <players> <frames> [spectators] [scenario]   (HDNET_SIM sets the link; scenario: none|pause|desync|leave|leave_relay) */
#include "hdnet.h"
#include "hdnet_internal.h"
#include "hdnet_tx.h"

#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>
#include <string>

extern "C" void hdnet_test_mute_peer(int slot, int on);
static uint32_t rng_s;
static uint32_t rnd() { rng_s ^= rng_s << 13; rng_s ^= rng_s >> 17; rng_s ^= rng_s << 5; return rng_s; }
static uint32_t mix(uint32_t h, const void* d, size_t n) { const uint8_t* b = (const uint8_t*)d; while (n--) h = (h ^ *b++) * 16777619u; return h; }

static int g_chat_rx;
static void on_chat(int from, int phrase, const char* text, void*) { (void)from; (void)phrase; (void)text; g_chat_rx++; }
static int g_events[16];
static void on_event(int ev, int, void*) { if (ev < 16) g_events[ev]++; }

static int player(int idx, int nplayers, int frames, int nspec, const char* scenario, int is_spec, int specidx) {
    uint16_t base = 42000;
    HdnetConfig cfg;
    memset(&cfg, 0, sizeof cfg);
    cfg.fingerprint = 0x1234abcd;
    cfg.port = (uint16_t)(base + (is_spec ? 10 + specidx : idx));
    char nm[16];
    snprintf(nm, sizeof nm, is_spec ? "spec%d" : "p%d", is_spec ? specidx : idx);
    cfg.name = nm;
    cfg.max_players = nplayers;
    cfg.max_spectators = nspec;
    cfg.delay = getenv("T_DELAY") ? atoi(getenv("T_DELAY")) : 0;
    cfg.reconnect_ms = 8000;
    HdnetCallbacks cb;
    memset(&cb, 0, sizeof cb);
    cb.on_chat = on_chat;
    cb.on_event = on_event;
    if (hdnet_init(&cfg, &cb) != 0) { fprintf(stderr, "init failed\n"); return 3; }
    HdnetAddr host = {0x7F000001u, base};
    if (idx == 0 && !is_spec) {
        hdnet_host();
        uint64_t t0 = hdnet_now_us();
        for (;;) {
            hdnet_poll();
            HdnetPeerInfo pi;
            int n = 0;
            for (int i = 0; i < 4; i++) n += hdnet_peer_info(i, &pi);
            int ns = 0;
            for (int i = 0; i < nspec; i++) ns += hdnet_peer_info(0x80 | i, &pi);
            if (n >= nplayers && ns >= nspec) break;
            if (hdnet_now_us() - t0 > 10000000ull) { fprintf(stderr, "host: lobby timeout\n"); return 4; }
            hdnet_sleep_us(1000);
        }
        if (hdnet_host_start(0xC0FFEE) != 0) return 5;
    } else {
        hdnet_join(&host, is_spec);
        uint64_t t0 = hdnet_now_us();
        while (hdnet_state() != HDNET_READY) {
            hdnet_poll();
            if (hdnet_state() == HDNET_ENDED) { fprintf(stderr, "p%d: ended in lobby: %s\n", idx, hdnet_end_text()); return 6; }
            if (hdnet_now_us() - t0 > 10000000ull) { fprintf(stderr, "p%d: join timeout\n", idx); return 7; }
            hdnet_sleep_us(1000);
        }
    }
    /* lobby chat while waiting */
    if (!is_spec) hdnet_chat_phrase(idx + 1);
    if (hdnet_begin() != 0) { fprintf(stderr, "p%d: begin failed %s\n", idx, hdnet_end_text()); return 8; }
    rng_s = 0x9e3779b9u * (uint32_t)(is_spec ? 77 + specidx : idx + 1);
    uint32_t state = hdnet_seed();
    int scene = 0, scene_ticks = 0, asked = 0;
    int ask_at = is_spec ? 100 : 200 + (int)(rnd() % 60); /* "load time" differs per machine; a spectator is ready early */
    HdPad out[4];
    uint8_t present[4];
    int32_t f = 0;
    for (;;) {
        if (hdnet_state() == HDNET_ENDED) break;
        f = hdnet_frame();
        if (f >= frames) break;
        HdPad local;
        memset(&local, 0, sizeof local);
        if ((rnd() & 15) == 0) { local.button = (uint16_t)(rnd() & 0x0F0F); local.sx = (int8_t)(rnd() % 160 - 80); local.sy = (int8_t)(rnd() % 160 - 80); }
        if (!hdnet_tick_begin(&local, out, present)) break;
        /* the "simulation" */
        for (int p = 0; p < 4; p++) if (present[p]) state = mix(state, &out[p], 8);
        state = state * 1664525u + 1013904223u;
        state = mix(state, &scene, sizeof scene);
        if (strcmp(scenario, "desync") == 0 && idx == 1 && f == 400) state ^= 0x1; /* one machine diverges */
        hdnet_tick_checksum(f, state);
        if (strcmp(scenario, "pause") == 0 && idx == 1 && f == 500) { fprintf(stderr, "p1 pausing 3 s\n"); usleep(3000000); }
        /* leave_relay: the leaver stops sending to the player in slot 1 one frame before it leaves (run with T_DELAY=3) (its last inputs AND its BYE never reach that one): slot 1 must
         * get them forwarded by the other players (P_RELAY) and play on with everybody else */
        if (strcmp(scenario, "leave_relay") == 0 && idx == nplayers - 1 && f == 299 && nplayers > 2) hdnet_test_mute_peer(1, 1);
        if ((strcmp(scenario, "leave") == 0 || strcmp(scenario, "leave_relay") == 0) && idx == nplayers - 1 && f == 300 && nplayers > 2) {
            hdnet_leave();
            /* the leaver's console keeps running its menus for a moment: the (simulated) network still delivers what is in flight */
            uint64_t t0 = hdnet_now_us();
            while (hdnet_now_us() - t0 < 300000ull) { hdnet_poll(); hdnet_sleep_us(1000); }
            hdnet_shutdown();
            return 0;
        }
        if (!is_spec && f % 120 == 60 && idx == 0) hdnet_chat_phrase(5);
        scene_ticks++;
        hdnet_tick_end();
        if (scene_ticks >= ask_at || asked) {
            asked = 1;
            if (!hdnet_scene_hold()) { scene++; scene_ticks = 0; asked = 0; ask_at = is_spec ? 100 : 200 + (int)(rnd() % 60); }
        }
        hdnet_sleep_us(1000); /* ~"render" */
    }
    const HdnetState last_state = hdnet_state();
    {   /* the console keeps running its menus for a moment after the match: the (simulated) network still delivers what is in flight */
        uint64_t t0 = hdnet_now_us();
        while (hdnet_now_us() - t0 < 300000ull) { hdnet_poll(); hdnet_sleep_us(1000); }
    }
    HdnetStats st;
    hdnet_stats(&st);
    fprintf(stderr, "%s%d: frame %d scenes %d state %08x end=%d delay=%d rtt=%d jit=%d stalls=%u stall_ms=%u max=%u resent=%u chat_rx=%d lead=%d\n",
        is_spec ? "spec" : "p", is_spec ? specidx : idx, f, scene, state, hdnet_end_reason(), st.delay_frames, st.rtt_ms, st.jitter_ms,
        st.stalls, st.stall_ms, st.max_stall_ms, st.resent, g_chat_rx, st.lead_x100);
    int end = hdnet_end_reason();
    if (strcmp(scenario, "desync") == 0) { hdnet_shutdown(); return end == HDNET_END_DESYNC ? 0 : 9; }
    if (strcmp(scenario, "leave") == 0 || strcmp(scenario, "leave_relay") == 0) {
        /* H7: one player of 3-4 left at frame 300: everybody else plays on to the end, nobody splits off */
        hdnet_shutdown();
        if (nplayers > 2 && !is_spec && (end != 0 || f < frames)) { fprintf(stderr, "p%d: the room split after the leave (end %d at frame %d)\n", idx, end, f); return 11; }
        if (nplayers > 2 && !is_spec && last_state != HDNET_RUNNING) { fprintf(stderr, "p%d: still 'reconnecting' to the player who left (state %d)\n", idx, last_state); return 12; }
        return 0;
    }
    hdnet_shutdown();
    return end == 0 ? 0 : 10;
}

int main(int argc, char** argv) {
    int n = argc > 1 ? atoi(argv[1]) : 2;
    int frames = argc > 2 ? atoi(argv[2]) : 1200;
    int nspec = argc > 3 ? atoi(argv[3]) : 0;
    const char* scen = argc > 4 ? argv[4] : "none";
    pid_t pids[8];
    int total = n + nspec;
    for (int i = 0; i < total; i++) {
        pid_t p = fork();
        if (p == 0) {
            char path[64];
            snprintf(path, sizeof path, "/tmp/hdnet_ck.%d", i);
            setenv("HDNET_CK_LOG", path, 1);
            if (i >= n) usleep(300000); /* spectators join after the lobby is up */
            _exit(player(i < n ? i : 0, n, frames, nspec, scen, i >= n, i - n));
        }
        pids[i] = p;
        if (i == 0) usleep(100000);
    }
    int bad = 0;
    for (int i = 0; i < total; i++) { int st; waitpid(pids[i], &st, 0); int rc = WIFEXITED(st) ? WEXITSTATUS(st) : 99; if (rc) { fprintf(stderr, "child %d rc=%d\n", i, rc); bad = 1; } }
    /* compare checksum logs over the common prefix of each pair (spectators and early leavers are shorter) */
    for (int i = 1; i < total; i++) {
        char a[64], b[64];
        snprintf(a, sizeof a, "/tmp/hdnet_ck.0"); snprintf(b, sizeof b, "/tmp/hdnet_ck.%d", i);
        FILE* fa = fopen(a, "r"); FILE* fb = fopen(b, "r");
        if (!fa || !fb) { fprintf(stderr, "missing checksum log %d\n", i); bad = 1; continue; }
        char la[64], lb[64];
        long lines = 0, diff = -1;
        while (fgets(la, sizeof la, fa) && fgets(lb, sizeof lb, fb)) { lines++; if (strcmp(la, lb) && diff < 0) diff = lines; }
        fprintf(stderr, "compare p0 vs %d: %ld common frames, %s\n", i, lines, diff < 0 ? "identical" : "DIFFERENT");
        if (diff >= 0 && strcmp(scen, "desync")) bad = 1;
        if (lines < 100 && strcmp(scen, "desync")) { bad = 1; }
        fclose(fa); fclose(fb);
    }
    fprintf(stderr, bad ? "SELFTEST FAIL\n" : "SELFTEST OK\n");
    return bad;
}
