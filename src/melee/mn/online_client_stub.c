/* Fake online client: plausible rooms, players and boards so the screens can
 * be developed and screenshot without a network (see online_client.h). Every
 * function is weak; the real client overrides by name.
 *
 * Environment switches (host harness only, getenv is cheap and read once):
 *   MELEE_OC_NOACCOUNT=1   start without an account (first-run name entry)
 *   MELEE_OC_ERROR=1       every request fails ("The service is busy...")
 *   MELEE_OC_EMPTY=1       empty rooms / friends / boards
 *   MELEE_OC_KEYBOARD=txt  what the keyboard "types" */
#include "online_client.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(__GNUC__)
#define WEAK __attribute__((weak))
#else
#define WEAK
#endif

#define LATENCY 22 /* frames a fake request takes */

static int frame_n;
static bool inited;
static bool env_error, env_empty;
static char err_text[96];

static OcStatus st;
static OcAccount acct;
static OcProfile prof;
static OcMatches matches;
static OcRooms rooms;
static OcRoomView room;
static bool spectating;
static OcQueue queue;
static OcSet set;
static OcRematch after;
static OcFriends friends;
static OcBoard board;
static OcConnTest ct;
static OcState op_state;
static int op_at;
static int op_kind;
static int kb_state, kb_at;
static char kb_text[32];
static char toast_text[80], toast_room[8];
static bool toast_pending;
static int toast_at = 400;
static int win_s = 7;

typedef struct Pend { OcState* state; int at; } Pend;
static Pend pend[10];

static void later(OcState* s, int frames)
{
    int i;
    *s = OC_LOADING;
    for (i = 0; i < 10; i++) {
        if (pend[i].state == s || pend[i].state == NULL) {
            pend[i].state = s;
            pend[i].at = frame_n + frames;
            return;
        }
    }
}

static void fail(OcState* s)
{
    snprintf(err_text, sizeof err_text, "The service is busy. Try again in a moment.");
    *s = OC_ERROR;
}

static void scopy(char* d, size_t n, const char* s) { snprintf(d, n, "%s", s); }

static void fill_friends(void)
{
    static const char* nm[] = { "ALEX", "MIKA", "TOBY", "RENEE", "JUNO", "SAMUS4EVA", "DASH", "OWEN", "PIXEL", "FALCOLAD" };
    static const int pres[] = { OC_IN_ROOM, OC_ONLINE, OC_IN_MATCH, OC_SEARCHING, OC_ONLINE, OC_OFFLINE, OC_OFFLINE, OC_IN_ROOM, OC_OFFLINE, OC_ONLINE };
    static const char* stat[] = { "4P FFA!", "", "Practicing Falco", "", "Down for friendlies", "", "", "1v1 comp, come play", "", "" };
    int i;
    memset(&friends, 0, sizeof friends);
    if (env_empty) { friends.state = OC_READY; return; }
    friends.count = 10;
    for (i = 0; i < 10; i++) {
        OcFriend* f = &friends.friends[i];
        scopy(f->name, sizeof f->name, nm[i]);
        snprintf(f->code, sizeof f->code, "%s#%03d", nm[i], 120 + i * 37);
        scopy(f->status, sizeof f->status, stat[i]);
        f->presence = pres[i];
        f->tier = i % 3 == 0 ? OC_GOLD : i % 3 == 1 ? OC_SILVER : -1;
        f->rating = f->tier < 0 ? 0 : 1500 + i * 40;
        if (f->presence == OC_IN_ROOM) snprintf(f->room, sizeof f->room, "K7Q-M%dD", i % 10);
    }
    friends.request_count = 1;
    scopy(friends.requests[0].name, 16, "NOVA");
    scopy(friends.requests[0].code, 20, "NOVA#901");
    friends.recent_count = 3;
    scopy(friends.recent[0].name, 16, "KAZE"); scopy(friends.recent[0].code, 20, "KAZE#554");
    scopy(friends.recent[1].name, 16, "BRIX"); scopy(friends.recent[1].code, 20, "BRIX#310");
    scopy(friends.recent[2].name, 16, "LUMI"); scopy(friends.recent[2].code, 20, "LUMI#772");
    friends.invite_count = 0;
    friends.rev = 1;
    friends.state = OC_READY;
}

