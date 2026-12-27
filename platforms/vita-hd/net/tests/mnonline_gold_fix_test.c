/* Host unit test directly exercising mnonlinehub.c Gold Master fixes:
 *   1. afterPanel(): MenuInput_Back escapes BEFORE choosing AND WHILE waiting (mine != OC_AFTER_NONE),
 *      calling oc_after_choose(OC_AFTER_NEW) and showing the "LEAVE" prompt while waiting.
 *   2. lobbyFrame(): member menu tracks target slot/code and closes cleanly if the target leaves
 *      (never redirecting Kick/Mute/Block onto yourself or another player).
 *   3. handleKeyboard(): 80-char chat messages are passed intact to oc_room_chat_send() (not truncated at 39).
 *   4. profileFrame() & rankedFrame(): when oc_profile()->state == OC_ERROR, render error state and
 *      retry on MenuInput_Confirm instead of spinning forever. */
#include <math.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Include the real implementation directly so static helpers (afterPanel, lobbyFrame, etc.) can be driven directly. */
#define MNONLINE_NO_WEAK_LAUNCH 1
#include "../../../../src/melee/mn/mnonlinehub.c"

/* ---- Mock state -------------------------------------------------------- */
static OcStatus m_status;
static OcAccount m_acct;
static OcProfile m_prof;
static OcMatches m_matches;
static OcRooms m_rooms;
static OcRoomView m_room;
static OcQueue m_queue;
static OcSet m_set;
static OcRematch m_after;
static OcFriends m_friends;
static OcBoard m_board;
static OcSpectate m_spec;
static OcConnTest m_ct;
static OcState m_op = OC_IDLE;

static int m_after_choose_calls = 0;
static int m_after_last_choice = 0;
static int m_kick_calls = 0;
static int m_mute_calls = 0;
static int m_block_calls = 0;
static int m_prof_req_calls = 0;
static char m_prof_req_code[32];
static int m_matches_req_calls = 0;
static int m_status_req_calls = 0;
static int m_rooms_req_calls = 0;
static int m_friends_req_calls = 0;
static int m_board_req_calls = 0;
static int m_queue_start_calls = 0;
static int m_room_start_calls = 0;
static int m_room_join_calls = 0;
static char m_room_join_code[16];
static bool m_room_join_spec = false;
static int m_room_create_calls = 0;
static OcRoomCreate m_last_create;
static int m_friend_block_calls = 0;
static char m_friend_block_code[24];
static int m_launch_calls = 0;
static int m_launch_what = -1;
static bool m_launch_ret = true;
static char m_err_str[96] = "Service temporarily unavailable";
static char m_match_id_str[32] = "";
static bool m_update_req = false;
static bool m_is_pstv = false;
static int m_ime_avail = 1;
static bool m_toast_pending = false;
static char m_toast_text[64];
static char m_toast_room[8];
static char m_last_chat[128];
static char m_kb_reply[128];
static int m_kb_state = 0;
static u32 m_next_input = 0;

/* Optional weak hooks overridden in test */
const char* hdsvc_match_id(void) { return m_match_id_str; }
bool hdsvc_update_required(void) { return m_update_req; }
bool melee_vita_is_pstv(void) { return m_is_pstv; }
int hd_ime_available(void) { return m_ime_avail; }
bool gmOnline_HubLaunch(int what, const char* arg) {
    (void)arg;
    m_launch_calls++;
    m_launch_what = what;
    return m_launch_ret;
}

static int g_fails = 0;
#define CHECK(c, ...)                                                                        \
    do {                                                                                     \
        if (!(c)) {                                                                          \
            g_fails++;                                                                       \
            printf("FAIL %s:%d: ", __FILE__, __LINE__);                                      \
            printf(__VA_ARGS__);                                                             \
            printf("\n");                                                                    \
        } else {                                                                             \
            printf("ok   ");                                                                 \
            printf(__VA_ARGS__);                                                             \
            printf("\n");                                                                    \
        }                                                                                    \
    } while (0)

/* ---- Minimal stubs for graphics / audio / SIS / art -------------------- */
static HSD_Text g_dummy_tx[A_COUNT];
static int g_dummy_entry = 1;
static char g_captured_text[256][96];
static int g_captured_n = 0;

static void reset_captured_text(void) { g_captured_n = 0; }
static bool captured_contains(const char* needle) {
    int a, i;
    for (i = 0; i < g_captured_n; i++) {
        if (strstr(g_captured_text[i], needle) != NULL) return true;
    }
    for (a = 0; a < A_COUNT; a++) {
        Slot* s = slots_of(a);
        for (i = 0; i < cur[a]; i++) {
            if (strstr(s[i].str, needle) != NULL) return true;
        }
    }
    return false;
}

