/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Friends and direct connect by code in the hdsvc client.
 *   hdsvc_friends_test                         the cached views fed with canned answers; nothing is sent
 *   hdsvc_friends_test BASE_URL DIR a|b|c      one of three consoles against a local copy of the server (run_friends_tests.sh starts them;
 *                                              the server runs with FRIENDS_MAX=1). They meet through files in DIR.
 * Includes the client itself to look at its state. */
#include "../hdsvc.cpp"
#include <sys/stat.h>
#include <unistd.h>

extern "C" void pc_log_line(const char*, ...) {}
extern "C" int hdsvc_friend_added(char* name, int cap) __attribute__((weak));

static int fails = 0;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %s:%d ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } else { printf("ok   "); printf(__VA_ARGS__); printf("\n"); } fflush(stdout); } while (0)

/* ---- canned answers ---------------------------------------------------------------------------------------------------------- */
static void feed(void (*fn)(const Json&, int), const std::string& text) {
    Json j;
    if (!j.Parse(text.data(), text.size())) { printf("FAIL bad test JSON\n"); fails++; return; }
    fn(j, j.Root());
}

static int unit() {
    feed(apply_recent, "{\"players\":[{\"code\":\"BOB#222\",\"name\":\"Bob\",\"games\":2,\"lastMs\":1}]}");
    CHECK(oc_friends()->recent_count == 1, "recent list applied");
    feed(apply_friends, "{\"changed\":true,\"rev\":\"a1\",\"friends\":[],\"requestsReceived\":[],\"invites\":[],\"blocked\":[]}");
    CHECK(oc_friends()->recent_count == 1 && !strcmp(oc_friends()->recent[0].code, "BOB#222"),
          "a changed friends answer keeps the recent players (%d)", oc_friends()->recent_count);

    std::string many = "{\"changed\":true,\"rev\":\"c3\",\"friends\":[],\"invites\":[],\"requestsReceived\":[";
    for (int i = 0; i < 20; i++) many += std::string(i ? "," : "") + "{\"code\":\"R#" + std::to_string(100 + i) + "\",\"name\":\"R\"}";
    many += "],\"blocked\":[{\"code\":\"MAL#999\",\"name\":\"Mal\"}]}";
    feed(apply_friends, many.c_str());
    CHECK(oc_friends()->request_count == 20 && !strcmp(oc_friends()->requests[19].code, "R#119"), "all 20 requests are listed (%d)", oc_friends()->request_count);
    CHECK(oc_friends()->blocked_count == 1 && !strcmp(oc_friends()->blocked[0].code, "MAL#999") && !strcmp(oc_friends()->blocked[0].name, "Mal"),
          "the blocked player is listed (%d)", oc_friends()->blocked_count);

    const std::string two = "{\"changed\":true,\"rev\":\"%s\",\"friends\":[],\"invites\":["
                            "{\"from\":{\"code\":\"ANN#111\",\"name\":\"Ann\"},\"room\":\"AAA-AAA\"},"
                            "{\"from\":{\"code\":\"BOB#222\",\"name\":\"Bob\"},\"room\":\"BBB-BBB\"}]}";
    char toast[64], room[8];
    int toasts = 0;
    for (int i = 0; i < 6; i++) {
        char body[512];
        snprintf(body, sizeof body, two.c_str(), "b2");
        feed(apply_friends, body);
        while (oc_toast_take(toast, sizeof toast, room)) toasts++;
    }
    CHECK(toasts == 2, "two waiting invites are each announced once (%d toasts)", toasts);

    Done d;
    d.status = 429; d.reason = "code_guesses"; d.message = "too many wrong codes, wait a little"; d.retryAfter = 541;
    CHECK(sentence(d) == "Too many wrong codes. Try again in 10 minutes.", "guess limit says how long: %s", sentence(d).c_str());
    d.retryAfter = 30000;
    CHECK(sentence(d) == "Too many wrong codes. Try again in 9 hours.", "daily guess limit says how long: %s", sentence(d).c_str());

    /* a room poll that is still waiting when the console hangs up must not bring the room back when it answers */
    hdsvc_configure("http://127.0.0.1:1", "1.4.0", "0123456789abcdef", 0);
    g_roomCode = "ABC-DEF";
    CHECK(send(K_ROOM_WATCH, "GET", "/v1/rooms/ABC-DEF?v=1&wait=20", "", 20000), "a held room poll is waiting");
    clear_room();
    CHECK(!pending_kind(K_ROOM_WATCH), "leaving the room drops its poll");

    g_acct.registered = true;
    drop_account(false);
    CHECK(oc_friends()->recent_count == 0 && oc_friends()->state == OC_IDLE, "a dropped account takes its friends views with it");
    return fails ? 1 : 0;
}