static void fill_rooms(void)
{
    static const char* nm[] = { "Friendlies", "Falco ditto", "Casual FFA", "Handwarmers", "Winner stays", "Doubles?", "Fox only", "Items on!" };
    static const char* ho[] = { "ALEX", "MIKA", "TOBY", "RENEE", "JUNO", "DASH", "OWEN", "PIXEL" };
    static const int mo[] = { OC_MODE_1V1, OC_MODE_1V1, OC_MODE_FFA, OC_MODE_TRAINING, OC_MODE_FFA, OC_MODE_TEAMS, OC_MODE_1V1, OC_MODE_FFA };
    static const int mp[] = { 2, 2, 4, 2, 4, 4, 2, 4 };
    static const int pl[] = { 1, 2, 3, 1, 2, 3, 1, 4 };
    static const int bd[] = { 3 | 4, 1 | 2 | 4, 4 | 16, 0, 1 | 4, 1 | 4 | 32, 1 | 2 | 4, 16 };
    static const int pg[] = { 24, 61, 118, 33, 47, 92, 150, 28 };
    int i;
    memset(&rooms, 0, sizeof rooms);
    rooms.state = OC_READY;
    if (env_empty) return;
    rooms.count = rooms.total = 8;
    for (i = 0; i < 8; i++) {
        OcRoomSummary* r = &rooms.rows[i];
        scopy(r->name, sizeof r->name, nm[i]);
        scopy(r->host, sizeof r->host, ho[i]);
        snprintf(r->code, sizeof r->code, "R%dQ-M%dD", i, i);
        r->mode = mo[i]; r->region = i % 3 == 2 ? 4 : 2;
        r->players = pl[i]; r->max_players = mp[i];
        r->spectators = i % 4 == 1 ? 1 : 0; r->max_spectators = 2;
        r->badges = bd[i]; r->ping_ms = pg[i];
        r->joinable = pl[i] < mp[i]; r->compatible = i != 6;
    }
}

static void fill_room_me(bool host)
{
    memset(&room, 0, sizeof room);
    room.state = OC_READY;
    scopy(room.code, sizeof room.code, "K7Q-M4D");
    scopy(room.name, sizeof room.name, "Friendlies");
    room.mode = OC_MODE_FFA; room.max_players = 4; room.max_spectators = 2;
    room.you_host = host; room.member_count = 3; room.p2p = true; room.rtt_ms = 38; room.jitter_ms = 4;
    scopy(room.members[0].name, 16, host ? acct.name : "ALEX");
    scopy(room.members[0].code, 20, host ? acct.code : "ALEX#120");
    room.members[0].host = true; room.members[0].you = host; room.members[0].ping_ms = 0; room.members[0].ch = 2; room.members[0].ready = true;
    scopy(room.members[1].name, 16, host ? "MIKA" : acct.name);
    scopy(room.members[1].code, 20, host ? "MIKA#157" : acct.code);
    room.members[1].slot = 1; room.members[1].you = !host; room.members[1].ping_ms = 41; room.members[1].ch = 20;
    scopy(room.members[2].name, 16, "TOBY"); scopy(room.members[2].code, 20, "TOBY#194");
    room.members[2].slot = 2; room.members[2].ping_ms = 77; room.members[2].ch = 8; room.members[2].ready = true; room.members[2].link = 1;
    if (spectating && !host) {   /* you watch: the third seat becomes yours as a spectator */
        int k;
        for (k = 0; k < room.member_count; k++) room.members[k].you = false;
        scopy(room.members[1].name, 16, "MIKA"); scopy(room.members[1].code, 20, "MIKA#157");
        room.members[3].spectator = true; room.members[3].you = true; room.members[3].slot = 3; room.members[3].ch = -1;
        scopy(room.members[3].name, 16, acct.name); scopy(room.members[3].code, 20, acct.code);
        room.member_count = 4;
    }
    room.chat_count = 3;
    scopy(room.chat[0].name, 16, "ALEX"); scopy(room.chat[0].text, 84, "yo, ready when you are");
    scopy(room.chat[1].name, 16, "TOBY"); scopy(room.chat[1].text, 84, "falco only? lol");
    room.chat[2].system = true; scopy(room.chat[2].text, 84, "MIKA joined the room");
}