#undef sinf
#undef cosf
float pc_sinf(float x) { return (float)sin((double)x); }
float pc_cosf(float x) { return (float)cos((double)x); }
HSD_GObj* GObj_Create(u16 a, u8 b, u8 c) { (void)a; (void)b; (void)c; return (HSD_GObj*)1; }
void GObj_SetupGXLink(HSD_GObj* g, GObj_RenderFunc f, u8 a, u32 b) { (void)g; (void)f; (void)a; (void)b; }
void GXBegin(GXPrimitive t, GXVtxFmt v, u16 n) { (void)t; (void)v; (void)n; }
void GXEnd(void) {}
void GXPosition2f32(f32 x, f32 y) { (void)x; (void)y; }
void GXColor4u8(u8 r, u8 g, u8 b, u8 a) { (void)r; (void)g; (void)b; (void)a; }
void hsd_80391A04(float scale_x, float scale_y, int line_width) { (void)scale_x; (void)scale_y; (void)line_width; }
void lbAudioAx_80024030(s32 id) { (void)id; }
u32 mn_80229624(u32 port) { (void)port; return m_next_input; }
void mnOnlineLobby_CreateBackdrop(void) {}
void mnOnlineLobby_Destroy(void) {}

void HSD_SisLib_803A5CC4(HSD_Text* t) { (void)t; }
HSD_Text* HSD_SisLib_803A6754(s32 a, s32 b) { (void)a; return &g_dummy_tx[b >= 0 && b < A_COUNT ? b : 0]; }
int HSD_SisLib_803A6B98(HSD_Text* t, float x, float y, const char* fmt, ...) {
    (void)t; (void)x; (void)y;
    if (fmt && fmt[0] && g_captured_n < 256) {
        va_list ap;
        va_start(ap, fmt);
        vsnprintf(g_captured_text[g_captured_n++], sizeof g_captured_text[0], fmt, ap);
        va_end(ap);
    }
    return g_dummy_entry++;
}
s32 HSD_SisLib_803A70A0(HSD_Text* t, s32 e, char* fmt, ...) {
    (void)t; (void)e;
    if (fmt && fmt[0] && g_captured_n < 256) {
        va_list ap;
        va_start(ap, fmt);
        vsnprintf(g_captured_text[g_captured_n++], sizeof g_captured_text[0], fmt, ap);
        va_end(ap);
    }
    return 1;
}
void HSD_SisLib_803A746C(HSD_Text* t, s32 e, f32 x, f32 y) { (void)t; (void)e; (void)x; (void)y; }
void HSD_SisLib_803A74F0(HSD_Text* t, s32 e, GXColor* c) { (void)t; (void)e; (void)c; }
void HSD_SisLib_803A7548(HSD_Text* t, int e, float sx, float sy) { (void)t; (void)e; (void)sx; (void)sy; }
int HSD_SisLib_803A611C(int a, HSD_GObj* g, u16 b, u8 c, u8 d, u8 e, u8 f, u32 h) {
    (void)a;(void)g;(void)b;(void)c;(void)d;(void)e;(void)f;(void)h;
    return 0;
}

void oaInit(void) {}
void oaShutdown(void) {}
const OaImg* oaCharIcon(int ch) { (void)ch; return NULL; }
const OaImg* oaStageIcon(int st) { (void)st; return NULL; }
const OaImg* oaEagle(void) { return NULL; }
const OaImg* oaAt(int idx) { (void)idx; return NULL; }
int oaCount(void) { return 0; }
void oaInfo(const OaImg* im, int* w, int* h, int* fmt, int* slot, int* dobj) {
    (void)im;(void)w;(void)h;(void)fmt;(void)slot;(void)dobj;
}
const OaImg* oaStageName(int st) { (void)st; return NULL; }
void oaDraw(const OaImg* img, float x, float y, float w, float h, float u0, float v0, float u1, float v1, GXColor c) {
    (void)img;(void)x;(void)y;(void)w;(void)h;(void)u0;(void)v0;(void)u1;(void)v1;(void)c;
}
void oaDump(const char* dir) { (void)dir; }

