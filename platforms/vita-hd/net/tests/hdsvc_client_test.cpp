/* Host test of the hdsvc client (the online screens' oc_* interface) against the local copy of the server (fake runner).
 * usage: hdsvc_client_test BASE_URL DATA_DIR NAME [partner]   exits 0 when every step passed. With "partner" it also queues for an unranked match. */
#define friend friend_
#include "../contract/online_client.h"
#undef friend
#include "../hdsvc.h"
#include "../hdnet_rules.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <unistd.h>
#include <time.h>

static int fails = 0;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %s:%d ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } else { printf("ok   "); printf(__VA_ARGS__); printf("\n"); } } while (0)

static long ms() { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1000L + t.tv_nsec / 1000000L; }
template <class F> static bool until(int timeoutMs, F f) { long t0 = ms(); while (ms() - t0 < timeoutMs) { oc_tick(); if (f()) return true; usleep(5000); } return false; }

int main(int argc, char** argv) {
    if (argc < 4) return 2;
    const char* base = argv[1]; const char* dir = argv[2]; const char* name = argv[3];
    bool partner = argc > 4;
    hdsvc_configure(base, "0.1.0", "0123456789abcdef", dir);
    oc_status_request();
    CHECK(until(5000, [] { return oc_status()->state == OC_READY; }), "status ready (online=%d)", oc_status()->online);
    CHECK(!oc_account()->registered, "fresh dir has no account");
    oc_register(name);
    CHECK(until(8000, [] { return oc_op() != OC_LOADING; }) && oc_op() == OC_READY, "register %s -> op=%d err=%s", name, (int)oc_op(), oc_op() == OC_ERROR ? oc_error() : "");
    CHECK(oc_account()->registered && strlen(oc_account()->code) > 4, "account code %s", oc_account()->code);
    oc_profile_request(0);
    CHECK(until(5000, [] { return oc_profile()->state != OC_LOADING; }) && oc_profile()->state == OC_READY && oc_profile()->tier == OC_TIER_UNRANKED, "own profile unranked (%s)", oc_profile()->name);
    oc_friends_request();
    CHECK(until(5000, [] { return oc_friends()->state == OC_READY; }), "friends list");
    oc_board_request(OC_BOARD_SEASON, -1);
    CHECK(until(5000, [] { return oc_board()->state == OC_READY; }), "season board (%d rows)", oc_board()->count);
    oc_matches_request();
    CHECK(until(5000, [] { return oc_matches()->state == OC_READY; }), "match history (%d)", oc_matches()->count);
    oc_conntest_start();
    CHECK(until(5000, [] { return oc_conntest()->done; }) && oc_conntest()->step[OC_CT_SERVER] == OC_STEP_OK, "connection test: %s", oc_conntest()->verdict);

    if (!partner) {
        /* 1. Rename cooldown must be 0 right after sign-up (not an absolute epoch ms), then <= 24h after renaming. */
        CHECK(oc_account()->rename_allowed_ms == 0, "fresh account can rename immediately (rename_allowed_ms=%lld)", (long long)oc_account()->rename_allowed_ms);
        {
            char newname[16];
            snprintf(newname, sizeof newname, "%.8sR", name);
            oc_rename(newname);
            CHECK(until(8000, [] { return oc_op() != OC_LOADING; }) && oc_op() == OC_READY, "rename to %s -> op=%d err=%s", newname, (int)oc_op(), oc_op() == OC_ERROR ? oc_error() : "");
            CHECK(strcmp(oc_account()->name, newname) == 0, "account name updated (%s)", oc_account()->name);
            CHECK(oc_account()->rename_allowed_ms > 0 && oc_account()->rename_allowed_ms <= 24LL * 3600 * 1000 + 60000,
                  "rename cooldown remaining is accurate (%lld ms)", (long long)oc_account()->rename_allowed_ms);
        }
        /* 2. Region update persists through PUT /v1/me without triggering rename cooldown. */
        hdsvc_set_region(4);
        CHECK(until(8000, [] { return oc_op() != OC_LOADING; }) && oc_op() == OC_READY && oc_account()->region == 4,
              "region updated to EU (region=%d)", oc_account()->region);

        /* 3. Competitive room encodes Frozen Stadium + UCF in ruleset token (matching FS badge). */
        OcRoomCreate c; memset(&c, 0, sizeof c); c.visibility = OC_PUBLIC; c.mode = OC_MODE_1V1; c.max_players = 2; c.max_spectators = 2;
        c.ruleset = 0; c.badges = OC_BADGE_UCF | OC_BADGE_FROZEN | OC_BADGE_STOCKS;
        oc_room_create(&c);
        CHECK(until(8000, [] { return oc_op() != OC_LOADING; }) && oc_op() == OC_READY && oc_room()->state == OC_READY, "room create -> %s", oc_room()->code);
        {
            HdnetRules rr;
            int parsed_r = hdnet_rules_parse(oc_room()->ruleset_token, &rr);
            CHECK(parsed_r == 1 && rr.ucf == 1 && rr.opt[0] == 1, "competitive ruleset carries UCF+FS (%s)", oc_room()->ruleset_token);
        }
        CHECK(oc_room()->you_host && oc_room()->member_count == 1, "host, 1 member");
        oc_room_chat_send("hello room");
        CHECK(until(5000, [] { return oc_room()->chat_count > 0; }), "own chat line comes back (%d lines)", oc_room()->chat_count);
        { OcRoomCreate u; memset(&u, 0, sizeof u); snprintf(u.name, sizeof u.name, "Renamed room"); u.visibility = OC_PUBLIC; u.max_spectators = 1; u.max_players = 2;
          oc_room_update(&u);
          CHECK(until(5000, [] { return oc_op() != OC_LOADING; }) && oc_op() == OC_READY, "room settings update accepted"); }
        CHECK(until(5000, [] { return !strcmp(oc_room()->name, "Renamed room"); }), "room view shows the new name (%s), max spectators %d", oc_room()->name, oc_room()->max_spectators);
        CHECK(oc_board_seasons() >= 0 && oc_spectate()->state == OC_IDLE, "seasons %d, not a spectator", oc_board_seasons());
        oc_rooms_request(0);
        CHECK(until(5000, [] { return oc_rooms()->state == OC_READY; }) && oc_rooms()->count >= 1, "room list shows it (%d)", oc_rooms()->count);
        {
            HdsvcRoomMeta meta;
            bool ok_m = hdsvc_room_meta(0, &meta);
            CHECK(ok_m && !strcmp(meta.state, "open") && strstr(meta.ruleset, "competitive.r1") != NULL && !strcmp(meta.host_code, oc_account()->code),
                  "room metadata preserved (state=%s ruleset=%s host=%s)", meta.state, meta.ruleset, meta.host_code);
        }
        hdsvc_rooms_poll(-1, 0, false);
        CHECK(oc_rooms()->state == OC_READY, "silent rooms poll keeps OC_READY without spinner flash");
        oc_room_leave();
        CHECK(until(5000, [] { return oc_room()->state == OC_IDLE; }), "left room");

        /* 4. 3-4P room creation & mode safety net + oc_room_quick(-1) omits mode cleanly. */
        {
            OcRoomCreate c4; memset(&c4, 0, sizeof c4); c4.visibility = OC_PUBLIC; c4.mode = OC_MODE_1V1; c4.max_players = 4; c4.ruleset = 1; c4.badges = OC_BADGE_ITEMS;
            oc_room_create(&c4);
            CHECK(until(8000, [] { return oc_op() != OC_LOADING; }) && oc_op() == OC_READY && oc_room()->state == OC_READY && oc_room()->max_players == 4 && oc_room()->mode == OC_MODE_FFA,
                  "4P room coerces bad 1v1 mode to FFA (mode=%d max=%d)", oc_room()->mode, oc_room()->max_players);
            oc_room_leave();
            CHECK(until(5000, [] { return oc_room()->state == OC_IDLE; }), "left 4P room");
        }
        oc_room_quick(-1);
        CHECK(until(8000, [] { return oc_op() != OC_LOADING; }) && oc_op() == OC_ERROR && strstr(oc_error(), "no open room") != NULL,
              "oc_room_quick(-1) accepted by server & returns no_room when empty (%s)", oc_error());

        until(1000, [] { return false; });
        oc_delete_account();
        CHECK(until(5000, [] { return oc_op() != OC_LOADING; }) && !oc_account()->registered, "delete account");
    } else if (getenv("RANKED")) {
        oc_queue_start(OC_Q_RANKED);
        CHECK(until(30000, [] { return oc_queue()->matched && oc_room()->state == OC_READY; }), "ranked queue matched; room %s", oc_room()->code);
        CHECK(until(10000, [] { return oc_set()->state == OC_READY && oc_set()->phase == OC_SET_STRIKE; }), "set in strike phase (pool %d, opponent %s)", oc_set()->pool_n, oc_set()->opponent);
        int moves = 0;
        long t0 = ms();
        while (ms() - t0 < 30000 && oc_set()->phase != OC_SET_READY && oc_set()->stage < 0) {
            oc_tick();
            if (oc_set()->phase == OC_SET_STRIKE && oc_set()->your_turn && oc_op() != OC_LOADING) {
                for (int i = 0; i < oc_set()->pool_n; i++) if (!oc_set()->banned[i]) { oc_set_strike(oc_set()->pool[i]); moves++; break; }
                until(1500, [] { return false; });
            }
            usleep(5000);
        }
        CHECK(oc_set()->phase == OC_SET_READY || oc_set()->stage >= 0, "strike finished after %d of my strikes: stage %d phase %d", moves, oc_set()->stage, oc_set()->phase);
        oc_room_leave();
        until(1500, [] { return false; });
    } else {
        oc_queue_start(OC_Q_UNRANKED);
        CHECK(until(30000, [] { return oc_queue()->matched && oc_room()->state == OC_READY; }), "queue matched; room %s members %d", oc_room()->code, oc_room()->member_count);
        CHECK(until(8000, [] { return oc_room()->member_count == 2; }), "both members in the room view (%d)", oc_room()->member_count);
        printf("ROOM %s\n", oc_room()->code); fflush(stdout);
        until(1000, [] { return false; });
        oc_room_leave();
        until(1500, [] { return false; });
    }
    printf("%s: %d failure(s)\n", name, fails);
    return fails ? 1 : 0;
}