static void fill_profile(void)
{
    memset(&prof, 0, sizeof prof);
    prof.state = OC_READY;
    scopy(prof.name, 16, acct.name); scopy(prof.code, 20, acct.code);
    prof.region = acct.region;
    prof.placed = true; prof.rating = 1642; prof.tier = OC_GOLD; prof.division = 2; prof.next_tier_rating = 1700;
    prof.peak = 1688; prof.sets = 63; prof.wins = 38; prof.losses = 25; prof.season_wins = 21; prof.season_losses = 12;
    prof.streak = 3; prof.best_streak = 7;
    prof.mains[0] = (OcMain){ 2, 112, 58, 61 };
    prof.mains[1] = (OcMain){ 20, 54, 28, 52 };
    prof.mains[2] = (OcMain){ 9, 27, 14, 44 };
    prof.created_ms = 1;
    if (env_empty) { prof.placed = false; prof.tier = OC_TIER_UNRANKED; prof.placements_left = 3; prof.sets = 2; prof.wins = 2; prof.mains[1].ch = prof.mains[2].ch = -1; }
}

static void fill_matches(void)
{
    static const char* nm[] = { "KAZE", "BRIX", "ALEX", "LUMI", "MIKA", "NOVA", "TOBY", "KAZE" };
    int i;
    memset(&matches, 0, sizeof matches);
    matches.state = OC_READY;
    if (env_empty) return;
    matches.count = 8;
    for (i = 0; i < 8; i++) {
        OcMatch* m = &matches.rows[i];
        scopy(m->opp_name, 16, nm[i]);
        m->my_ch = i % 3 == 0 ? 9 : 2; m->opp_ch = (i * 7 + 3) % 26;
        m->stage = i % 2 ? 31 : 32; m->result = (i % 3) != 1; m->kind = i % 4 == 3 ? 0 : 1;
        m->rating_change = m->kind == 1 ? (m->result ? 14 + i : -(11 + i)) : 0;
        m->age_min = 12 + i * 95;
    }
}

static int board_season_sel;
static void fill_board(void)
{
    static const char* nm[] = { "ZAIN", "KAZE", "HYDRA", "ALEX", "BRIX", "NOVA", "MIKA", "LUMI", "TOBY", "JUNO", "PIXEL", "DASH" };
    int i, n = 12, kind = board.kind;
    int me = kind == OC_BOARD_AROUND ? 5 : 6;
    memset(board.rows, 0, sizeof board.rows);
    board.state = OC_READY;
    board.count = 0;
    board.season = board_season_sel ? 3 - board_season_sel : 3;
    board.my_rank = 0;
    if (env_empty) return;
    if (kind == OC_BOARD_FRIENDS) n = 6;
    board.count = n;
    for (i = 0; i < n; i++) {
        OcBoardRow* r = &board.rows[i];
        scopy(r->name, 16, i == me ? acct.name : nm[i % 12]);
        r->rank = kind == OC_BOARD_AROUND ? 38 + i : i + 1;
        r->rating = 2210 - i * 61 - (i * i) % 17 - board_season_sel * 37 + (i * board_season_sel * 11) % 29;
        r->tier = r->rating >= 2000 ? OC_MASTER : r->rating >= 1850 ? OC_DIAMOND : r->rating >= 1700 ? OC_PLATINUM : r->rating >= 1550 ? OC_GOLD : OC_SILVER;
        r->wins = 90 - i * 4; r->losses = 31 + i * 2;
        r->ch = (i * 5 + 2) % 26;
        if (i == 3 || i == 7) r->ch = 2;
        r->me = i == me; r->friend = i == 1 || i == 3;
        if (kind == OC_BOARD_TARGETS) { r->value = 15200 + i * 1330 + (i * 97) % 500; }
        else if (kind == OC_BOARD_HOMERUN) { r->value = 9120 - i * 410; }
        else if (kind == OC_BOARD_DAILY || kind == OC_BOARD_WEEKLY) { r->value = 14 - i; }
        else if (kind == OC_BOARD_ALLTIME) { r->rating += 90; }
        if (r->me) board.my_rank = r->rank;
        if (r->me) board.my_value = r->value;
    }
}

