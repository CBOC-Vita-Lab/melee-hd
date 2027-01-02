/* Host unit test directly exercising mnonlinehub.c Gold Master fixes:
 *   1. afterPanel(): MenuInput_Back escapes BEFORE choosing AND WHILE waiting (mine != OC_AFTER_NONE),
 *      calling oc_after_choose(OC_AFTER_NEW) and showing the "LEAVE" prompt while waiting.
 *   2. lobbyFrame(): member menu tracks target slot/code and closes cleanly if the target leaves
 *      (never redirecting Kick/Mute/Block onto yourself or another player).
 *   3. keyboardAnswer(): 80-char chat messages are passed intact to oc_room_chat_send() (not truncated at 39).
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
static int m_accept_calls = 0;
static char m_launch_code[24];
static int m_added = -1;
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
static int m_ime_open_rc = 0, m_ime_opens = 0, m_ime_aborts = 0;
static char m_ime_initial[128];
static char m_registered[32], m_added_code[32], m_unblocked[32], m_my_status[48];
static bool m_tap = false;
static float m_tap_x, m_tap_y;
static u64 m_repeat = 0;
static u32 m_next_input = 0;

/* Optional weak hooks overridden in test */
const char* hdsvc_match_id(void) { return m_match_id_str; }
bool hdsvc_update_required(void) { return m_update_req; }
bool melee_vita_is_pstv(void) { return m_is_pstv; }
int hd_ime_available(void) { return m_ime_avail; }
int hdsvc_friend_added(char* name, int cap) { snprintf(name, (size_t)cap, "Bob"); return m_added; }
bool gmOnline_HubLaunch(int what, const char* arg) {
    snprintf(m_launch_code, sizeof m_launch_code, "%s", arg ? arg : "");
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
static float g_captured_y[256];
static int g_captured_n = 0;

static void reset_captured_text(void) { g_captured_n = 0; }
static bool captured_contains(const char* needle) {
    int a, i;
    for (i = 0; i < g_captured_n; i++) {
        if (strstr(g_captured_text[i], needle) != NULL) return true;
    }
    for (a = 0; a < A_COUNT; a++) {
        Slot* s = slots_of(a);
        for (i = 0; i < cur[a] && i < pool_n[a]; i++) {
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
u64 gm_801A36C0(u8 port) { (void)port; return m_repeat; }
/* a finger (mntouch.c) */
void mnTouch_Begin(void) {}
void mnTouch_Row(float x, float y, float w, float h, bool sel, u32 p) { (void)x;(void)y;(void)w;(void)h;(void)sel;(void)p; }
void mnTouch_RowPart(float x, float w, u32 p) { (void)x;(void)w;(void)p; }
void mnTouch_Tab(float x, float y, float w, float h, bool sel) { (void)x;(void)y;(void)w;(void)h;(void)sel; }
void mnTouch_Button(float x, float y, float w, float h, u32 p) { (void)x;(void)y;(void)w;(void)h;(void)p; }
bool mnTouch_TakeTap(float* x, float* y) { if (!m_tap) return false; m_tap = false; *x = m_tap_x; *y = m_tap_y; return true; }
void mnOnlineLobby_CreateBackdrop(void) {}
void mnOnlineLobby_Destroy(void) {}

void HSD_SisLib_803A5CC4(HSD_Text* t) { (void)t; }
HSD_Text* HSD_SisLib_803A6754(s32 a, s32 b) { (void)a; return &g_dummy_tx[b >= 0 && b < A_COUNT ? b : 0]; }
int HSD_SisLib_803A6B98(HSD_Text* t, float x, float y, const char* fmt, ...) {
    (void)t; (void)x;
    if (fmt && fmt[0] && g_captured_n < 256) {
        va_list ap;
        g_captured_y[g_captured_n] = y;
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
void oc_register(const char* n) { snprintf(m_registered, sizeof m_registered, "%s", n); }
void oc_rename(const char* n) { (void)n; }
void oc_set_relay_only(bool on) { (void)on; }
void oc_set_input_delay(int d) { (void)d; }
void oc_set_ping_hud(bool on) { (void)on; }
void oc_set_replays(bool on) { (void)on; }
void oc_delete_account(void) {}
OcState oc_op(void) { return m_op; }
/* the console's own keyboard: m_ime_open_rc = what opening answers, m_kb_state = what polling answers (0 = still up) */
int hd_ime_open(const char* t, const char* i, int m, int k) { (void)t; (void)m; (void)k; m_ime_opens++; snprintf(m_ime_initial, sizeof m_ime_initial, "%s", i); return m_ime_open_rc; }
void hd_ime_abort(void) { m_ime_aborts++; }
int hd_ime_poll(char* out, int out_size) {
    int r = m_kb_state;
    m_kb_state = 0;
    if (r == 1) snprintf(out, (size_t)out_size, "%s", m_kb_reply);
    return r;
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
void oc_friend_add(const char* c) { snprintf(m_added_code, sizeof m_added_code, "%s", c); }
void oc_friend_accept(const char* c) { (void)c; m_accept_calls++; }
void oc_friend_decline(const char* c) { (void)c; }
void oc_friend_remove(const char* c) { (void)c; }
void oc_friend_block(const char* c) {
    m_friend_block_calls++;
    snprintf(m_friend_block_code, sizeof m_friend_block_code, "%s", c ? c : "");
}
void oc_friend_unblock(const char* c) { snprintf(m_unblocked, sizeof m_unblocked, "%s", c); }
void oc_friend_invite(const char* c) { (void)c; }
void oc_friend_set_status(const char* t) { snprintf(m_my_status, sizeof m_my_status, "%s", t); }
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

/* ---- the game's own keyboard, whole frames of the hub ------------------ */
static int peak[A_COUNT];   /* the most text slots any frame asked for */
static void slotPeak(void) { int a; for (a = 0; a < A_COUNT; a++) if (cur[a] > peak[a]) peak[a] = cur[a]; }
static void kbf(u32 in) { m_next_input = in; mnOnlineHub_Frame(); slotPeak(); m_next_input = 0; }
static void tapAt(float x, float y) { m_tap = true; m_tap_x = x; m_tap_y = y; kbf(0); }
static void tapKey(char c) {
    int r, i;
    for (r = 0; r < 4; r++) for (i = 0; i < 10; i++) if (kbKeyAt(r, i) == c) { tapAt(KB_X + i * KB_PITCH_X + KB_KEY_W / 2, KB_Y + r * KB_PITCH_Y + KB_KEY_H / 2); return; }
    CHECK(false, "no key for '%c' on this page", c);
}
static void tapFn(int f) { tapAt(kb_fn[f].x + kb_fn[f].w / 2, KB_Y + 4 * KB_PITCH_Y + KB_KEY_H / 2); }
static void openKb(KbWhy why, const char* initial, int max) {
    nav_n = 1; nav[0] = S_HUB; dlg.on = false; wait_for = W_NONE; notice_line[0] = 0;
    startKeyboard(why, "TITLE", initial, max);
    kbf(MenuInput_AButton | MenuInput_Confirm);   /* the press that opened it must not type */
}
static void keyboardTests(void)
{
    static const u32 dirs[4] = { MenuInput_Up, MenuInput_Down, MenuInput_Left, MenuInput_Right };
    unsigned rnd = 12345;
    int i, k;
    printf("=== the keyboard ===\n");
    m_op = OC_IDLE; m_ime_opens = m_ime_aborts = 0;
    openKb(K_NAME, "", 10);
    CHECK(kb_why == K_NAME && kb.text[0] == 0, "the press that opens it types nothing");
    tapKey('F'); tapKey('o'); tapKey('x');
    CHECK(!strcmp(kb.text, "Fox"), "a finger types: one capital, then small letters (%s)", kb.text);
    kbf(MenuInput_LTrigger); tapKey('Z');
    CHECK(!strcmp(kb.text, "FoxZ"), "L: capitals (%s)", kb.text);
    m_repeat = PAD_BUTTON_X; kbf(0); kbf(0); m_repeat = 0;
    CHECK(!strcmp(kb.text, "Fo"), "holding SQUARE deletes on (%s)", kb.text);
    kbf(MenuInput_YButton); tapFn(KBF_SPACE); tapKey('1');
    CHECK(!strcmp(kb.text, "Fo  1"), "TRIANGLE and SPACE (%s)", kb.text);
    tapFn(KBF_DELETE); tapFn(KBF_DELETE); tapFn(KBF_DELETE); tapFn(KBF_SYMBOLS);
    CHECK(!strcmp(kb.text, "Fo") && !kb.symbols, "no symbols in a name");
    tapAt(KB_X + 9 * KB_PITCH_X + 20, KB_Y + 2 * KB_PITCH_Y + 20);
    CHECK(!strcmp(kb.text, "Fo"), "a key that does not belong in a name does nothing");
    CHECK(m_ime_opens == 0, "the console's keyboard is never opened unasked");
    m_registered[0] = 0;
    kbf(MenuInput_StartButton | MenuInput_Confirm);
    CHECK(kb_why == K_NONE && !strcmp(m_registered, "Fo") && wait_for == W_REGISTER, "START: done, and the name is registered");
    openKb(K_NAME, "Fox", 10);
    m_registered[0] = 0;
    kbf(MenuInput_Back);
    CHECK(kb_why == K_NONE && !m_registered[0] && wait_for == W_NONE, "CIRCLE: cancelled, nothing sent");
    openKb(K_NAME, "Fox", 10); tapFn(KBF_CANCEL);
    CHECK(kb_why == K_NONE && !m_registered[0], "CANCEL key");
    openKb(K_NAME, "", 10); kbf(MenuInput_StartButton | MenuInput_Confirm);
    CHECK(kb_why == K_NONE && !m_registered[0] && !dlg.on, "an empty answer is a cancel");

    openKb(K_FRIENDADD, "", 18);
    tapKey('W'); tapKey('S'); tapKey('#'); tapKey('1'); tapKey('5'); tapKey('4');
    CHECK(!strcmp(kb.text, "WS#154"), "a code: capitals and # (%s)", kb.text);
    tapFn(KBF_DONE);
    CHECK(!strcmp(m_added_code, "WS#154") && wait_for == W_FRIENDADD, "DONE key: the request goes to %s", m_added_code);

    openKb(K_CHAT, "", 80);
    tapKey('G'); tapKey('g'); kbf(MenuInput_RTrigger); tapKey('!'); tapKey('?'); kbf(MenuInput_RTrigger); tapKey('a');
    CHECK(!strcmp(kb.text, "Gg!?a"), "chat: symbols with R (%s)", kb.text);
    for (i = 0; i < 100; i++) tapKey('a');
    CHECK(strlen(kb.text) == 80, "stops at 80 characters (%d)", (int) strlen(kb.text));
    m_last_chat[0] = 0; tapFn(KBF_DONE);
    CHECK(strlen(m_last_chat) == 80, "80 characters reach the room");

    /* the console's keyboard: every way out leads back */
    openKb(K_CHAT, "", 80); tapKey('H'); tapKey('i');
    m_ime_open_rc = -1; tapAt(535, 100); m_ime_open_rc = 0;
    CHECK(!kb.sys && kb_why == K_CHAT && !strcmp(kb.text, "Hi") && notice_line[0], "VITA KEYBOARD that does not open: a notice, and the text stays");
    m_ime_avail = 0; i = m_ime_opens; tapAt(535, 100); m_ime_avail = 1;
    CHECK(!kb.sys && m_ime_opens == i && kb_why == K_CHAT, "VITA KEYBOARD that is not available is not opened");
    tapAt(535, 100);
    CHECK(kb.sys && !strcmp(m_ime_initial, "Hi"), "VITA KEYBOARD opens with the text so far");
    for (i = 0; i < 600; i++) kbf(0);
    CHECK(kb.sys, "it may stay open as long as it likes");
    m_ime_aborts = 0; kbf(MenuInput_Back);
    CHECK(m_ime_aborts == 1, "nothing on the screen: CIRCLE sends it away");
    for (i = 0; i < 61; i++) kbf(0);
    CHECK(!kb.sys && kb_why == K_CHAT && !strcmp(kb.text, "Hi"), "... and this keyboard is back with the text, even when the system never answers");
    tapAt(535, 100); m_kb_state = -1; kbf(0);
    CHECK(!kb.sys && kb_why == K_CHAT, "cancelled there: back here");
    tapAt(535, 100); snprintf(m_kb_reply, sizeof m_kb_reply, "Hello there"); m_kb_state = 1; m_last_chat[0] = 0; kbf(0);
    CHECK(kb_why == K_NONE && !strcmp(m_last_chat, "Hello there"), "accepted there: done (%s)", m_last_chat);

    /* an invite while typing: it stays off the keys, START still means DONE, and it can be answered afterwards */
    wait_for = W_NONE; m_op = OC_IDLE; m_room.state = OC_IDLE; toast.t = 0; toast.missed = false;
    openKb(K_CHAT, "", 80); tapKey('H');
    m_toast_pending = true; snprintf(m_toast_text, sizeof m_toast_text, "Bob invited you to a room"); snprintf(m_toast_room, sizeof m_toast_room, "INV777");
    { int over = 0, hint = 0, wrong = 0;
      for (i = 0; i < 400; i++) {
          int j;
          reset_captured_text(); kbf(0);
          if (!captured_contains("Bob invited you")) continue;
          hint += captured_contains("FINISH TYPING TO JOIN");
          wrong += captured_contains("PRESS START TO JOIN");
          for (j = 0; j < g_captured_n; j++) if (strstr(g_captured_text[j], "Bob invited") && g_captured_y[j] * 1.0f > KB_Y - 60.0f) over++;
      }
      CHECK(hint == 300 && wrong == 0 && over == 0, "an invite while typing: shown %d frames, %d with the wrong hint, %d over the keyboard", hint, wrong, over);
    }
    m_room_join_calls = 0; m_last_chat[0] = 0;
    kbf(MenuInput_StartButton | MenuInput_Confirm);
    CHECK(m_room_join_calls == 0 && !strcmp(m_last_chat, "H") && kb_why == K_NONE, "START finishes the text and joins nothing");
    wait_for = W_NONE; dlg.on = false; nav_n = 1; nav[0] = S_HUB;
    reset_captured_text(); kbf(0);
    CHECK(captured_contains("PRESS START TO JOIN"), "the invite comes up again when the player is free");
    kbf(MenuInput_StartButton | MenuInput_Confirm);
    CHECK(m_room_join_calls == 1 && !strcmp(m_room_join_code, "INV777"), "... and START joins");
    wait_for = W_NONE; m_room.state = OC_IDLE; toast.t = 0; toast.missed = false;
    openKb(K_CHAT, "", 80); m_toast_pending = true; kbf(0);
    for (i = 0; i < 7300; i++) kbf(0);
    kbf(MenuInput_Back); reset_captured_text(); kbf(0);
    CHECK(!captured_contains("Bob invited you"), "two minutes later it is not brought up again");
    openKb(K_CHAT, "", 80); m_toast_pending = true; kbf(0);
    m_room.state = OC_READY; snprintf(m_room.code, sizeof m_room.code, "INV777");
    kbf(MenuInput_Back); reset_captured_text(); kbf(0);
    CHECK(!captured_contains("Bob invited you"), "nor when the player is in that room already");
    memset(&m_room, 0, sizeof m_room); toast.t = 0; toast.missed = false; nav_n = 1; nav[0] = S_HUB;
    memset(&dlg, 0, sizeof dlg); dlg.on = true; m_toast_pending = true; kbf(0); reset_captured_text(); kbf(0);
    CHECK(captured_contains("CLOSE THIS BOX TO JOIN") && !captured_contains("PRESS START TO JOIN"), "over a question: the hint says to close it");
    m_room_join_calls = 0; kbf(MenuInput_StartButton); CHECK(m_room_join_calls == 0, "... and START does not join under it");
    dlg.on = false; toast.t = 0; toast.missed = false;

    /* any keys at all: the cursor is always on a usable key, the text inside its limits, and CIRCLE always closes it */
    for (k = 0; k < 3; k++) {
        static const KbWhy whys[3] = { K_NAME, K_FRIENDADD, K_CHAT };
        static const int maxs[3] = { 10, 18, 80 };
        int bad = 0;
        openKb(whys[k], "", maxs[k]);
        for (i = 0; i < 20000; i++) {
            size_t n, j;
            rnd = rnd * 1103515245u + 12345u;
            switch ((rnd >> 16) % 12) {
            case 0: case 1: case 2: case 3: case 4: case 5: kbf(dirs[(rnd >> 20) & 3]); break;
            case 6: case 7: kbf(MenuInput_AButton | MenuInput_Confirm); break;
            case 8: tapAt((float) ((rnd >> 8) % 900) - 130, (float) ((rnd >> 18) % 480)); break;
            case 9: kbf((rnd >> 24) & 1 ? MenuInput_LTrigger : MenuInput_RTrigger); break;
            case 10: m_repeat = PAD_BUTTON_X; kbf(0); m_repeat = 0; break;
            default: kbf(MenuInput_YButton); break;
            }
            if (kb.sys) { m_kb_state = -1; kbf(0); }
            if (kb_why == K_NONE) { dlg.on = false; wait_for = W_NONE; openKb(whys[k], "", maxs[k]); continue; }
            n = strlen(kb.text);
            if ((int) n > maxs[k]) bad++;
            for (j = 0; j < n; j++) if (!kbAllows(kb.text[j])) bad++;
            if (kb.row < 0 || kb.row > KB_ROW_SYSTEM) bad++;
            else if (kb.row < KB_ROW_FN ? kbKeyAt(kb.row, kb.col) == 0 : kb.row == KB_ROW_FN && !kbFnEnabled(kb.fn)) bad++;
        }
        CHECK(bad == 0, "20000 random presses (%d): %d bad states", k, bad);
        kbf(MenuInput_Back);
        CHECK(kb_why == K_NONE, "and CIRCLE closes it");
    }
    dlg.on = false; wait_for = W_NONE;
    nav_n = 1; nav[0] = S_HUB;
}

/* ---- friends and direct connect by code ---------------------------------- */
static void twoFriends(void) {
    memset(&m_friends, 0, sizeof m_friends);
    m_friends.state = OC_READY;
    m_friends.count = 2;
    snprintf(m_friends.friends[0].name, 16, "Bob"); snprintf(m_friends.friends[0].code, 20, "BOB#222"); m_friends.friends[0].presence = OC_ONLINE;
    snprintf(m_friends.friends[1].name, 16, "Carol"); snprintf(m_friends.friends[1].code, 20, "CAROL#333"); m_friends.friends[1].presence = OC_OFFLINE;
}
static void frame(void (*screen)(u32), u32 in) { uiBegin(); screen(in); slotPeak(); uiEnd(); }

static void friendsTests(void) {
    static const struct { const char* typed; const char* code; } codes[] = {
        { "KIRA#482", "KIRA#482" }, { "kira-482", "KIRA#482" }, { "kira 482", "KIRA#482" }, { "KIRA # 482", "KIRA#482" },
        { "KIRA482", "KIRA#482" }, { "AB12#1234", "AB12#1234" },
        { "KIRA", NULL }, { "KIRA#48", NULL }, { "ABCD EFGH", NULL }, { "ACE1234", NULL }, { "TOOLONGTAG#482", NULL }, { "KIRA##482", NULL },
    };
    size_t i;
    char out[24];
    int act;

    printf("=== friends ===\n");
    for (i = 0; i < sizeof codes / sizeof codes[0]; i++) {
        bool ok = normalizeConnectInput(codes[i].typed, out, sizeof out);
        CHECK(codes[i].code ? ok && !strcmp(out, codes[i].code) : !ok, "connect code '%s' -> %s", codes[i].typed, ok ? out : "refused");
    }

    memset(&dlg, 0, sizeof dlg); wait_for = W_NONE; kb_why = K_NONE;
    memset(&m_room, 0, sizeof m_room);

    /* the action under the menu cursor stays when the menu's rows change */
    twoFriends(); friendsEnter();
    frame(friendsFrame, 0);
    frame(friendsFrame, MenuInput_Confirm);                  /* Bob's menu: CALL, PROFILE, REMOVE, BLOCK */
    frame(friendsFrame, MenuInput_Down);
    frame(friendsFrame, MenuInput_Down);                     /* REMOVE */
    m_friends.friends[0].presence = OC_IN_ROOM; snprintf(m_friends.friends[0].room, 8, "RM1"); /* JOIN appears on top */
    frame(friendsFrame, MenuInput_Confirm);
    CHECK(dlg.on && dlg.action == DA_REMOVE && !strcmp(dlg.arg, "BOB#222"), "menu: REMOVE stays REMOVE when JOIN appears (dialog %d)", (int) dlg.action);
    memset(&dlg, 0, sizeof dlg);
    m_friend_block_calls = 0;
    twoFriends(); m_friends.friends[0].presence = OC_IN_ROOM; snprintf(m_friends.friends[0].room, 8, "RM1"); friendsEnter();
    frame(friendsFrame, 0);
    frame(friendsFrame, MenuInput_Confirm);                  /* JOIN, CALL, PROFILE, REMOVE, BLOCK */
    for (act = 0; act < 3; act++) frame(friendsFrame, MenuInput_Down); /* REMOVE */
    m_friends.friends[0].presence = OC_ONLINE; m_friends.friends[0].room[0] = 0;
    frame(friendsFrame, MenuInput_Confirm);
    CHECK(m_friend_block_calls == 0 && dlg.on && dlg.action == DA_REMOVE, "menu: REMOVE does not turn into BLOCK when the room closes");
    memset(&dlg, 0, sizeof dlg);

    /* the list cursor stays on the player when the list is reordered */
    twoFriends(); friendsEnter();
    frame(friendsFrame, 0);                                   /* Bob is highlighted */
    m_friends.friends[1].presence = OC_IN_ROOM; snprintf(m_friends.friends[1].room, 8, "RM1"); /* Carol sorts first */
    frame(friendsFrame, MenuInput_Confirm);
    CHECK(fr_menu == 1 && !strcmp(fr_menu_code, "BOB#222"), "list: the press opens the player that was shown (%s)", fr_menu_code);
    twoFriends(); friendsEnter();
    frame(friendsFrame, 0);
    m_friends.friends[0] = m_friends.friends[1]; m_friends.count = 1;   /* Bob is gone */
    frame(friendsFrame, MenuInput_Confirm);
    CHECK(fr_menu == 0, "list: a press on a player that just left does nothing (%s)", fr_menu_code);

    /* accept and block wait for the service's answer, which may be a refusal */
    twoFriends(); m_friends.request_count = 1;
    snprintf(m_friends.requests[0].name, 16, "Dan"); snprintf(m_friends.requests[0].code, 20, "DAN#444");
    friendsEnter(); fr_tab = 1; m_op = OC_LOADING; notice_line[0] = 0; m_accept_calls = 0;
    frame(friendsFrame, 0);
    frame(friendsFrame, MenuInput_Confirm);
    frame(friendsFrame, MenuInput_Confirm);                   /* ACCEPT */
    CHECK(m_accept_calls == 1 && wait_for != W_NONE && !notice_line[0], "accept waits for the answer (notice '%s')", notice_line);
    m_op = OC_ERROR; handleWait();
    CHECK(dlg.on && !notice_line[0], "a refused accept is shown as a dialog");
    memset(&dlg, 0, sizeof dlg);

    /* the blocked players have a tab of their own, and unblocking waits for the answer */
    twoFriends(); m_friends.blocked_count = 1;
    snprintf(m_friends.blocked[0].name, 16, "Mal"); snprintf(m_friends.blocked[0].code, 20, "MAL#999");
    friendsEnter(); wait_for = W_NONE; dlg.on = false; m_unblocked[0] = 0; m_op = OC_LOADING;
    frame(friendsFrame, MenuInput_LTrigger);                  /* FRIENDS -> BLOCKED */
    reset_captured_text(); frame(friendsFrame, 0);
    CHECK(fr_tab == 3 && captured_contains("Mal") && captured_contains("MAL#999"), "blocked players are listed (tab %d)", fr_tab);
    frame(friendsFrame, MenuInput_Confirm);
    frame(friendsFrame, MenuInput_Confirm);                   /* UNBLOCK */
    CHECK(!strcmp(m_unblocked, "MAL#999") && wait_for != W_NONE, "unblock from the list (%s)", m_unblocked);
    wait_for = W_NONE; m_friends.blocked_count = 0; friendsEnter(); fr_tab = 3;
    reset_captured_text(); frame(friendsFrame, 0);
    CHECK(captured_contains("NOBODY BLOCKED"), "an empty block list says so");

    m_added = 1; wait_for = W_FRIENDADD; m_op = OC_READY; handleWait();
    CHECK(strstr(notice_line, "FRIENDS") != NULL && strstr(notice_line, "Bob") != NULL, "adding a friend again says so: '%s'", notice_line);
    m_added = 0; wait_for = W_FRIENDADD; handleWait();
    CHECK(!strcmp(notice_line, "FRIEND REQUEST SENT"), "a new request: '%s'", notice_line);

    /* quick call calls the contact that was shown */
    twoFriends(); m_acct.registered = true; m_status.state = OC_READY; m_status.maintenance = false;
    directEnter(); dir_pane = 1; nav_n = 1; nav[0] = S_DIRECT;
    m_friends.friends[1].presence = OC_ONLINE;
    frame(directFrame, 0);                                    /* Bob is highlighted */
    m_friends.friends[1].presence = OC_IN_ROOM; snprintf(m_friends.friends[1].room, 8, "RM1");
    m_launch_ret = true; m_launch_code[0] = 0;
    frame(directFrame, MenuInput_YButton);
    CHECK(!strcmp(m_launch_code, "BOB#222"), "quick call: calls the player shown (%s)", m_launch_code);

    /* hanging up before the service answered the call */
    m_room.state = OC_IDLE; m_op = OC_LOADING; wait_cancel_room = false; nav_n = 2; nav[0] = S_DIRECT; nav[1] = S_CALL; call_t = 0;
    frame(callFrame, MenuInput_Back);
    CHECK(wait_cancel_room, "hang up while dialling leaves the room when it arrives");
    wait_cancel_room = false; m_op = OC_IDLE; nav_n = 1; nav[0] = S_HUB;

    /* an invite can be answered from the list, long after its toast */
    twoFriends(); m_room.state = OC_IDLE;
    m_friends.invite_count = 1; snprintf(m_friends.invites[0].from_code, 20, "BOB#222"); snprintf(m_friends.invites[0].room, 8, "K7QM4D");
    nav_n = 2; nav[0] = S_HUB; nav[1] = S_FRIENDS; friendsEnter(); wait_for = W_NONE; dlg.on = false; kb_why = K_NONE;
    reset_captured_text(); frame(friendsFrame, 0);
    CHECK(captured_contains("INVITED YOU"), "the friend who invited you is marked");
    frame(friendsFrame, MenuInput_Confirm);
    reset_captured_text(); frame(friendsFrame, 0);
    CHECK(captured_contains("ACCEPT INVITE"), "his menu starts with ACCEPT INVITE");
    m_room_join_code[0] = 0; frame(friendsFrame, MenuInput_Confirm);
    CHECK(!strcmp(m_room_join_code, "K7QM4D") && wait_for == W_JOIN, "and it joins his room (%s)", m_room_join_code);
    wait_for = W_NONE;

    /* from a room: R opens the friends, whose menu invites and does not call away */
    twoFriends(); memset(&m_room, 0, sizeof m_room); m_room.state = OC_READY; m_room.you_host = true; m_room.member_count = 1; m_room.members[0].you = true;
    nav_n = 2; nav[1] = S_LOBBY; lobby_menu = 0;
    reset_captured_text(); frame(lobbyFrame, 0);
    CHECK(captured_contains("INVITE"), "the room shows R: INVITE");
    frame(lobbyFrame, MenuInput_RTrigger);
    CHECK(nav_n == 3 && nav[2] == S_FRIENDS, "R opens the friends");
    frame(friendsFrame, 0); frame(friendsFrame, MenuInput_Confirm);
    reset_captured_text(); frame(friendsFrame, 0);
    CHECK(captured_contains("INVITE TO MY ROOM") && !captured_contains("CALL FRIEND"), "their menu: INVITE TO MY ROOM, no call out of the room");
    frame(friendsFrame, MenuInput_Confirm);
    CHECK(wait_for == W_INVITE, "the invite is sent");
    m_op = OC_READY; handleWait(); m_op = OC_IDLE;
    CHECK(nav[nav_n - 1] == S_LOBBY && !strcmp(notice_line, "INVITE SENT"), "and the host is back in the room");
    wait_for = W_NONE; m_room.state = OC_IDLE;

    /* sent requests, a blocked player, a cleared status */
    twoFriends(); m_friends.sent_count = 6; snprintf(m_friends.sent[0], 16, "WolfPack99"); snprintf(m_friends.sent[1], 16, "WolfPack98"); snprintf(m_friends.sent[2], 16, "WolfPack97"); snprintf(m_friends.sent[3], 16, "WolfPack96");
    nav_n = 2; nav[1] = S_FRIENDS; friendsEnter();
    reset_captured_text(); frame(friendsFrame, 0);
    CHECK(captured_contains("WAITING FOR AN ANSWER: WolfPack99, WolfPack98, WolfPack97, WolfPack96 +2"), "sent requests are listed");
    kbOpen(KB_CODE, "", "ACE#123", 18); kb_why = K_FRIENDADD; keyboardAnswer(1);
    m_op = OC_ERROR; snprintf(m_err_str, sizeof m_err_str, "you blocked that player; unblock first"); handleWait();
    CHECK(dlg.on && dlg.action == DA_UNBLOCK && !strcmp(dlg.arg, "ACE#123"), "adding a blocked player offers to unblock");
    dlg.just_opened = false; dlg.sel = 0; m_unblocked[0] = 0; uiBegin(); dlgFrame(MenuInput_Confirm); uiEnd();
    CHECK(!strcmp(m_unblocked, "ACE#123"), "and does it (%s)", m_unblocked);
    wait_for = W_NONE; dlg.on = false; m_op = OC_IDLE;
    snprintf(m_my_status, sizeof m_my_status, "x"); kbOpen(KB_TEXT, "", "", 40); kb_why = K_STATUS; keyboardAnswer(1);
    CHECK(!m_my_status[0] && !strcmp(notice_line, "STATUS CLEARED"), "an empty status clears it");
    memset(&m_friends, 0, sizeof m_friends); nav_n = 1; nav[0] = S_HUB;
}

/* ---- every screen, filled to the brim: no frame may ask for more texts than there are slots ---- */
static void slotTests(void) {
    static const char* const nm[S_COUNT] = { "hub", "quick", "search", "rooms", "create", "lobby", "direct", "friends", "ranked", "strike", "boards", "profile", "conntest", "settings", "name", "after", "spectate", "call" };
    int s, i, a, over = 0, left = 0;
    memset(&m_prof, 0, sizeof m_prof); m_prof.state = OC_READY; snprintf(m_prof.name, sizeof m_prof.name, "KIRA"); snprintf(m_prof.code, sizeof m_prof.code, "KIRA#482"); m_prof.placed = true; m_prof.tier = OC_GOLD; m_prof.division = 2; m_prof.rating = 1500; m_prof.next_tier_rating = 1600; m_prof.sets = m_prof.wins = m_prof.losses = 9; m_prof.h2h_wins = 3; m_prof.streak = 4; m_prof.region = 2;
    for (i = 0; i < 3; i++) { m_prof.mains[i].ch = i; m_prof.mains[i].games = 9; m_prof.mains[i].usage_pct = 30; m_prof.mains[i].win_pct = 50; }
    memset(&m_matches, 0, sizeof m_matches); m_matches.state = OC_READY; m_matches.count = OC_MAX_MATCHES;
    for (i = 0; i < OC_MAX_MATCHES; i++) { snprintf(m_matches.rows[i].opp_name, 16, "PLAYER%d", i); m_matches.rows[i].kind = i % 3; m_matches.rows[i].rating_change = 12; m_matches.rows[i].stage = 2; m_matches.rows[i].age_min = 100 * i; }
    memset(&m_rooms, 0, sizeof m_rooms); m_rooms.state = OC_READY; m_rooms.count = m_rooms.total = OC_MAX_ROOMS;
    for (i = 0; i < OC_MAX_ROOMS; i++) { OcRoomSummary* r = &m_rooms.rows[i]; snprintf(r->code, 8, "AAA%03d", i); snprintf(r->name, 24, "ROOM %d", i); snprintf(r->host, 16, "HOST%d", i); r->players = 3; r->max_players = 4; r->max_spectators = 2; r->badges = 63; r->ping_ms = 40; r->joinable = r->compatible = true; r->region = 2; }
    memset(&m_room, 0, sizeof m_room); m_room.state = OC_READY; snprintf(m_room.code, 8, "K7QM4D"); snprintf(m_room.name, 24, "A ROOM WITH A LONG NAME"); m_room.you_host = true; m_room.member_count = OC_MAX_MEMBERS; m_room.max_players = 4; m_room.max_spectators = 2; m_room.badges = 63; m_room.rtt_ms = 40; m_room.p2p = true;
    for (i = 0; i < OC_MAX_MEMBERS; i++) { OcMember* m = &m_room.members[i]; m->slot = i; snprintf(m->name, 16, "MEMBER%d", i); snprintf(m->code, 20, "MEM%d#123", i); m->host = m->you = i == 0; m->ping_ms = 40; m->ch = i; m->spectator = i > 3; m->ready = true; m->muted = i == 2; }
    m_room.chat_count = OC_MAX_CHAT; for (i = 0; i < OC_MAX_CHAT; i++) { snprintf(m_room.chat[i].name, 16, "MEMBER%d", i); snprintf(m_room.chat[i].text, 84, "a line of chat that is rather long so that it has to go over two lines, maybe"); }
    memset(&m_friends, 0, sizeof m_friends); m_friends.state = OC_READY;
    m_friends.count = (int) (sizeof m_friends.friends / sizeof m_friends.friends[0]);
    for (i = 0; i < m_friends.count; i++) { snprintf(m_friends.friends[i].name, 16, "FRIEND%d", i); snprintf(m_friends.friends[i].code, 20, "FRI%d#123", i); m_friends.friends[i].presence = i % 4; }
    memset(&m_set, 0, sizeof m_set); m_set.state = OC_READY; m_set.phase = OC_SET_STRIKE; m_set.game = 2; m_set.wins[0] = m_set.wins[1] = 1; m_set.your_turn = true; snprintf(m_set.opponent, 16, "RIVAL"); m_set.pool_n = OC_MAX_POOL; for (i = 0; i < OC_MAX_POOL; i++) { m_set.pool[i] = 2 + i; m_set.banned[i] = i & 1; } m_set.deadline_sec = 20;
    memset(&m_queue, 0, sizeof m_queue); m_queue.state = OC_READY; m_queue.searching = 12; m_queue.waited_sec = 30;
    memset(&m_board, 0, sizeof m_board); m_board.state = OC_READY; m_board.count = OC_MAX_BOARD; m_board.season = 3; m_board.my_rank = 7;
    for (i = 0; i < OC_MAX_BOARD; i++) { OcBoardRow* r = &m_board.rows[i]; r->rank = i + 1; snprintf(r->name, 16, "PLAYER%d", i); r->tier = OC_GOLD; r->rating = 1500; r->wins = r->losses = 10; r->ch = i % 26; r->me = i == 6; r->friend = i == 3; }
    memset(&m_spec, 0, sizeof m_spec); m_spec.state = OC_READY; m_spec.live = true; snprintf(m_spec.name[0], 16, "KIRA"); snprintf(m_spec.name[1], 16, "RIVAL"); m_spec.stocks[0] = m_spec.stocks[1] = 4; m_spec.spectators = 3; m_spec.delay_sec = 2;
    memset(&m_after, 0, sizeof m_after); m_after.can_add_friend = true; snprintf(m_after.opponent, 16, "RIVAL");
    for (s = 0; s < S_COUNT; s++) {
        int was[A_COUNT];
        for (a = 0; a < A_COUNT; a++) { was[a] = peak[a]; peak[a] = 0; }
        for (i = 0; i < 60; i++) {
            static const u32 keys[6] = { 0, MenuInput_Down, MenuInput_Down, MenuInput_LTrigger, MenuInput_RTrigger, MenuInput_Right };
            nav_n = 2; nav[0] = S_HUB; nav[1] = (Scr) s; dlg.on = false; wait_for = W_NONE; kb_why = K_NONE;
            snprintf(toast.text, sizeof toast.text, "Bob invited you to a room"); snprintf(toast.room, sizeof toast.room, "INV777"); toast.t = 100; toast.missed = false;
            kbf(keys[i % 6]);
        }
        printf("     %-9s texts: left %d/%d, centre %d/%d, right %d/%d\n", nm[s], peak[A_LEFT], POOL_L, peak[A_CENTER], POOL_C, peak[A_RIGHT], POOL_R);
        if (peak[A_LEFT] > POOL_L || peak[A_CENTER] > POOL_C || peak[A_RIGHT] > POOL_R) { over++; printf("     ^^^ too many\n"); }
        for (a = 0; a < A_COUNT; a++) { if (high[a] > pool_n[a]) left++; if (was[a] > peak[a]) peak[a] = was[a]; }
    }
    CHECK(over == 0, "%d full screens ask for more texts than there are slots", over);
    CHECK(left == 0 && peak[A_LEFT] <= POOL_L && peak[A_CENTER] <= POOL_C && peak[A_RIGHT] <= POOL_R, "the whole run: at most %d / %d / %d texts a frame", peak[A_LEFT], peak[A_CENTER], peak[A_RIGHT]);
    for (i = 0; i < 300; i++) { uiBegin(); for (a = 0; a < 200; a++) ui_text(a % A_COUNT, 10, 10, 0.5f, C_WHITE, "%d", a); uiEnd(); uiBegin(); uiEnd(); }
    CHECK(high[A_LEFT] <= POOL_L && high[A_CENTER] <= POOL_C && high[A_RIGHT] <= POOL_R, "a screen with too many texts loses the last ones and touches nothing else");
}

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

    /* 3. keyboardAnswer(): 80-char chat message is NOT truncated to 39 chars */
    printf("=== UI Test 3: keyboardAnswer() 80-char chat buffer ===\n");
    const char* msg80 = "12345678901234567890123456789012345678901234567890123456789012345678901234567890";
    CHECK(strlen(msg80) == 80, "test message is 80 chars");
    m_last_chat[0] = 0;
    startKeyboard(K_CHAT, "CHAT", msg80, 80);
    keyboardAnswer(1);
    CHECK(strlen(m_last_chat) == 80 && strcmp(m_last_chat, msg80) == 0,
          "80-char chat passed intact through keyboardAnswer() (len=%zu)", strlen(m_last_chat));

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

    keyboardTests();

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

    friendsTests();

    slotTests();

    printf("mnonline_gold_fix_test: %d failure(s)\n", g_fails);
    return g_fails ? 1 : 0;
}