/* ---- consoles against the server --------------------------------------------------------------------------------------------- */
static std::string g_meet;
static void put(const std::string& name, const std::string& v) {
    FILE* f = fopen((g_meet + "/" + name + ".tmp").c_str(), "w");
    fputs(v.c_str(), f);
    fclose(f);
    rename((g_meet + "/" + name + ".tmp").c_str(), (g_meet + "/" + name).c_str());
}
template <class F> static bool until(int timeoutMs, F f) { uint64_t t0 = nowms(); while (nowms() - t0 < (uint64_t) timeoutMs) { oc_tick(); if (f()) return true; usleep(5000); } return false; }
static std::string get(const std::string& name) {
    char b[64] = {0};
    if (!until(40000, [&] { FILE* f = fopen((g_meet + "/" + name).c_str(), "r"); if (!f) return false; size_t n = fread(b, 1, sizeof b - 1, f); b[n] = 0; fclose(f); return true; }))
        CHECK(false, "no '%s' from the other console", name.c_str());
    return b;
}
static bool op_wait() { return until(30000, [] { return oc_op() != OC_LOADING; }); }
#define OP_OK(what) CHECK(op_wait() && oc_op() == OC_READY, "%s%s%s", what, oc_op() == OC_ERROR ? " -> " : "", oc_op() == OC_ERROR ? oc_error() : "")
#define OP_ERR(what, part) CHECK(op_wait() && oc_op() == OC_ERROR && strstr(oc_error(), part), "%s -> op=%d '%s'", what, (int) oc_op(), oc_op() == OC_ERROR ? oc_error() : "")
static bool is_friend(const std::string& code) { for (int i = 0; i < oc_friends()->count; i++) if (code == oc_friends()->friends[i].code) return true; return false; }
static int added(std::string* who = 0) { char n[16] = ""; int r = hdsvc_friend_added ? hdsvc_friend_added(n, sizeof n) : -1; if (who) *who = n; return r; }
static std::string lower_spaced(std::string code) {   /* "ABC#123" -> "abc-123" */
    for (char& c : code) c = c == '#' ? '-' : char(tolower((unsigned char) c));
    return code;
}
static bool toast_with(const char* part, char* room) {
    char toast[64];
    return until(30000, [&] { if (!oc_toast_take(toast, sizeof toast, room)) return false; return strstr(toast, part) != 0; });
}