static void fill_set(void)
{
    static const int pool[] = { 31, 32, 3, 8, 28 };
    int i;
    memset(&set, 0, sizeof set);
    set.state = OC_READY; set.phase = OC_SET_STRIKE; set.game = 1; set.your_turn = true;
    scopy(set.opponent, 16, "KAZE"); set.opp_tier = OC_GOLD; set.opp_rating = 1710; set.stage = -1;
    for (i = 0; i < 5; i++) set.pool[i] = pool[i];
    set.pool_n = 5; set.deadline_sec = 71;
}

static void fill_ct(void)
{
    ct.running = true; ct.done = false;
    memset(ct.step, 0, sizeof ct.step);
    memset(ct.detail, 0, sizeof ct.detail);
}

static void init(void)
{
    if (inited) return;
    inited = true;
    env_error = getenv("MELEE_OC_ERROR") != NULL;
    env_empty = getenv("MELEE_OC_EMPTY") != NULL;
    if (getenv("MELEE_OC_FAST")) win_s = 1;
    acct.registered = getenv("MELEE_OC_NOACCOUNT") == NULL;
    if (acct.registered) { scopy(acct.name, 16, "KIRA"); scopy(acct.code, 20, "KIRA#482"); }
    acct.region = 2; acct.input_delay = 0; acct.replays = true;
    st.state = OC_IDLE;
    fill_friends(); friends.state = OC_IDLE;
    fill_rooms(); rooms.state = OC_IDLE;
    queue.state = OC_IDLE;
}

#define S(call) init(); call
WEAK const char* oc_error(void) { return err_text[0] ? err_text : "Something went wrong."; }