/* ---- Mock oc_* contract ------------------------------------------------ */
void oc_tick(void) {}
const char* oc_error(void) { return m_err_str; }
void oc_status_request(void) { m_status_req_calls++; }
const OcStatus* oc_status(void) { return &m_status; }
const OcAccount* oc_account(void) { return &m_acct; }
void oc_register(const char* n) { (void)n; }
void oc_rename(const char* n) { (void)n; }
void oc_set_relay_only(bool on) { (void)on; }
void oc_set_input_delay(int d) { (void)d; }
void oc_set_ping_hud(bool on) { (void)on; }
void oc_set_replays(bool on) { (void)on; }
void oc_delete_account(void) {}
OcState oc_op(void) { return m_op; }
void oc_keyboard_open(const char* t, const char* i, int m) { (void)t; (void)i; (void)m; }
int oc_keyboard_poll(char* out, int out_size) {
    if (m_kb_state == 1) {
        snprintf(out, (size_t)out_size, "%s", m_kb_reply);
        m_kb_state = 0;
        return 1;
    }
    if (m_kb_state < 0) {
        int r = m_kb_state;
        m_kb_state = 0;
        return r;
    }
    return m_kb_state;
}
void oc_profile_request(const char* code) {
    m_prof_req_calls++;
    snprintf(m_prof_req_code, sizeof m_prof_req_code, "%s", code ? code : "");
}
const OcProfile* oc_profile(void) { return &m_prof; }
void oc_matches_request(void) { m_matches_req_calls++; }
const OcMatches* oc_matches(void) { return &m_matches; }
void oc_rooms_request(const OcRoomFilter* f) { (void)f; m_rooms_req_calls++; }
const OcRooms* oc_rooms(void) { return &m_rooms; }
void oc_room_create(const OcRoomCreate* c) { m_room_create_calls++; if (c) m_last_create = *c; }
void oc_room_join(const char* c, bool s) {
    m_room_join_calls++;
    snprintf(m_room_join_code, sizeof m_room_join_code, "%s", c ? c : "");
    m_room_join_spec = s;
}
void oc_room_quick(int m) { (void)m; }
const OcRoomView* oc_room(void) { return &m_room; }
void oc_room_leave(void) {}
void oc_room_kick(int slot) { (void)slot; m_kick_calls++; }
void oc_room_mute(int slot, bool on) { (void)slot; (void)on; m_mute_calls++; }
void oc_room_block(int slot) { (void)slot; m_block_calls++; }
void oc_room_chat_send(const char* text) { snprintf(m_last_chat, sizeof m_last_chat, "%s", text ? text : ""); }
void oc_room_start(void) { m_room_start_calls++; }
void oc_room_update(const OcRoomCreate* c) { (void)c; }
void oc_queue_start(int m) { (void)m; m_queue_start_calls++; }
void oc_queue_cancel(void) {}
const OcQueue* oc_queue(void) { return &m_queue; }
const OcSet* oc_set(void) { return &m_set; }
void oc_set_strike(int st) { (void)st; }
void oc_set_pick(int st) { (void)st; }
const OcRematch* oc_after(void) { return &m_after; }
void oc_after_choose(int c) { m_after_choose_calls++; m_after_last_choice = c; m_after.mine = c; }
void oc_after_add_friend(void) {}
void oc_friends_request(void) { m_friends_req_calls++; }
const OcFriends* oc_friends(void) { return &m_friends; }
void oc_friend_add(const char* c) { (void)c; }
void oc_friend_accept(const char* c) { (void)c; }
void oc_friend_decline(const char* c) { (void)c; }
void oc_friend_remove(const char* c) { (void)c; }
void oc_friend_block(const char* c) {
    m_friend_block_calls++;
    snprintf(m_friend_block_code, sizeof m_friend_block_code, "%s", c ? c : "");
}
void oc_friend_invite(const char* c) { (void)c; }
void oc_friend_set_status(const char* t) { (void)t; }
bool oc_toast_take(char* o, int n, char* r) {
    if (!m_toast_pending) return false;
    m_toast_pending = false;
    snprintf(o, (size_t)n, "%s", m_toast_text);
    if (r) snprintf(r, 8, "%s", m_toast_room);
    return true;
}
void oc_board_request(int k, int ch) { (void)k; (void)ch; m_board_req_calls++; }
const OcBoard* oc_board(void) { return &m_board; }
int oc_board_seasons(void) { return 0; }
void oc_board_season(int s) { (void)s; }
const OcSpectate* oc_spectate(void) { return &m_spec; }
void oc_conntest_start(void) {}
const OcConnTest* oc_conntest(void) { return &m_ct; }
bool oc_notice_take(char* o, int n) { (void)o; (void)n; return false; }
int oc_text_filter(const char* s) { (void)s; return 0; }