static int live(const char* base, const char* dir, char role) {
    g_meet = dir;
    const std::string own = g_meet + "/" + role;
    mkdir(own.c_str(), 0755);
    hdsvc_configure(base, "1.4.0", "0123456789abcdef", own.c_str());
    const char* name = role == 'a' ? "Anna" : role == 'b' ? "Bruno" : "Carla";
    oc_register(name);
    OP_OK("register");
    put(std::string("code_") + role, oc_account()->code);
    oc_friends_request();
    CHECK(until(10000, [] { return oc_friends()->state == OC_READY; }), "%c: friends list", role);

    if (role == 'c') { get("done_a"); return fails ? 1 : 0; }

    if (role == 'b') {
        CHECK(until(30000, [] { return oc_friends()->request_count == 1; }), "b: the request arrives");
        const std::string a = oc_friends()->requests[0].code;
        oc_friend_accept(a.c_str());
        OP_OK("b: accept");
        CHECK(added() == 1, "b: accepting says they are friends now");
        CHECK(until(20000, [&] { return is_friend(a) && oc_friends()->request_count == 0; }), "b: a is in the list, no request left");

        char room[8] = {0};
        CHECK(toast_with("calling", room), "b: the call is announced (room %s)", room);
        oc_room_join(room, false);
        OP_OK("b: answer the call");
        get("leave_b");
        oc_room_leave();
        OP_OK("b: leave the call");

        room[0] = 0;
        CHECK(toast_with("invited", room), "b: the invitation is announced (room %s)", room);
        put("invited", "1");
        get("done_a");
        return fails ? 1 : 0;
    }

    const std::string b = get("code_b"), c = get("code_c");
    oc_friend_add(oc_account()->code);
    OP_ERR("a: own code", "your own");
    oc_friend_add("NOBODY#999");
    OP_ERR("a: a code nobody has", "no such player");
    oc_friend_add("KIRA");
    OP_ERR("a: no number", "look like");

    oc_friend_add(lower_spaced(b).c_str());
    OP_OK("a: add b in lower case with a dash");
    std::string who;
    CHECK(added(&who) == 0 && who == "Bruno", "a: the answer says a request was sent to %s", who.c_str());
    CHECK(until(30000, [&] { return is_friend(b); }), "a: b accepted");
    oc_friend_add(b.c_str());
    OP_OK("a: add a friend again");
    CHECK(added(&who) == 1 && who == "Bruno", "a: the answer says %s is a friend already", who.c_str());

    oc_friend_add(c.c_str());
    OP_ERR("a: list full (FRIENDS_MAX=1)", "full");

    CHECK(hdsvc_call(lower_spaced(b).c_str()), "a: call b");
    OP_OK("a: the call room");
    CHECK(until(30000, [] { return oc_room()->member_count >= 2; }), "a: b answered");
    put("leave_b", "1");
    oc_room_leave();
    OP_OK("a: hang up");

    oc_friend_invite(b.c_str());
    OP_ERR("a: invite without a room", "open a room");
    OcRoomCreate rc;
    memset(&rc, 0, sizeof rc);
    rc.visibility = OC_PRIVATE_CODE;
    rc.max_players = 2;
    oc_room_create(&rc);
    OP_OK("a: create a room");
    oc_friend_invite(b.c_str());
    OP_OK("a: invite b");
    get("invited");
    oc_room_leave();
    OP_OK("a: leave the room");

    /* the connection drops in the middle of a request */
    const std::string drop = std::string("curl -s -o /dev/null --noproxy 127.0.0.1 -m 5 -d '{\"dropNext\":1}' ") + base + "/__fake/fault";
    for (Req& r : g_req) if (r.h) { HttpCancel(r.h); r.h = 0; r.kind = K_NONE; }   /* so that the dropped request is ours */
    w_friends.on = false;
    CHECK(system(drop.c_str()) == 0, "a: the server drops the next request");
    oc_friend_remove(b.c_str());
    CHECK(op_wait() && oc_op() == OC_ERROR && oc_error()[0], "a: a dropped request ends in an error, not a wait: '%s'", oc_op() == OC_ERROR ? oc_error() : "");
    w_friends.on = true;

    char note[96] = "";
    oc_friend_set_status("admin");
    op_wait();
    CHECK(oc_notice_take(note, sizeof note) && strstr(note, "not allowed"), "a: a refused status is said: '%s'", note);

    oc_friend_block(c.c_str());
    OP_OK("a: block c");
    oc_friend_add(c.c_str());
    OP_ERR("a: add a blocked player", "blocked");
    CHECK(!hdsvc_call(c.c_str()) || (op_wait() && oc_op() == OC_ERROR && strstr(oc_error(), "blocked")), "a: call a blocked player: %s", oc_error());

    /* wrong codes: 10 in 10 minutes per account (two of them were used above) */
    for (int i = 0; i < 12; i++) {
        oc_friend_add(("NOBODY#" + std::to_string(100 + i)).c_str());
        if (!op_wait() || oc_op() != OC_ERROR) break;
        if (strstr(oc_error(), "Too many")) break;
    }
    CHECK(oc_op() == OC_ERROR && strstr(oc_error(), "Try again in 10 minutes"), "a: the guess limit: '%s'", oc_error());
    put("done_a", "1");
    return fails ? 1 : 0;
}

int main(int argc, char** argv) {
    if (argc < 4) return unit();
    return live(argv[1], argv[2], argv[3][0]);
}