WEAK void oc_tick(void)
{
    int i;
    init();
    frame_n++;
    for (i = 0; i < 10; i++) {
        if (pend[i].state != NULL && frame_n >= pend[i].at) {
            OcState* s = pend[i].state;
            pend[i].state = NULL;
            if (env_error && s != &st.state) { fail(s); continue; }
            *s = OC_READY;
            if (s == &st.state) {
                st.online = 412; st.searching_ranked = 7; st.searching_unranked = 11; st.searching_ffa = 5;
                st.in_match = 138; st.rooms_public = 23; st.rooms_open = 14;
            } else if (s == &friends.state) fill_friends();
            else if (s == &rooms.state) fill_rooms();
            else if (s == &prof.state) fill_profile();
            else if (s == &matches.state) fill_matches();
            else if (s == &board.state) fill_board();
            else if (s == &set.state) fill_set();
            else if (s == &op_state) {
                if (op_kind == 1) { acct.registered = true; scopy(acct.code, 20, "KIRA#482"); }
                if (op_kind == 2) fill_room_me(true);
                if (op_kind == 3) fill_room_me(false);
            }
        }
    }
    if (queue.state == OC_READY) {
        queue.waited_sec = (frame_n - queue.waited_sec * 0) / 60 - op_at / 60;
        if (queue.mode == OC_Q_UNRANKED && queue.waited_sec > win_s) { queue.matched = true; scopy(queue.opponent, 16, "KAZE"); }
        if (queue.mode == OC_Q_RANKED && queue.waited_sec > win_s) { queue.matched = true; scopy(queue.opponent, 16, "KAZE"); }
        if (queue.mode == OC_Q_FFA && queue.waited_sec > win_s) { queue.matched = true; }
        queue.searching = 7 - (queue.waited_sec % 3);
        queue.widened = queue.waited_sec > 20;
    }
    if (ct.running) {
        int t = (frame_n - kb_at) / 28; /* kb_at doubles as the test start */
        int s;
        static const char* d[] = { "Connected", "Clock is correct", "38 ms", "Open (cone)", "Port mapped", "Relay reachable" };
        for (s = 0; s < OC_CT_STEPS; s++) {
            ct.step[s] = t > s ? OC_STEP_OK : t == s ? OC_STEP_RUN : OC_STEP_WAIT;
            if (t > s) scopy(ct.detail[s], 40, d[s]);
        }
        if (getenv("MELEE_OC_CT_WARN") && t > OC_CT_UPNP) { ct.step[OC_CT_UPNP] = OC_STEP_WARN; scopy(ct.detail[OC_CT_UPNP], 40, "Not available"); }
        if (t >= OC_CT_STEPS) {
            ct.running = false; ct.done = true;
            scopy(ct.verdict, sizeof ct.verdict, "All good. You should connect to most players directly.");
            if (getenv("MELEE_OC_CT_WARN")) scopy(ct.verdict, sizeof ct.verdict, "Fine for most. Some players will connect through the relay.");
        }
    }
    if (toast_at > 0 && --toast_at == 0 && getenv("MELEE_OC_TOAST")) {
        toast_pending = true;
        scopy(toast_text, sizeof toast_text, "ALEX invited you to a 1v1 room");
        scopy(toast_room, 8, "K7Q-M4D");
    }
}

WEAK void oc_status_request(void) { init(); if (st.state != OC_LOADING) later(&st.state, 6); }
WEAK const OcStatus* oc_status(void) { init(); return &st; }
WEAK const OcAccount* oc_account(void) { init(); return &acct; }
WEAK void oc_register(const char* name)
{
    init();
    scopy(acct.name, 16, name);
    op_kind = 1;
    later(&op_state, LATENCY);
}
WEAK void oc_rename(const char* name) { init(); scopy(acct.name, 16, name); op_kind = 0; later(&op_state, LATENCY); }
WEAK void oc_set_relay_only(bool on) { init(); acct.relay_only = on; }
WEAK int oc_input_delay(void) { init(); return acct.input_delay; }
WEAK void oc_set_input_delay(int d) { init(); acct.input_delay = d; }
WEAK void oc_set_ping_hud(bool on) { init(); acct.ping_hud = on; }
WEAK void oc_set_replays(bool on) { init(); acct.replays = on; }
WEAK void oc_delete_account(void) { init(); acct.registered = false; acct.name[0] = acct.code[0] = 0; op_kind = 0; later(&op_state, LATENCY); }
WEAK OcState oc_op(void) { init(); return op_state; }

/* The Vita build links platforms/vita-hd/src/ime_vita.cpp (the system keyboard); on the host these are absent and the env text answers. */
extern int hd_ime_open(const char* title, const char* initial, int max_chars, int kind) __attribute__((weak));
extern int hd_ime_poll(char* out, int cap) __attribute__((weak));
static int kb_real;