int main(void) {
    /* 1. afterPanel(): MenuInput_Back escapes BOTH before choosing AND while waiting */
    printf("=== UI Test 1: afterPanel() MenuInput_Back escape ===\n");
    mnOnlineAfter_Create();
    memset(&m_after, 0, sizeof m_after);
    snprintf(m_after.opponent, sizeof m_after.opponent, "Bob");
    m_after.can_add_friend = true;
    m_after_choose_calls = 0;

    /* 1a. Before choosing: press Back -> OC_AFTER_NEW */
    m_next_input = MenuInput_Back;
    int r1 = mnOnlineAfter_Frame();
    CHECK(r1 == OC_AFTER_NEW && m_after_choose_calls == 1 && m_after_last_choice == OC_AFTER_NEW,
          "afterPanel MenuInput_Back before choosing selects OC_AFTER_NEW (r=%d)", r1);

    /* 1b. Choose REMATCH -> waiting state shows "LEAVE" prompt -> press Back WHILE waiting -> OC_AFTER_NEW */
    memset(&m_after, 0, sizeof m_after);
    snprintf(m_after.opponent, sizeof m_after.opponent, "Bob");
    m_after_choose_calls = 0;
    after_sel = 0;
    m_next_input = MenuInput_Confirm;
    int r2 = mnOnlineAfter_Frame();
    CHECK(r2 == OC_AFTER_REMATCH && m_after.mine == OC_AFTER_REMATCH,
          "afterPanel Confirm chooses REMATCH (r=%d)", r2);

    reset_captured_text();
    m_next_input = 0;
    int r3 = mnOnlineAfter_Frame();
    CHECK(r3 == OC_AFTER_REMATCH && captured_contains("LEAVE"),
          "afterPanel waiting state shows LEAVE prompt");

    m_next_input = MenuInput_Back;
    int r4 = mnOnlineAfter_Frame();
    CHECK(r4 == OC_AFTER_NEW && m_after.mine == OC_AFTER_NEW && m_after_last_choice == OC_AFTER_NEW,
          "afterPanel MenuInput_Back while waiting escapes with OC_AFTER_NEW (r=%d)", r4);

    /* 2. lobbyFrame(): member leaves while lobby_menu is open -> closes safely without kicking self/other */
    printf("=== UI Test 2: lobbyFrame() member menu guard ===\n");
    mnOnlineHub_Create();
    memset(&m_room, 0, sizeof m_room);
    m_room.state = OC_READY;
    m_room.you_host = true;
    m_room.member_count = 2;
    m_room.members[0].slot = 0; m_room.members[0].you = true; snprintf(m_room.members[0].name, 16, "Alice"); snprintf(m_room.members[0].code, 20, "ALICE#111");
    m_room.members[1].slot = 1; m_room.members[1].you = false; snprintf(m_room.members[1].name, 16, "Bob"); snprintf(m_room.members[1].code, 20, "BOB#222");
    lobbyEnter();
    lobby_sel = 1;
    uiBegin(); lobbyFrame(MenuInput_YButton); uiEnd();
    CHECK(lobby_menu == 1 && lobby_menu_slot == 1 && strcmp(lobby_menu_code, "BOB#222") == 0,
          "lobby_menu opened on Bob (slot=1 code=%s)", lobby_menu_code);

    /* Bob leaves! Only Alice (you) remains at index 0. Confirm must NOT mute/kick Alice! */
    m_room.member_count = 1;
    m_kick_calls = m_mute_calls = m_block_calls = 0;
    uiBegin(); lobbyFrame(MenuInput_Confirm); uiEnd();
    CHECK(lobby_menu == 0 && m_kick_calls == 0 && m_mute_calls == 0 && m_block_calls == 0,
          "lobby_menu closed safely when target Bob left (no self-mute/kick)");

    /* Reopen on Bob, then Bob leaves AND Carol takes slot 1 (different code!): menu must STILL close safely! */
    m_room.member_count = 2;
    lobby_sel = 1;
    uiBegin(); lobbyFrame(MenuInput_YButton); uiEnd();
    CHECK(lobby_menu == 1, "lobby_menu reopened on Bob");
    snprintf(m_room.members[1].name, 16, "Carol");
    snprintf(m_room.members[1].code, 20, "CAROL#333");
    uiBegin(); lobbyFrame(MenuInput_Confirm); uiEnd();
    CHECK(lobby_menu == 0 && m_kick_calls == 0 && m_mute_calls == 0 && m_block_calls == 0,
          "lobby_menu closed safely when Carol replaced Bob in same slot");

    /* 3. handleKeyboard(): 80-char chat message is NOT truncated to 39 chars */
    printf("=== UI Test 3: handleKeyboard() 80-char chat buffer ===\n");
    const char* msg80 = "12345678901234567890123456789012345678901234567890123456789012345678901234567890";
    CHECK(strlen(msg80) == 80, "test message is 80 chars");
    m_last_chat[0] = 0;
    startKeyboard(K_CHAT, "CHAT", "", 80);
    snprintf(m_kb_reply, sizeof m_kb_reply, "%s", msg80);
    m_kb_state = 1;
    handleKeyboard();
    CHECK(strlen(m_last_chat) == 80 && strcmp(m_last_chat, msg80) == 0,
          "80-char chat passed intact through handleKeyboard() (len=%zu)", strlen(m_last_chat));

    /* 4. profileFrame() and rankedFrame() OC_ERROR rendering & Retry */
    printf("=== UI Test 4: profileFrame() & rankedFrame() OC_ERROR retry ===\n");
    memset(&m_prof, 0, sizeof m_prof);
    m_prof.state = OC_ERROR;
    memset(&m_matches, 0, sizeof m_matches);
    m_matches.state = OC_ERROR;
    m_prof_req_calls = m_matches_req_calls = m_status_req_calls = 0;
    prof_other = false;

    reset_captured_text();
    uiBegin(); profileFrame(MenuInput_Confirm); uiEnd();
    CHECK(m_prof_req_calls == 1 && m_matches_req_calls == 1 && captured_contains("COULDN'T LOAD PROFILE") && captured_contains("RETRY"),
          "profileFrame OC_ERROR renders error + RETRY and re-requests on Confirm");

    m_prof_req_calls = m_status_req_calls = 0;
    reset_captured_text();
    uiBegin(); rankedFrame(MenuInput_Confirm); uiEnd();
    CHECK(m_prof_req_calls == 1 && m_status_req_calls == 1 && captured_contains("COULDN'T LOAD YOUR RANK") && captured_contains("RETRY"),
          "rankedFrame OC_ERROR renders error + RETRY and re-requests on Confirm");

    /* 5. B1: Confirmation & alert modals MUST NOT self-dismiss on the opening press */
    printf("=== UI Test 5 (B1): Confirmation & alert modal opening-press swallow ===\n");
    mnOnlineHub_Create();
    memset(&m_room, 0, sizeof m_room);
    m_room.state = OC_READY;
    m_room.you_host = true;
    m_room.member_count = 1;
    m_room.members[0].slot = 0; m_room.members[0].you = true; snprintf(m_room.members[0].name, 16, "Alice");
    nav_n = 2; nav[0] = S_HUB; nav[1] = S_LOBBY; lobbyEnter();
    m_next_input = MenuInput_Back;
    mnOnlineHub_Frame();
    CHECK(dlg.on && dlg.yesno && strcmp(dlg.msg[0], "LEAVE THE ROOM?") == 0,
          "B1: Circle in lobby keeps LEAVE THE ROOM? confirm dialog open on frame 0");
    m_next_input = 0;
    mnOnlineHub_Frame();
    CHECK(dlg.on, "B1: dialog remains open with neutral input on frame 1");
    m_next_input = MenuInput_Back;
    mnOnlineHub_Frame();
    CHECK(!dlg.on, "B1: subsequent Circle press dismisses dialog cleanly");

    /* B1: Full-room alert modal opened with Confirm stays open on frame 0 */
    memset(&m_rooms, 0, sizeof m_rooms);
    m_rooms.state = OC_READY;
    m_rooms.count = 1;
    snprintf(m_rooms.rows[0].code, 8, "FUL123");
    snprintf(m_rooms.rows[0].name, 24, "Full Room");
    m_rooms.rows[0].compatible = true;
    m_rooms.rows[0].joinable = false;
    m_rooms.rows[0].players = 2;
    m_rooms.rows[0].max_players = 2;
    nav_n = 2; nav[0] = S_HUB; nav[1] = S_ROOMS; roomsEnter(); m_rooms.state = OC_READY;
    m_next_input = MenuInput_Confirm;
    mnOnlineHub_Frame();
    CHECK(dlg.on && !dlg.yesno && strstr(dlg.msg[0], "FULL") != NULL,
          "B1: Confirm on full room keeps alert modal open on frame 0");
    m_next_input = MenuInput_Confirm;
    mnOnlineHub_Frame();
    CHECK(!dlg.on, "B1: next Confirm dismisses alert modal");

    /* B1 + B19: Ranked forfeit dialog stays open AND replayed game (new match_id) launches cleanly */
    printf("=== UI Test 6 (B1 + B19): Ranked forfeit modal & replayed ranked match_id ===\n");
    memset(&m_set, 0, sizeof m_set);
    m_set.state = OC_READY;
    m_set.phase = OC_SET_STRIKE;
    m_set.game = 1;
    m_set.pool_n = 2; m_set.pool[0] = 31; m_set.pool[1] = 32;
    nav_n = 2; nav[0] = S_HUB; nav[1] = S_STRIKE; strikeEnter();
    m_next_input = MenuInput_Back;
    mnOnlineHub_Frame();
    CHECK(dlg.on && dlg.yesno && strstr(dlg.msg[0], "FORFEIT") != NULL,
          "B1: Circle in ranked strike keeps FORFEIT dialog open on frame 0");
    dlg.on = false;

    /* B19: Launch game 1 with match_id M1 -> same M1 shows counting -> new M2 with same game=1 launches! */
    m_set.phase = OC_SET_READY;
    m_set.game = 1;
    m_set.stage = 31;
    snprintf(m_match_id_str, sizeof m_match_id_str, "M1");
    ranked_launched_game = 0; ranked_launched_match[0] = 0;
    m_launch_calls = 0; m_launch_ret = true;
    m_next_input = MenuInput_Confirm;
    mnOnlineHub_Frame();
    CHECK(m_launch_calls == 1 && strcmp(ranked_launched_match, "M1") == 0,
          "B19: ranked game 1 launches and records match_id M1");

    reset_captured_text();
    m_next_input = MenuInput_Confirm;
    mnOnlineHub_Frame();
    CHECK(m_launch_calls == 1 && captured_contains("GAME 1 IS BEING COUNTED"),
          "B19: same match_id M1 waits on GAME 1 IS BEING COUNTED");

    snprintf(m_match_id_str, sizeof m_match_id_str, "M2"); /* server created replay match for game 1 */
    m_next_input = MenuInput_Confirm;
    mnOnlineHub_Frame();
    CHECK(m_launch_calls == 2 && strcmp(ranked_launched_match, "M2") == 0,
          "B19: replayed game 1 with new match_id M2 launches cleanly instead of locking spinner");

    /* 7. B16, A33, B27, C22, C54, D35, D40 */
    printf("=== UI Test 7 (B16, A33, B27, C22, C54, D35, D40): UI polish & v1.0 scope ===\n");
    createEnter();
    CHECK(cr.max_spectators == 0, "B16: createEnter defaults max_spectators to 0");
    reset_captured_text();
    uiBegin(); createFrame(0); uiEnd();
    CHECK(!captured_contains("SPECTATORS"), "B16: SPECTATORS row hidden in createFrame");

    reset_captured_text();
    m_rooms.rows[0].joinable = false; m_rooms.rows[0].max_spectators = 2;
    m_room_join_calls = 0;
    uiBegin(); roomsFrame(MenuInput_YButton); uiEnd();
    CHECK(!captured_contains("WATCH") && m_room_join_calls == 0,
          "B16: WATCH prompt hidden and Y spectate disabled in roomsFrame");

    reset_captured_text();
    uiBegin(); settingsFrame(0); uiEnd();
    CHECK(!captured_contains("SAVE REPLAYS") && captured_contains("CONNECTION TEST"),
          "A33: SAVE REPLAYS row hidden in settingsFrame");

    reset_captured_text();
    m_acct.registered = false;
    nameEnter();
    uiBegin(); nameFrame(0); uiEnd();
    CHECK(captured_contains("IP ADDRESS") && captured_contains("RELAY ONLY") && captured_contains("MELEE.PSVITA.DEV"),
          "B27: nameFrame shows IP/Relay Only/melee.psvita.dev privacy notice");

    /* C22: guest has no READY prompt; host with 1 player blocked from START */
    m_room.you_host = false;
    reset_captured_text();
    uiBegin(); lobbyFrame(0); uiEnd();
    CHECK(!captured_contains("READY") || m_room.members[0].ready, "C22: guest footer drops non-functional A READY");
    /* Verify directly by clearing member ready flag so only footer could emit READY */
    m_room.members[0].ready = false;
    reset_captured_text();
    uiBegin(); lobbyFrame(0); uiEnd();
    CHECK(!captured_contains("READY"), "C22: guest lobby footer has no READY prompt");
    m_room.you_host = true;
    m_room.member_count = 1;
    m_room_start_calls = 0; m_launch_calls = 0;
    notice_line[0] = 0;
    uiBegin(); lobbyFrame(MenuInput_StartButton); uiEnd();
    CHECK(m_room_start_calls == 0 && m_launch_calls == 0 && strcmp(notice_line, "NEED AT LEAST 2 PLAYERS") == 0,
          "C22: host START blocked with NEED AT LEAST 2 PLAYERS when member_count < 2");

    /* C54: Connection Test hides unmeasured NAT TYPE / PORT MAPPING and wraps verdict */
    memset(&m_ct, 0, sizeof m_ct);
    m_ct.done = true;
    m_ct.step[OC_CT_WIFI] = m_ct.step[OC_CT_CLOCK] = m_ct.step[OC_CT_SERVER] = m_ct.step[OC_CT_RELAY] = OC_STEP_OK;
    snprintf(m_ct.detail[OC_CT_SERVER], 40, "answered in 25 ms");
    snprintf(m_ct.verdict, 96, "The service is reachable. A direct link or the relay will be chosen per match.");
    reset_captured_text();
    uiBegin(); conntestFrame(0); uiEnd();
    CHECK(!captured_contains("NAT TYPE") && !captured_contains("PORT MAPPING") && captured_contains("RELAY SERVER"),
          "C54: Connection Test omits unmeasured NAT TYPE and PORT MAPPING rows");

    /* D35: PS TV greys out NEARBY with VITA ONLY */
    m_is_pstv = true;
    m_launch_calls = 0;
    directEnter();
    dir_sel = 4;
    reset_captured_text();
    uiBegin(); directFrame(MenuInput_Confirm); uiEnd();
    CHECK(captured_contains("VITA ONLY") && m_launch_calls == 0,
          "D35: PS TV shows VITA ONLY on NEARBY and blocks launch");
    m_is_pstv = false;

    /* D40: Single-char non-face prompts (<, >, L) render as text chips instead of blank circles */
    reset_captured_text();
    {
        Prompt pr_test[] = { { ">", "LIVE LIST" }, { "<", "MENU" }, { "L", "SETTINGS" } };
        uiBegin(); chromeFooter(NULL, pr_test, 3); uiEnd();
    }
    CHECK(captured_contains(">") && captured_contains("<") && captured_contains("L"),
          "D40: single-char non-face prompts >, <, L render via text chip");

    /* 8. B17, C55, C56, C62, D41, D98, D100 */
    printf("=== UI Test 8 (B17, C55, C56, C62, D41, D98, D100): Polling, errors, tracking, cancel ===\n");
    /* B17: Hub poll interval is 60s (not 20s) and pauses when not active */
    mnOnlineHub_Create();
    m_acct.registered = true;
    m_status.state = OC_READY; m_status.maintenance = false;
    m_status_req_calls = 0;
    {
        int f;
        for (f = 0; f < 60 * 25; f++) { uiBegin(); hubFrame(0); uiEnd(); }
        CHECK(m_status_req_calls == 0, "B17: hub does not poll status at 25s (calls=%d)", m_status_req_calls);
        for (f = 0; f < 60 * 36; f++) { uiBegin(); hubFrame(0); uiEnd(); }
        CHECK(m_status_req_calls == 1, "B17: hub polls status once at 60s (calls=%d)", m_status_req_calls);
        nav_n = 2; nav[1] = S_SETTINGS;
        for (f = 0; f < 60 * 65; f++) { uiBegin(); hubFrame(0); uiEnd(); }
        CHECK(m_status_req_calls == 1, "B17: hub does not poll when hub screen is not active");
    }

    /* C55: searchFrame error without cooldown shows oc_error() + IDLE shows SEARCH ENDED */
    memset(&m_queue, 0, sizeof m_queue);
    m_queue.state = OC_ERROR; m_queue.cooldown_sec = 0;
    snprintf(m_err_str, sizeof m_err_str, "The online service could not be reached.");
    m_queue_start_calls = 0;
    reset_captured_text();
    uiBegin(); searchFrame(MenuInput_Confirm); uiEnd();
    CHECK(!captured_contains("QUEUE COOLDOWN") && captured_contains("The online service could not be") && captured_contains("reached.") && m_queue_start_calls == 1,
          "C55: searchFrame OC_ERROR without cooldown shows real oc_error() and retries on Confirm");
    m_queue.state = OC_IDLE;
    m_queue_start_calls = 0;
    reset_captured_text();
    uiBegin(); searchFrame(MenuInput_Confirm); uiEnd();
    CHECK(captured_contains("SEARCH ENDED") && captured_contains("SEARCH AGAIN") && m_queue_start_calls == 1,
          "C55: searchFrame OC_IDLE shows SEARCH ENDED - PRESS CROSS TO SEARCH AGAIN and retries");

    /* C56: friendsFrame options menu tracks by code across list reorder */
    m_room.state = OC_IDLE;
    memset(&m_friends, 0, sizeof m_friends);
    m_friends.state = OC_READY;
    m_friends.count = 2;
    snprintf(m_friends.friends[0].name, 16, "Bob"); snprintf(m_friends.friends[0].code, 20, "BOB#222"); m_friends.friends[0].presence = OC_ONLINE;
    snprintf(m_friends.friends[1].name, 16, "Carol"); snprintf(m_friends.friends[1].code, 20, "CAROL#333"); m_friends.friends[1].presence = OC_OFFLINE;
    friendsEnter(); m_friends.state = OC_READY;
    uiBegin(); friendsFrame(MenuInput_Confirm); uiEnd(); /* open menu on Bob */
    CHECK(fr_menu == 1 && strcmp(fr_menu_code, "BOB#222") == 0, "C56: friends menu tracks BOB#222 by code");
    /* Reorder: Carol enters an open room so she sorts ahead of Bob! */
    m_friends.friends[1].presence = OC_IN_ROOM; snprintf(m_friends.friends[1].room, 8, "RM1");
    m_friend_block_calls = 0;
    /* Move to BLOCK (CALL=0, PROFILE=1, REMOVE=2, BLOCK=3) */
    fr_msel = 3;
    uiBegin(); friendsFrame(MenuInput_Confirm); uiEnd();
    CHECK(m_friend_block_calls == 1 && strcmp(m_friend_block_code, "BOB#222") == 0,
          "C56: friends menu still blocks BOB#222 after Carol sorted to index 0 (got %s)", m_friend_block_code);
    /* Reopen on Bob, then remove Bob from list -> menu closes cleanly without blocking Carol! */
    fr_sel = 1;
    uiBegin(); friendsFrame(MenuInput_Confirm); uiEnd();
    CHECK(fr_menu == 1 && strcmp(fr_menu_code, "BOB#222") == 0, "C56: reopened menu on BOB#222");
    m_friends.friends[0] = m_friends.friends[1];
    m_friends.count = 1;
    m_friend_block_calls = 0;
    fr_msel = 3;
    uiBegin(); friendsFrame(MenuInput_Confirm); uiEnd();
    CHECK(fr_menu == 0 && m_friend_block_calls == 0, "C56: friends menu closes cleanly if target disappears");

    /* C56: roomsFrame tracks selected room by code across refresh reorder */
    memset(&m_rooms, 0, sizeof m_rooms);
    m_rooms.state = OC_READY; m_rooms.count = 2;
    snprintf(m_rooms.rows[0].code, 8, "AAA111"); m_rooms.rows[0].compatible = m_rooms.rows[0].joinable = true;
    snprintf(m_rooms.rows[1].code, 8, "BBB222"); m_rooms.rows[1].compatible = m_rooms.rows[1].joinable = true;
    roomsEnter(); m_rooms.state = OC_READY;
    uiBegin(); roomsFrame(MenuInput_Down); uiEnd(); /* highlight BBB222 */
    /* Swap order as if server poll reordered them */
    { OcRoomSummary tmp = m_rooms.rows[0]; m_rooms.rows[0] = m_rooms.rows[1]; m_rooms.rows[1] = tmp; }
    m_room_join_calls = 0;
    uiBegin(); roomsFrame(MenuInput_Confirm); uiEnd();
    CHECK(m_room_join_calls == 1 && strcmp(m_room_join_code, "BBB222") == 0,
          "C56: roomsFrame joins BBB222 after background reorder (got %s)", m_room_join_code);

    /* C62: Hub OFFLINE shows oc_error() + CANNOT REACH SERVICE + HTTP 426 UPDATE REQUIRED modal */
    mnOnlineHub_Create();
    m_status.state = OC_ERROR;
    snprintf(m_err_str, sizeof m_err_str, "The Vita's date and time look wrong.");
    m_update_req = false;
    reset_captured_text();
    notice_line[0] = 0;
    uiBegin(); hubFrame(MenuInput_Confirm); uiEnd();
    CHECK(captured_contains("date and time") && strstr(notice_line, "CANNOT REACH SERVICE") != NULL,
          "C62: hub OFFLINE displays oc_error() and CANNOT REACH SERVICE notice");
    m_update_req = true;
    snprintf(m_err_str, sizeof m_err_str, "Please update the game to keep playing online.");
    mnOnlineHub_Create();
    m_next_input = 0;
    mnOnlineHub_Frame();
    CHECK(dlg.on && strcmp(dlg.msg[0], "UPDATE REQUIRED") == 0,
          "C62: HTTP 426 / update_required displays UPDATE REQUIRED modal");
    m_update_req = false;

    /* D41: START toast zeroes `in` so PAD_CONFIRM does not fire hub menu row underneath */
    mnOnlineHub_Create();
    m_acct.registered = true; m_status.state = OC_READY; m_status.maintenance = false;
    m_toast_pending = true;
    snprintf(m_toast_text, sizeof m_toast_text, "Bob invited you to a room");
    snprintf(m_toast_room, sizeof m_toast_room, "INV777");
    m_next_input = 0;
    mnOnlineHub_Frame(); /* pops toast onto screen */
    m_room_join_calls = 0;
    m_next_input = MenuInput_StartButton | MenuInput_Confirm;
    mnOnlineHub_Frame();
    CHECK(m_room_join_calls == 1 && strcmp(m_room_join_code, "INV777") == 0 && nav[nav_n - 1] == S_HUB,
          "D41: START on active toast joins invite without double-firing menu row underneath");

    /* D98: B cancels wait box + ignores late response; failed IME shows KEYBOARD NOT AVAILABLE */
    CHECK(wait_for == W_JOIN, "D98: wait box active after toast join");
    m_op = OC_LOADING;
    reset_captured_text();
    m_next_input = 0;
    mnOnlineHub_Frame();
    CHECK(captured_contains("PRESS CIRCLE TO CANCEL"), "D98: wait box shows PRESS CIRCLE TO CANCEL");
    m_next_input = MenuInput_Back;
    mnOnlineHub_Frame();
    CHECK(wait_for == W_NONE && strcmp(notice_line, "CANCELLED") == 0, "D98: Circle cancels wait box");
    m_op = OC_READY; m_room.state = OC_READY;
    m_next_input = 0;
    mnOnlineHub_Frame();
    CHECK(nav[nav_n - 1] == S_HUB, "D98: late oc_op() response after cancel is ignored");

    m_ime_avail = 0; notice_line[0] = 0;
    startKeyboard(K_NAME, "NAME", "", 10);
    CHECK(kb_why == K_NONE && strcmp(notice_line, "KEYBOARD NOT AVAILABLE") == 0,
          "D98: unavailable IME shows KEYBOARD NOT AVAILABLE notice");
    m_ime_avail = 1; notice_line[0] = 0; m_kb_state = -1;
    startKeyboard(K_NAME, "NAME", "", 10);
    handleKeyboard();
    CHECK(kb_why == K_NONE && strcmp(notice_line, "KEYBOARD NOT AVAILABLE") == 0,
          "D98: immediate IME open failure shows KEYBOARD NOT AVAILABLE notice");

    /* D100: Rooms, Friends, Leaderboards error states show oc_error() + PRESS CROSS TO RETRY */
    snprintf(m_err_str, sizeof m_err_str, "Server unreachable");
    m_rooms.state = OC_ERROR; m_rooms_req_calls = 0;
    reset_captured_text();
    uiBegin(); roomsFrame(MenuInput_Confirm); uiEnd();
    CHECK(captured_contains("Server unreachable") && captured_contains("PRESS CROSS TO RETRY") && m_rooms_req_calls == 1,
          "D100: roomsFrame OC_ERROR shows oc_error() + PRESS CROSS TO RETRY and retries on Confirm");

    m_friends.state = OC_ERROR; m_friends_req_calls = 0;
    reset_captured_text();
    uiBegin(); friendsFrame(MenuInput_Confirm); uiEnd();
    CHECK(captured_contains("Server unreachable") && captured_contains("PRESS CROSS TO RETRY") && m_friends_req_calls == 1,
          "D100: friendsFrame OC_ERROR shows oc_error() + PRESS CROSS TO RETRY and retries on Confirm");

    m_board.state = OC_ERROR; m_board_req_calls = 0;
    reset_captured_text();
    uiBegin(); boardsFrame(MenuInput_Confirm); uiEnd();
    CHECK(captured_contains("Server unreachable") && captured_contains("PRESS CROSS TO RETRY") && m_board_req_calls == 1,
          "D100: boardsFrame OC_ERROR shows oc_error() + PRESS CROSS TO RETRY and retries on Confirm");

    printf("mnonline_gold_fix_test: %d failure(s)\n", g_fails);
    return g_fails ? 1 : 0;
}