WEAK void oc_keyboard_open(const char* title, const char* initial, int max_len)
{
    const char* e = getenv("MELEE_OC_KEYBOARD");
    init();
    kb_real = 0;
    if (hd_ime_open && !e) {
        if (hd_ime_open(title, initial, max_len, max_len >= 20 ? 1 : 0) == 0) { kb_real = 1; return; }
        kb_state = 2; /* no keyboard: answer "cancelled" */
        return;
    }
    scopy(kb_text, sizeof kb_text, e ? e : "KIRA");
    kb_state = 1;
    kb_at = frame_n + 30;
}
WEAK int oc_keyboard_poll(char* out, int out_size)
{
    if (kb_real) {
        int r = hd_ime_poll(out, out_size);
        if (r != 0) kb_real = 0;
        return r;
    }
    if (kb_state == 2) { kb_state = 0; return -1; }
    if (kb_state == 1 && frame_n >= kb_at) {
        kb_state = 0;
        scopy(out, (size_t) out_size, kb_text);
        return 1;
    }
    return 0;
}

WEAK void oc_profile_request(const char* code)
{
    init();
    (void) code;
    later(&prof.state, LATENCY);
}
WEAK const OcProfile* oc_profile(void) { init(); return &prof; }
WEAK void oc_matches_request(void) { init(); later(&matches.state, LATENCY); }
WEAK const OcMatches* oc_matches(void) { init(); return &matches; }

WEAK void oc_rooms_request(const OcRoomFilter* f) { init(); (void) f; later(&rooms.state, LATENCY); }
WEAK const OcRooms* oc_rooms(void) { init(); return &rooms; }
WEAK void oc_room_create(const OcRoomCreate* c)
{
    init();
    op_kind = 2;
    later(&op_state, LATENCY);
    fill_room_me(true);
    room.state = OC_LOADING;
    if (c) { room.mode = c->mode; room.max_players = c->max_players; room.visibility = c->visibility; room.rotation = c->rotation; room.max_spectators = c->max_spectators; if (c->name[0]) scopy(room.name, 24, c->name); }
}
WEAK void oc_room_join(const char* code, bool spectate)
{
    init();
    spectating = spectate || getenv("MELEE_OC_SPECTATE") != NULL;
    op_kind = 3;
    later(&op_state, LATENCY);
    fill_room_me(false);
    if (code && code[0] == 'X') { err_text[0] = 0; }
}
WEAK void oc_room_quick(int mode) { init(); (void) mode; op_kind = 3; later(&op_state, LATENCY); fill_room_me(false); }
WEAK void oc_room_update(const OcRoomCreate* c)
{
    init();
    op_kind = 4;
    later(&op_state, LATENCY);
    if (c) { room.mode = c->mode; room.max_players = c->max_players; room.visibility = c->visibility; room.rotation = c->rotation; room.max_spectators = c->max_spectators; if (c->name[0]) scopy(room.name, 24, c->name); }
}
WEAK const OcSpectate* oc_spectate(void)
{
    static OcSpectate sp;
    init();
    memset(&sp, 0, sizeof sp);
    sp.state = (spectating || getenv("MELEE_OC_SPECTATE")) ? OC_READY : OC_IDLE;
    sp.live = true;
    scopy(sp.name[0], 16, "ALEX"); scopy(sp.name[1], 16, "MIKA");
    sp.ch[0] = 2; sp.ch[1] = 20; sp.stocks[0] = 3; sp.stocks[1] = 2; sp.stage = 32; sp.game = 2; sp.wins[0] = 1; sp.wins[1] = 0;
    sp.spectators = 2; sp.delay_sec = 5;
    return &sp;
}
WEAK const OcRoomView* oc_room(void) { init(); return &room; }
WEAK void oc_room_leave(void) { init(); room.state = OC_IDLE; op_state = OC_IDLE; spectating = false; }
WEAK void oc_room_kick(int slot) { init(); (void) slot; }
WEAK void oc_room_mute(int slot, bool on) { init(); if (slot >= 0 && slot < OC_MAX_MEMBERS) room.members[slot].muted = on; }
WEAK void oc_room_block(int slot) { init(); (void) slot; }
WEAK void oc_room_chat_send(const char* text)
{
    init();
    if (room.chat_count == OC_MAX_CHAT) { memmove(&room.chat[0], &room.chat[1], sizeof room.chat[0] * (OC_MAX_CHAT - 1)); room.chat_count--; }
    memset(&room.chat[room.chat_count], 0, sizeof room.chat[0]);
    scopy(room.chat[room.chat_count].name, 16, acct.name);
    scopy(room.chat[room.chat_count].text, 84, text);
    room.chat_count++;
}
WEAK void oc_room_start(void) { init(); room.starting = true; room.countdown_sec = 3; }

WEAK void oc_queue_start(int mode)
{
    init();
    memset(&queue, 0, sizeof queue);
    queue.state = OC_READY; queue.mode = mode;
    op_at = frame_n;
    queue.searching = 7;
}
WEAK void oc_queue_cancel(void) { init(); memset(&queue, 0, sizeof queue); }
WEAK const OcQueue* oc_queue(void) { init(); return &queue; }

WEAK const OcSet* oc_set(void)
{
    init();
    if (set.state == OC_IDLE) later(&set.state, 10);
    return &set;
}
WEAK void oc_set_strike(int stage)
{
    int i;
    init();
    for (i = 0; i < set.pool_n; i++) if (set.pool[i] == stage) set.banned[i] = true;
    set.your_turn = false;
}
WEAK void oc_set_pick(int stage) { init(); set.stage = stage; set.phase = OC_SET_READY; }

WEAK void oc_after_choose(int choice) { init(); after.mine = choice; }
WEAK const OcRematch* oc_after(void)
{
    init();
    if (!after.opponent[0]) { scopy(after.opponent, 16, "KAZE"); after.can_add_friend = true; }
    return &after;
}
WEAK void oc_after_add_friend(void) { init(); after.is_friend = true; after.can_add_friend = false; }

WEAK void oc_friends_request(void) { init(); later(&friends.state, LATENCY); }
WEAK const OcFriends* oc_friends(void) { init(); return &friends; }
WEAK void oc_friend_add(const char* c) { init(); (void) c; op_kind = 0; later(&op_state, LATENCY); }
WEAK void oc_friend_accept(const char* c) { init(); (void) c; friends.request_count = 0; friends.rev++; }
WEAK void oc_friend_decline(const char* c) { init(); (void) c; friends.request_count = 0; friends.rev++; }
WEAK void oc_friend_remove(const char* c)
{
    int i;
    init();
    for (i = 0; i < friends.count; i++) if (!strcmp(friends.friends[i].code, c)) {
        memmove(&friends.friends[i], &friends.friends[i + 1], sizeof friends.friends[0] * (size_t) (friends.count - i - 1));
        friends.count--; friends.rev++; break;
    }
}
WEAK void oc_friend_block(const char* c) { oc_friend_remove(c); }
WEAK void oc_friend_invite(const char* c) { init(); (void) c; }
WEAK void oc_friend_set_status(const char* t) { init(); (void) t; }
WEAK bool oc_toast_take(char* out, int out_size, char* room_out)
{
    init();
    if (!toast_pending) return false;
    toast_pending = false;
    scopy(out, (size_t) out_size, toast_text);
    if (room_out) scopy(room_out, 8, toast_room);
    return true;
}

WEAK void oc_board_request(int kind, int ch)
{
    init();
    board.kind = kind; board.ch = ch;
    later(&board.state, LATENCY);
}
WEAK int oc_board_seasons(void) { return 2; }
WEAK void oc_board_season(int season) { board_season_sel = season < 0 ? 0 : season > 2 ? 2 : season; }
WEAK const OcBoard* oc_board(void) { init(); return &board; }

WEAK void oc_conntest_start(void) { init(); fill_ct(); kb_at = frame_n; }
WEAK const OcConnTest* oc_conntest(void) { init(); return &ct; }
WEAK bool oc_notice_take(char* out, int out_size) { (void) out; (void) out_size; return false; }
