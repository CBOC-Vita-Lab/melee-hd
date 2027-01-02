/* hdsvc: see hdsvc.h. The online screens' interface (contract/online_client.h) on the melee-online HTTPS API v1 (reports/online-api.md). */
#define friend friend_ /* OcBoardRow.friend is a C identifier; this file is C++ */
#if defined(__has_include)
#if __has_include("melee/mn/online_client.h")
#include "melee/mn/online_client.h"
#else
#include "contract/online_client.h"
#endif
#else
#include "contract/online_client.h"
#endif
#undef friend
#include "hdsvc.h"
#include "hdnet.h"
#include "hdnet_internal.h"
#include "hdnet_ids.h"
#include "vlink/online/np_http.h"
#include "vlink/online/np_json.h"
#include "vlink/online/np_app_version.h"
#include "vlink/online/np_online_api.h"
#include "vlink/online/np_net.h"
#include "vlink/hdsvc_pow.h"
#include "vlink/mp_name_filter.h"
#include "text_clean.h"
#if defined(__has_include)
#if __has_include("../src/vita_paths.h")
#include "../src/vita_paths.h"
#elif __has_include("vita_paths.h")
#include "vita_paths.h"
#endif
#if __has_include("../src/vita_safe_replace.h")
#include "../src/vita_safe_replace.h"
#elif __has_include("vita_safe_replace.h")
#include "vita_safe_replace.h"
#endif
#else
#include "../src/vita_paths.h"
#include "../src/vita_safe_replace.h"
#endif
#ifndef MELEE_HD_ROOT
#define MELEE_HD_ROOT "ux0:data/melee-hd"
#endif
#if defined(__vita__)
#include <psp2/io/dirent.h>
#include <psp2/io/fcntl.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>
#else
#include <dirent.h>
#include <errno.h>
#include <time.h>
#endif
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
extern "C" {
#include "../src/vita_read3.h"   /* C headers without their own guards for C++ */
}

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <atomic>
#include <deque>
#include <string>
#include <vector>

/* The build fingerprint the service pairs on (8-64 hex characters; rooms and the matchmaker only mix equal ones): "MLHD" + the lockstep / rules revision. Raise
 * the last digits whenever a change would make two builds simulate differently. */
#include "hdnet_rules.h"
extern "C" void hdnet_rules_local(HdnetRules* out);
extern "C" int melee_options_net_delay(void) __attribute__((weak));
extern "C" void melee_options_sync_net_delay(int delay) __attribute__((weak));
extern "C" void pc_net_set_manual_delay(int frames) __attribute__((weak));
#ifndef HDSVC_BUILD
#define HDSVC_BUILD "4d4c48440005" /* 0005: match flags in the rules fingerprint and 13k lines of changes since 0004: never pair with 0004 builds */
#endif
#ifndef HDSVC_URL
#define HDSVC_URL "https://melee.psvita.dev"
#endif

using namespace NpNet;

namespace {

uint64_t nowms() { return SteadyNowMs(0); }

/* a sequence number of a hidden room line ("~~START~~ 12", "~~AFTER 2 <id>"): decimal, 0..0x3fffffff, anything else is 0 (atoi overflowed / wrapped) */
int bounded_seq(const char* p) {
    while (*p == ' ') p++;
    char* end = nullptr;
    long v = strtol(p, &end, 10);
    if (end == p || v < 0 || v > 0x3fffffffL) return 0;
    return (int) v;
}

/* ------------------------------------------------------------------------------------------------------------------------- state */
struct Cfg {
    /* the app version comes from ONE build define, -DNP_ONLINE_APP_VERSION="x.y.z" (np_app_version.h); without it the source tree's version */
#ifdef MELEE_VITA_RELEASE
    std::string base = HDSVC_URL, app = NpNet::BuiltAppVersion(), build = HDSVC_BUILD, dir;
#else
    std::string base = HDSVC_URL, app = NpNet::DefaultAppVersion(), build = HDSVC_BUILD, dir;
#endif
} C;
std::string g_token;

enum Kind {
    K_NONE = 0, K_STATUS, K_INFO, K_CHAL, K_REGISTER, K_ME, K_PROFILE, K_MATCHES, K_ROOMS, K_ROOMOP, K_ROOM_WATCH, K_QUEUE_POST, K_QUEUE_WATCH, K_QUEUE_DEL,
    K_QUEUE_LEAVE_RECOVERY, K_SETOP, K_FRIENDS_WATCH, K_FRIENDS, K_RECENT, K_FOP, K_BOARD, K_OP, K_RESULT, K_MATCHVIEW, K_REPORT, K_CT_INFO, K_PUT_ME, K_ROOM_PEEK
};

struct Done {
    int status = 0;            /* HTTP status, 0 = transport failure */
    std::string body, code, message, text, room, reason;
    double retryAfter = 0;
    bool ok() const { return status >= 200 && status < 300; }
    /* the account itself is gone (deleted / removed): ONLY a 401 with error.reason "unknown_token". Any other 401 (malformed_token, no_token, admin,
     * or a proxy's) keeps the token: the next call may well work again. */
    bool account_gone() const { return status == 401 && reason == "unknown_token"; }
};

struct Req {
    int h = 0;
    int kind = K_NONE;
    int tag = 0;               /* op id etc. */
    uint64_t t0 = 0;
    std::string method, path, body;
    uint32_t holdMs = 0;
};
const int kReqs = 10;
Req g_req[kReqs];

/* ---- cached views ---------------------------------------------------------------------------------------------------------- */
OcStatus g_status;
OcAccount g_acct;
OcProfile g_prof;
OcMatches g_matches;
OcRooms g_rooms;
OcRoomView g_room;
OcQueue g_queue;
OcSet g_set;
OcRematch g_after;
OcFriends g_friends;
OcBoard g_board;
OcConnTest g_ct;
OcState g_op = OC_IDLE;
char g_err[96];
std::deque<std::string> g_notices;
std::string g_toast, g_toastRoom;
bool g_inited = false;

/* ---- server clock + info ---------------------------------------------------------------------------------------------------- */
int64_t g_clockOffset = 0;        /* serverMs - local ms */
bool g_haveClock = false;
int64_t g_renameAllowedEpochMs = 0;
bool g_haveInfo = false;
struct TierName { std::string name; int min; };
std::vector<TierName> g_tiers;
std::vector<int> g_starter, g_counter;
int g_linkPingSec = 5;
int g_seasonIndex = 0, g_boardSeason = 0;
HdsvcRoomMeta g_roomMeta[OC_MAX_ROOMS];
HdsvcRecentMeta g_recentMeta[10];
char g_boardCodes[OC_MAX_BOARD][20];
int g_friendsFails = 0;
int g_friendAdded = -1;            /* the answer to the last add: 1 friends now, 0 a request went out, -1 none */
char g_friendAddedName[16];
void forget_friends();
uint64_t g_busyUntil = 0;         /* C63: shared backoff window on 429 / 503 / status 0 */
uint32_t g_jitterSeed = 0x9E3779B9u;
bool g_updateRequired = false;    /* C62: latched on HTTP 426 / update_required */

uint32_t clamp_delay_ms(double ms, uint32_t def_ms, uint32_t min_ms = 500u, uint32_t max_ms = 60000u) {
    /* SEC-NET #16: !(ms > 0.0) rejects NaN, <= 0, and negative values safely before casting to uint32_t. */
    if (!(ms > 0.0)) return def_ms;
    if (ms < double(min_ms)) return min_ms;
    if (ms > double(max_ms)) return max_ms;
    return uint32_t(ms);
}

uint32_t jitter_pct20(uint32_t ms) {
    g_jitterSeed ^= uint32_t(nowms());
    g_jitterSeed ^= g_jitterSeed << 13;
    g_jitterSeed ^= g_jitterSeed >> 17;
    g_jitterSeed ^= g_jitterSeed << 5;
    uint32_t pct = 80u + (g_jitterSeed % 41u);
    return uint32_t((uint64_t(ms) * pct) / 100u);
}

void note_busy(const Done& d) {
    if (d.status != 0 && d.status != 429 && d.status != 503) return;
    if (d.status == 429 && d.code == "cooldown") return;
    uint32_t base_ms = 5000u;
    if (d.retryAfter > 0.0) base_ms = clamp_delay_ms(d.retryAfter * 1000.0, 5000u, 5000u, 60000u);
    uint64_t until = nowms() + jitter_pct20(base_ms);
    if (until > g_busyUntil) g_busyUntil = until;
}

std::string trim(const std::string& s, size_t n) { return s.size() > n ? s.substr(0, n) : s; }
void copy(char* dst, size_t cap, const std::string& s) { mlh_text_clean(dst, cap, s.data(), s.size()); }   /* the service's and other players' text is shown by the game */

void set_err(const std::string& s) { copy(g_err, sizeof g_err, s); }

/* ------------------------------------------------------------------------------------------------------------------- account file */
void ensure_parent_dirs(const char* dir) {
    if (!dir || !*dir) return;
    std::string p(dir);
    while (p.size() > 1 && p.back() == '/') p.pop_back();
    if (p.empty() || p == ".") return;
    size_t pos = 0;
#if defined(__vita__)
    /* Skip Vita device prefix like "ux0:" or "ux0:/" so sceIoMkdir is never called on the device root. */
    size_t colon = p.find(':');
    if (colon != std::string::npos) {
        pos = colon + 1;
        while (pos < p.size() && p[pos] == '/') ++pos;
    }
#endif
    if (pos == 0 && p[0] == '/') pos = 1;
    for (size_t i = pos; i <= p.size(); ++i) {
        if (i == p.size() || p[i] == '/') {
            if (i > pos) {
                std::string sub = p.substr(0, i);
#if defined(__vita__)
                (void) sceIoMkdir(sub.c_str(), 0777);
#else
                (void) mkdir(sub.c_str(), 0755);
#endif
            }
            pos = i + 1;
        }
    }
}

std::string acct_dir() {
    std::string d = C.dir;
    if (d.empty()) {
        if (const char* e = getenv("MELEE_ONLINE_DIR")) d = e;
#if defined(__vita__)
        else d = MELEE_HD_ROOT "/online";
#else
        else d = ".";
#endif
    }
    while (d.size() > 1 && d.back() == '/') d.pop_back();
    return d;
}

std::string acct_path() {
    std::string d = acct_dir();
    if (!d.empty() && d.back() != '/' && d.back() != ':') d += '/';
    return d + "online.dat";
}

std::string serialize_acct() {
    std::string out = "{\"token\":";
    JsonEscapeAppend(&out, g_token.c_str());
    out += ",\"name\":"; JsonEscapeAppend(&out, g_acct.name);
    out += ",\"code\":"; JsonEscapeAppend(&out, g_acct.code);
    out += ",\"base\":"; JsonEscapeAppend(&out, C.base.c_str());
    char tail[200];
    snprintf(tail, sizeof tail, ",\"region\":%d,\"relay\":%s,\"delay\":%d,\"hud\":%s,\"rep\":%s}",
             g_acct.region, g_acct.relay_only ? "true" : "false", g_acct.input_delay,
             g_acct.ping_hud ? "true" : "false", g_acct.replays ? "true" : "false");
    out += tail;
    return out;
}

/* The card has not given the account file yet: whether there is an account is not known.  Until it is, nothing is saved (an empty account would take the
 * place of the real one, and its token exists nowhere else) and no new account is made; watch_acct() reads it again every second. */
bool g_acctUnread = false;
bool g_acctLoaded = false;
bool g_acctExistedOnDisk = false;
bool g_acctBaseMismatch = false;
uint64_t g_acctNext = 0;
const char kAcctUnread[] = "The memory card isn't answering. Try again in a moment.";

void resolve_base_env() {
    if (const char* e = HDNET_DEVENV("HDSVC_URL")) {
        if (*e) {
            C.base = e;
            while (!C.base.empty() && C.base.back() == '/') C.base.pop_back();
        }
    }
}

bool save_acct() {
    if (g_acctUnread || !g_acctLoaded || g_acctBaseMismatch) return false;
    std::string out = serialize_acct();
    std::string dir = acct_dir();
    ensure_parent_dirs(dir.c_str());
    std::string path = acct_path();
    return melee_safe_write_file(path.c_str(), out.data(), out.size()) != 0;
}

/* MELEE_READ_OK: loaded; ABSENT: no such file, or it holds no account (damaged); CANNOT: the card does not give it. */
int try_load_acct_file(const std::string& p) {
    std::string s(8192, '\0'); long long size = 0;
    int got = melee_read3(p.c_str(), &s[0], s.size(), &size);
    if (got != MELEE_READ_OK) return got;
    if (size < (long long) s.size()) s.resize(size_t(size));
    if (s.empty()) return MELEE_READ_ABSENT;
    Json d;
    if (!d.Parse(s.data(), s.size())) return MELEE_READ_ABSENT;
    int r = d.Root();
    if (d.TypeOf(r) != Json::OBJ) return MELEE_READ_ABSENT;
    /* an account belongs to ONE server address: a token is never sent to another one */
    const std::string fileBase = d.GetStr(r, "base");
    if (!fileBase.empty() && fileBase != C.base) {
        g_acctBaseMismatch = true;
        return MELEE_READ_OK;
    }
    g_token = d.GetStr(r, "token");
    copy(g_acct.name, sizeof g_acct.name, d.GetStr(r, "name"));
    copy(g_acct.code, sizeof g_acct.code, d.GetStr(r, "code"));
    auto get_flag = [&](const char* key) {
        int node = d.Get(r, key);
        return d.TypeOf(node) == Json::BOOL ? d.Bool(node, false) : d.Num(node, 0) != 0;
    };
    g_acct.region = int(d.GetNum(r, "region", 2));
    g_acct.relay_only = get_flag("relay");
    int delay = int(d.GetNum(r, "delay", 0));
    if (delay < 0) delay = 0;
    if (delay > 6) delay = 6;
    g_acct.input_delay = delay;
    g_acct.ping_hud = get_flag("hud");
    g_acct.replays = get_flag("rep");
    g_acct.registered = g_token.size() == 43;
    g_acctExistedOnDisk = true;
    g_acctBaseMismatch = false;
    return MELEE_READ_OK;
}

void load_acct() {
    resolve_base_env();
    std::string path = acct_path();
    g_acctUnread = true;
    g_acctNext = nowms() + 1000;
    g_acctExistedOnDisk = false;
    g_acctBaseMismatch = false;
    ensure_parent_dirs(acct_dir().c_str());   /* a folder that is not there yet is a first start, not a silent card */
    int got = try_load_acct_file(path);
    if (got == MELEE_READ_ABSENT) {
        /* Really missing (a save cut short) or damaged: the complete .tmp or the .bak, as before.  Each may be refused by the card as well. */
        if (melee_read3_listed(path.c_str()) == MELEE_READ_ABSENT) (void) melee_safe_recover_file(path.c_str());
        static const char* const kCopies[] = { "", ".bak", ".tmp" };
        for (const char* ext : kCopies) {
            got = try_load_acct_file(path + ext);
            if (got == MELEE_READ_CANNOT) break;
            if (got == MELEE_READ_OK) {
                g_acctUnread = false;
                g_acctLoaded = true;
                if (*ext && !g_acctBaseMismatch) (void) save_acct();
                return;
            }
        }
    }
    if (got == MELEE_READ_CANNOT) {
        g_acctLoaded = true;
        hdnet_log("[hdsvc] the card does not give %s: no account is made or saved until it does", path.c_str());
        return;
    }
    g_acctUnread = false;
    g_acctLoaded = true;
    if (got == MELEE_READ_OK) return;
#if defined(__vita__)
    static const char kLegacy[] = "ux0:data/MeleeHD/online/online.dat";
    if (path == MELEE_HD_ROOT "/online/online.dat") {
        (void) melee_safe_recover_file(kLegacy);
        if (try_load_acct_file(kLegacy) == MELEE_READ_OK || try_load_acct_file(std::string(kLegacy) + ".bak") == MELEE_READ_OK) {
            if (!g_acctBaseMismatch) (void) save_acct();
            return;
        }
    }
#endif
    g_acctExistedOnDisk = false;
    if (melee_options_net_delay != nullptr) {
        int d = melee_options_net_delay();
        if (d < 0) d = 0;
        if (d > 6) d = 6;
        g_acct.input_delay = d;
    }
}

void load_acct_offline() {
    if (!g_acctLoaded) load_acct();
}

void backup_acct_lost() {
    std::string path = acct_path();
    std::string s;
    FILE* f = fopen(path.c_str(), "rb");
    if (f) {
        char buf[512]; size_t n;
        while ((n = fread(buf, 1, sizeof buf, f)) > 0 && s.size() < 8192) s.append(buf, n);
        fclose(f);
    }
    if (s.empty() && !g_token.empty()) s = serialize_acct();
    if (!s.empty()) {
        std::string dir = acct_dir();
        ensure_parent_dirs(dir.c_str());
        std::string lost = path + ".lost";
        (void) melee_safe_write_file(lost.c_str(), s.data(), s.size());
    }
}

void drop_account(bool backup_lost = false) {
    /* C61: back up online.dat to online.dat.lost before clearing on 401; skip if already empty so concurrent 401s never clobber .lost. */
    if (backup_lost && !g_token.empty()) backup_acct_lost();
    g_token.clear();
    g_acct.registered = false;
    g_acct.name[0] = 0;
    g_acct.code[0] = 0;
    g_renameAllowedEpochMs = 0;
    g_acct.rename_allowed_ms = 0;
    forget_friends();
    (void) save_acct();
}

/* ---------------------------------------------------------------------------------------------------------------- request layer */
std::vector<std::string> headers(bool auth) {
    std::vector<std::string> h;
    if (auth && !g_token.empty()) h.push_back("Authorization: Bearer " + g_token);
    h.push_back("X-Msc-Game: melee");
    h.push_back("X-Msc-App: " + C.app);
    h.push_back("X-Msc-Proto: 1");
    if (!C.build.empty()) h.push_back("X-Msc-Build: " + C.build);
    return h;
}

Req* find_slot() {
    for (Req& r : g_req) if (!r.h) return &r;
    return 0;
}

bool pending_kind(int kind) { for (Req& r : g_req) if (r.h && r.kind == kind) return true; return false; }

/* Starts a request; false when the table is full or the transport refused it (set_err explains). */
bool send(int kind, const char* method, const std::string& path, const std::string& body, uint32_t holdMs = 0, int tag = 0) {
    Req* r = find_slot();
    if (!r) { set_err("The game is busy talking to the service. Try again."); return false; }
    std::string err;
    std::vector<std::string> h = headers(kind != K_STATUS && kind != K_INFO && kind != K_CHAL && kind != K_REGISTER);
    if (!body.empty()) h.push_back("Content-Type: application/json");
    r->method = method; r->path = path; r->body = body; r->holdMs = holdMs; r->kind = kind; r->tag = tag; r->t0 = nowms();
    r->h = holdMs ? HttpStart(method, C.base + path, body, h, holdMs + 20000, HeldIoMs(holdMs), &err) : HttpStart(method, C.base + path, body, h, 25000, &err);
    if (!r->h) { set_err(err.empty() ? "The online service could not be reached." : trim(err, 90)); r->kind = K_NONE; return false; }
    return true;
}

std::string sentence(const Done& d) {
    if (d.status == 0) return d.text.empty() ? "The online service could not be reached. Check your connection." : trim(d.text, 90);
    if (d.account_gone()) return "Your online account is gone. Register again.";
    if (d.status == 401) return "The online service did not accept this console's sign-in. Try again later.";
    std::string m = d.message;
    if (d.status == 426 || d.code == "update_required") return m.empty() ? "Please update the game to keep playing online." : trim(m, 90);
    if (d.status == 429 && (d.reason == "code_guesses" || d.code == "rate_limited") && d.retryAfter > 0.0) {   /* the wrong-code limit lasts minutes, or until midnight UTC */
        const int min = int((clamp_delay_ms(d.retryAfter * 1000.0, 60000u, 1000u, 86400000u) + 59999u) / 60000u);
        const int n = min <= 90 ? min : (min + 59) / 60;
        return std::string(d.reason == "code_guesses" ? "Too many wrong codes." : "Too many tries.") + " Try again in " + std::to_string(n) + (min <= 90 ? " minute" : " hour") + (n == 1 ? "." : "s.");
    }
    if (d.status == 429 && d.code == "cooldown") return m.empty() ? "You are in a ranked cooldown. Try again later." : trim(m, 90);
    if (d.status == 429 || d.status == 503) return m.empty() ? "Online play is busy. Please try again later." : trim(m, 90);
    if (!m.empty()) return trim(m, 90);
    if (d.status == 404) return "That was not found.";
    return "The online service answered with an error (" + std::to_string(d.status) + ").";
}

Done make_done(const HttpResponse& r) {
    Done d;
    if (r.error) { d.status = 0; d.text = r.text; return d; }
    d.status = r.status;
    d.body = r.body;
    if (!d.ok()) {
        Json j;
        if (j.Parse(r.body.data(), r.body.size())) {
            int root = j.Root();
            int err = j.Get(root, "error");
            if (j.TypeOf(err) == Json::OBJ) {
                d.code = j.GetStr(err, "code");
                d.message = j.GetStr(err, "message");
                d.reason = j.GetStr(err, "reason");
                d.room = j.GetStr(err, "room");
                if (d.room.empty()) d.room = j.GetStr(root, "room");
                d.retryAfter = j.GetNum(err, "retryAfterSec", j.GetNum(root, "retryAfterSec", 0));
            } else {
                d.code = j.GetStr(root, "error");
                d.message = j.GetStr(root, "message");
                d.room = j.GetStr(root, "room");
                d.retryAfter = j.GetNum(root, "retryAfterSec", 0);
            }
        }
    }
    return d;
}

int64_t server_now() { return int64_t(nowms()) + g_clockOffset; }
void refresh_rename_cooldown() {
    if (g_renameAllowedEpochMs <= 0) { g_acct.rename_allowed_ms = 0; return; }
    int64_t now_epoch = g_haveClock ? server_now() : (int64_t(time(0)) * 1000LL);
    int64_t rem = g_renameAllowedEpochMs - now_epoch;
    g_acct.rename_allowed_ms = rem > 0 ? rem : 0;
}
void note_server_clock(const Json& j, int root) {
    double ms = j.GetNum(root, "serverMs", 0);
    if (ms > 1e12) {
        g_clockOffset = int64_t(ms) - int64_t(nowms());
        g_haveClock = true;
        refresh_rename_cooldown();
    }
}

/* JSON body writer helpers */
void kv_str(std::string* o, const char* k, const std::string& v, bool* first) {
    if (!*first) *o += ',';
    *first = false;
    *o += '"'; *o += k; *o += "\":";
    JsonEscapeAppend(o, v.c_str());
}
void kv_int(std::string* o, const char* k, long v, bool* first) {
    if (!*first) *o += ',';
    *first = false;
    char b[48];
    snprintf(b, sizeof b, "\"%s\":%ld", k, v);
    *o += b;
}
void kv_bool(std::string* o, const char* k, bool v, bool* first) {
    if (!*first) *o += ',';
    *first = false;
    *o += '"'; *o += k; *o += "\":"; *o += v ? "true" : "false";
}
bool is_safe_token(const std::string& s) {
    if (s.empty() || s.size() > 64) return false;
    for (char c : s) {
        if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-'))
            return false;
    }
    return true;
}
std::string code_path(const char* code) {   /* "KIRA#482" -> "KIRA-482" in a URL; strict [A-Z0-9_-] allowlist (SEC-NET #9) */
    std::string s;
    for (const char* p = code; p && *p && s.size() < 64; ++p) {
        unsigned char u = (unsigned char)*p;
        if (u == '#' || u == ' ') s += '-';
        else if ((u >= '0' && u <= '9') || (u >= 'A' && u <= 'Z') || u == '_' || u == '-') s += char(u);
        else if (u >= 'a' && u <= 'z') s += char(u - 32);
    }
    return s;
}

int tier_index(const std::string& name) {
    static const char* const n[] = {"bronze", "silver", "gold", "platinum", "diamond", "master", "grandmaster"};
    std::string l;
    for (char c : name) l += char(tolower((unsigned char)c));
    for (int i = 0; i < 7; i++) if (l == n[i]) return i;
    return OC_TIER_UNRANKED;
}

int region_bits(int r) {
    return (r == 1 || r == 2 || r == 4 || r == 8 || r == 16 || r == 32) ? r : 2;
}

/* ---------------------------------------------------------------------------------------------------------------------- handlers */
void on_room_view(const Json& j, int v, bool fromQueue);
void start_watchers();
void refresh_friends(bool held, bool bg = false);

void fill_ranked(const Json& j, int rk, OcProfile* p) {
    p->placed = j.GetBool(rk, "placed", false);
    p->placements_left = int(j.GetNum(rk, "placementsLeft", 0));
    int rating = j.Has(j.Get(rk, "rating")) ? int(j.GetNum(rk, "rating", 0)) : 0;
    p->rating = rating;
    const std::string& tier = j.GetStr(rk, "tier");
    p->tier = p->placed && !tier.empty() ? tier_index(tier) : OC_TIER_UNRANKED;
    p->division = int(j.GetNum(rk, "division", 0));
    p->next_tier_rating = 0;
    const std::string& nt = j.GetStr(rk, "nextTier");
    for (const TierName& t : g_tiers) if (!nt.empty() && t.name == nt) p->next_tier_rating = t.min;
    if (j.Has(j.Get(rk, "nextTier")) && j.TypeOf(j.Get(rk, "nextTier")) == Json::OBJ) p->next_tier_rating = int(j.GetNum(j.Get(rk, "nextTier"), "min", 0));
    p->peak = int(j.GetNum(rk, "peak", 0));
    p->sets = int(j.GetNum(rk, "sets", 0));
    p->wins = int(j.GetNum(rk, "wins", 0));
    p->losses = int(j.GetNum(rk, "losses", 0));
    p->season_wins = int(j.GetNum(rk, "seasonWins", 0));
    p->season_losses = int(j.GetNum(rk, "seasonLosses", 0));
    p->streak = int(j.GetNum(rk, "streak", 0));
    p->best_streak = int(j.GetNum(rk, "bestStreak", 0));
    p->cooldown_sec = int(j.GetNum(rk, "cooldownSec", 0));
}

void apply_me(const Json& j, int r) {
    note_server_clock(j, r);
    copy(g_acct.name, sizeof g_acct.name, j.GetStr(r, "name"));
    copy(g_acct.code, sizeof g_acct.code, j.GetStr(r, "code"));
    g_acct.region = region_bits(int(j.GetNum(r, "region", 2)));
    g_acct.relay_only = j.GetBool(r, "relayOnly", false);
    double nc = j.GetNum(r, "nameChangeAllowedMs", 0);
    if (nc > 1e12) {
        g_renameAllowedEpochMs = int64_t(nc);
        refresh_rename_cooldown();
    } else if (nc > 0) {
        g_renameAllowedEpochMs = 0;
        g_acct.rename_allowed_ms = int64_t(nc);
    } else {
        g_renameAllowedEpochMs = 0;
        g_acct.rename_allowed_ms = 0;
    }
    g_acct.registered = !g_token.empty();
}

void fill_profile(const Json& j, int r, OcProfile* p, bool own) {
    memset(p, 0, sizeof *p);
    p->tier = OC_TIER_UNRANKED;
    copy(p->code, sizeof p->code, j.GetStr(r, "code"));
    copy(p->name, sizeof p->name, j.GetStr(r, "name"));
    p->region = region_bits(int(j.GetNum(r, "region", 2)));
    fill_ranked(j, j.Get(r, "ranked"), p);
    p->created_ms = int64_t(j.GetNum(r, "createdMs", 0));
    for (int i = 0; i < 3; i++) p->mains[i].ch = -1;
    const int mains = j.Get(r, "mains");
    for (int i = 0; i < j.Size(mains) && i < 3; i++) {
        int m = j.At(mains, i);
        p->mains[i].ch = int(j.GetNum(m, "char", -1));
        p->mains[i].games = int(j.GetNum(m, "games", 0));
        p->mains[i].usage_pct = int(j.GetNum(m, "usagePct", 0));
        p->mains[i].win_pct = int(j.GetNum(m, "winPct", 0));
    }
    const int h2h = j.Get(r, "headToHead");
    p->h2h_wins = int(j.GetNum(h2h, "wins", 0));
    p->h2h_losses = int(j.GetNum(h2h, "losses", 0));
    (void)own;
}

int mode_index(const std::string& m) {
    if (m == "teams") return OC_MODE_TEAMS;
    if (m == "ffa") return OC_MODE_FFA;
    if (m == "training") return OC_MODE_TRAINING;
    if (m == "tournament") return OC_MODE_TOURNEY;
    return OC_MODE_1V1;
}
const char* mode_name(int m) {
    static const char* const n[] = {"1v1", "teams", "ffa", "training", "tournament"};
    return m >= 0 && m < 5 ? n[m] : "1v1";
}
int badges_of(const Json& j, int arr) {
    int b = 0;
    for (int i = 0; i < j.Size(arr); i++) {
        const std::string& s = j.Str(j.At(arr, i));
        if (s == "ucf") b |= OC_BADGE_UCF; else if (s == "frozen") b |= OC_BADGE_FROZEN; else if (s == "stocks") b |= OC_BADGE_STOCKS;
        else if (s == "timed") b |= OC_BADGE_TIMED; else if (s == "items") b |= OC_BADGE_ITEMS; else if (s == "teams") b |= OC_BADGE_TEAMS;
    }
    return b;
}

void apply_status(const Json& j, int r) {
    g_status.maintenance = j.GetBool(r, "maintenance", false);
    copy(g_status.message, sizeof g_status.message, j.GetStr(r, "message"));
    g_status.online = int(j.GetNum(r, "online", 0));
    const int se = j.Get(r, "searching");
    g_status.searching_ranked = int(j.GetNum(se, "ranked", 0));
    g_status.searching_unranked = int(j.GetNum(se, "unranked", 0));
    g_status.searching_ffa = int(j.GetNum(se, "ffa", 0));
    g_status.in_match = int(j.GetNum(r, "inMatch", 0));
    g_status.rooms_public = int(j.GetNum(j.Get(r, "rooms"), "public", 0));
    g_status.rooms_open = int(j.GetNum(j.Get(r, "rooms"), "open", 0));
    uint32_t kill = 0;
    const int k = j.Get(r, "kill");
    for (int i = 0; i < j.Size(k); i++) {
        const std::string& s = j.Str(j.At(k, i));
        if (s == "all") kill |= 0xFF;
        else if (s == "quick") kill |= OC_FEATURE_QUICK; else if (s == "ranked" || s == "ranking") kill |= OC_FEATURE_RANKED;
        else if (s == "rooms") kill |= OC_FEATURE_ROOMS; else if (s == "friends") kill |= OC_FEATURE_FRIENDS;
        else if (s == "chat") kill |= OC_FEATURE_CHAT; else if (s == "solo") kill |= OC_FEATURE_SOLO;
    }
    g_status.kill = kill;
    if (g_status.maintenance && !g_status.message[0]) snprintf(g_status.message, sizeof g_status.message, "Online play is switched off for now.");
    note_server_clock(j, r);
}

void apply_info(const Json& j, int r) {
    g_haveInfo = true;
    note_server_clock(j, r);
    g_tiers.clear();
    const int tiers = j.Get(j.Get(r, "ranked"), "tiers");
    for (int i = 0; i < j.Size(tiers); i++) g_tiers.push_back({j.GetStr(j.At(tiers, i), "name"), int(j.GetNum(j.At(tiers, i), "min", 0))});
    g_starter.clear(); g_counter.clear();
    const int st = j.Get(j.Get(r, "stages"), "starter"), cp = j.Get(j.Get(r, "stages"), "counterpick");
    for (int i = 0; i < j.Size(st); i++) g_starter.push_back(int(j.Num(j.At(st, i))));
    for (int i = 0; i < j.Size(cp); i++) g_counter.push_back(int(j.Num(j.At(cp, i))));
    g_linkPingSec = int(j.GetNum(j.Get(r, "link"), "pingAfterSec", 5));
    g_seasonIndex = int(j.GetNum(j.Get(j.Get(r, "ranked"), "season"), "index", 0));
}

} // namespace

/* ======================================================================================= rooms, queue, sets, friends, boards */
namespace {

enum Op { OP_NONE = 0, OP_RENAME, OP_RELAY, OP_DELETE, OP_ROOM_CREATE, OP_ROOM_JOIN, OP_ROOM_QUICK, OP_ROOM_LEAVE, OP_ROOM_LEAVE_RECOVERY, OP_ROOM_MISC, OP_CHAT, OP_AFTER, OP_FRIEND, OP_STRIKE,
          OP_QUEUE_RESUME };

struct OpReq { int tag = OP_NONE; std::string method, path, body; std::string arg; bool retried = false; };
std::deque<OpReq> g_ops;
bool g_opBusy = false;

std::string g_roomCode, g_matchId, g_setId, g_roomState;
OcSpectate g_spec;
OcRoomCreate g_pendingRoomSettings;
bool g_hasPendingRoomSettings = false;
uint32_t g_roomVersion = 0;
int g_mySlot = -1;
bool g_spectator = false;
int g_playersInRoom = 0;
int g_chatSeen = 0;
/* The room's hidden control lines (the service has no "start" signal and no results-screen answers): "~~START~~ <seq>" posted by the host (a new
 * seq per press, so the next game of the same room starts again) and "~~AFTER <choice> <match id>" (the answer only counts for the match it was
 * given after). A late joiner baselines on the first view it sees, so an old START of an earlier game never launches it. */
int g_startSeq = 0, g_startDone = 0;
bool g_baseline = true;
int g_afterTheirs = 0;
int g_pendingAfter = 0;
std::string g_pendingAfterMatch;
uint64_t g_pendingAfterNext = 0;
bool g_pendingAfterInflight = false;
bool g_addedOpp = false;
bool g_addOppPending = false;      /* the results screen's "add friend" is on its way: nobody waits for it there */
char g_lastOpp[16], g_lastOppCode[20];

/* watchers */
struct Watch { bool on = false; uint64_t next = 0; uint32_t wait = 0; uint32_t gap = 1500; double scale = 1; bool inflight = false; };
Watch w_room, w_queue, w_friends;
uint32_t g_friendsRevSeen = 0;
std::string g_friendsRev;
std::deque<std::string> g_seenInvites;   /* the invites already announced: several can wait at once */

const char* const kStartToken = "~~START~~";

void forget_friends() {
    memset(&g_friends, 0, sizeof g_friends);
    memset(g_recentMeta, 0, sizeof g_recentMeta);
    g_friendsRev.clear();
    g_seenInvites.clear();
    g_friendAdded = -1;
}

void ask_recent() {
    if (g_acct.registered && !pending_kind(K_RECENT)) send(K_RECENT, "GET", "/v1/friends/recent", "");
}

void clear_pending_after() {
    g_pendingAfter = 0;
    g_pendingAfterMatch.clear();
    g_pendingAfterNext = 0;
    g_pendingAfterInflight = false;
}

void try_send_pending_after(uint64_t t);

bool has_primary_hold() {
    return (w_room.on && !g_roomCode.empty()) ||
           (w_queue.on && g_queue.state == OC_READY && !g_queue.matched);
}

void cancel_held_friends() {
    for (Req& r : g_req) {
        if (r.h && r.kind == K_FRIENDS_WATCH && r.holdMs) {
            HttpCancel(r.h);
            r.h = 0;
            r.kind = K_NONE;
        }
    }
    if (w_friends.on && g_friends.state == OC_READY) {
        uint64_t min_next = nowms() + jitter_pct20(60000u);
        if (w_friends.next < min_next) w_friends.next = min_next;
    }
}

void clear_room(bool preserve_set = false) {
    /* a room poll still waiting would answer with the room after it was left and put the console back into it */
    for (Req& r : g_req) if (r.h && (r.kind == K_ROOM_WATCH || r.kind == K_ROOM_PEEK)) { HttpCancel(r.h); r.h = 0; r.kind = K_NONE; }
    memset(&g_room, 0, sizeof g_room);
    g_room.state = OC_IDLE;
    g_roomCode.clear(); g_matchId.clear(); g_roomState.clear();
    if (!preserve_set) g_setId.clear();
    g_roomVersion = 0; g_mySlot = -1; g_spectator = false; g_playersInRoom = 0; g_chatSeen = 0; g_startSeq = g_startDone = 0; g_baseline = true; g_afterTheirs = 0; g_addedOpp = false; g_lastOpp[0] = g_lastOppCode[0] = 0;
    clear_pending_after();
    g_hasPendingRoomSettings = false;
    if (!preserve_set) {
        memset(&g_set, 0, sizeof g_set);
        g_set.stage = -1;
    }
    memset(&g_spec, 0, sizeof g_spec);
    w_room.on = false;
    if (!has_primary_hold() && w_friends.on) {
        uint64_t soon = nowms() + 3000u;
        if (w_friends.next > soon) w_friends.next = soon;
    }
}

int vis_index(const std::string& s) { return s == "public" ? OC_PUBLIC : s == "friends" ? OC_FRIENDS : OC_PRIVATE_CODE; }
const char* vis_name(int v) { return v == OC_PUBLIC ? "public" : v == OC_FRIENDS ? "friends" : "code"; }
int rot_index(const std::string& s) { return s == "winner_stays" ? OC_ROT_WINNER_STAYS : s == "loser_rotates" ? OC_ROT_LOSER_ROTATES : s == "free_queue" ? OC_ROT_FREE_QUEUE : OC_ROT_NONE; }
const char* rot_name(int r) { static const char* const n[] = {"none", "winner_stays", "loser_rotates", "free_queue"}; return r >= 0 && r < 4 ? n[r] : "none"; }

/* the match loads this stage as it is: only the 29 of the stage select (St_Kind 2..0x20 without the two the game never finished), else -1 = not chosen */
int known_stage(int st) { return hdnet_ext_stage(st) >= 0 && st != 0x15 && st != 0x1A ? st : -1; }

void apply_set(const Json& j, int s, const Json& all, int root) {
    (void)all;
    char prev_opp[16];
    snprintf(prev_opp, sizeof prev_opp, "%s", g_set.opponent);
    memset(&g_set, 0, sizeof g_set);
    g_set.stage = -1;
    if (!j.Has(s)) { g_set.state = OC_IDLE; return; }
    g_set.state = OC_READY;
    const std::string& ph = j.GetStr(s, "phase");
    const std::string& st = j.GetStr(s, "status");
    g_set.phase = ph == "strike" ? OC_SET_STRIKE : ph == "pick" ? OC_SET_PICK : ph == "ready" ? OC_SET_READY : (ph == "done" || (st.size() && st != "active")) ? OC_SET_DONE : OC_SET_NONE;
    g_set.game = int(j.GetNum(s, "game", 1));
    const int w = j.Get(s, "wins");
    if (j.TypeOf(w) == Json::ARR) { g_set.wins[0] = int(j.Num(j.At(w, 0))); g_set.wins[1] = int(j.Num(j.At(w, 1))); }
    else { g_set.wins[0] = int(j.GetNum(w, "0", 0)); g_set.wins[1] = int(j.GetNum(w, "1", 0)); }
    int you = int(j.GetNum(s, "you", g_mySlot >= 0 ? g_mySlot : 0));
    if (you == 1) { int t = g_set.wins[0]; g_set.wins[0] = g_set.wins[1]; g_set.wins[1] = t; }   /* wins[] is by side: show mine first */
    const int turn = j.Get(s, "turn");
    int my_slot = g_mySlot >= 0 ? g_mySlot : you;
    g_set.your_turn = j.Has(turn) && int(j.Num(turn)) == my_slot;
    const int pool = j.Get(s, "pool"), bans = j.Get(s, "bans");
    for (int i = 0; i < j.Size(pool) && g_set.pool_n < OC_MAX_POOL; i++) {
        int id = int(j.Num(j.At(pool, i)));
        g_set.pool[g_set.pool_n] = id;
        for (int b = 0; b < j.Size(bans); b++) if (int(j.Num(j.At(bans, b))) == id) g_set.banned[g_set.pool_n] = true;
        g_set.pool_n++;
    }
    if (g_set.pool_n == 0 && !g_starter.empty()) for (int id : g_starter) if (g_set.pool_n < OC_MAX_POOL) g_set.pool[g_set.pool_n++] = id;
    const int stg = j.Get(s, "stage");
    g_set.stage = j.Has(stg) ? known_stage(int(j.Num(stg))) : -1;
    double dl = j.GetNum(s, "deadlineMs", 0);
    g_set.deadline_sec = dl > 0 ? int((int64_t(dl) - server_now()) / 1000) : 0;
    if (g_set.deadline_sec < 0) g_set.deadline_sec = 0;
    const int res = j.Get(s, "result");
    if (j.Has(res)) {
        g_set.rating_change = int(j.GetNum(res, "ratingChange", 0));
        const int wn = j.Get(res, "winner");
        g_set.you_won_set = j.Has(wn) ? (int(j.Num(wn)) == you) : (g_set.wins[0] > g_set.wins[1]);
    } else if (g_set.phase == OC_SET_DONE) {
        g_set.rating_change = int(j.GetNum(s, "ratingChange", 0));
        g_set.you_won_set = g_set.wins[0] > g_set.wins[1];
    }
    for (int i = 0; i < OC_MAX_MEMBERS && i < g_room.member_count; i++)
        if (!g_room.members[i].you && !g_room.members[i].spectator && g_room.members[i].name[0]) { copy(g_set.opponent, sizeof g_set.opponent, g_room.members[i].name); break; }
    if (!g_set.opponent[0]) {
        const int members = j.Get(root, "members");
        for (int i = 0; i < j.Size(members); i++) {
            int m = j.At(members, i);
            int slot = int(j.GetNum(m, "slot", -1));
            const std::string& role = j.GetStr(m, "role");
            if (slot != you && role != "spec" && role != "spectator" && !j.GetStr(m, "name").empty()) {
                copy(g_set.opponent, sizeof g_set.opponent, j.GetStr(m, "name"));
                break;
            }
        }
    }
    if (!g_set.opponent[0] && prev_opp[0]) copy(g_set.opponent, sizeof g_set.opponent, prev_opp);
    g_setId = j.GetStr(s, "id");
    if (g_setId.empty()) { char b[24]; snprintf(b, sizeof b, "%d", int(j.GetNum(s, "id", 0))); g_setId = b; }
    if (!is_safe_token(g_setId)) g_setId.clear();
}

void apply_set_summary(const Json& j, int sv, int root) {
    if (!j.Has(sv)) return;
    const std::string& st = j.GetStr(sv, "status");
    if (st != "verified" && st != "abandoned" && st != "no_contest") return;
    char prev_opp[16];
    snprintf(prev_opp, sizeof prev_opp, "%s", g_set.opponent);
    g_set.state = OC_READY;
    g_set.phase = OC_SET_DONE;
    g_set.game = int(j.GetNum(sv, "game", g_set.game ? g_set.game : 1));
    const int w = j.Get(sv, "wins");
    if (j.TypeOf(w) == Json::ARR) {
        int w0 = int(j.Num(j.At(w, 0))), w1 = int(j.Num(j.At(w, 1)));
        int you = int(j.GetNum(sv, "you", g_mySlot >= 0 ? g_mySlot : 0));
        g_set.wins[0] = you == 1 ? w1 : w0;
        g_set.wins[1] = you == 1 ? w0 : w1;
    }
    g_set.rating_change = int(j.GetNum(sv, "ratingChange", g_set.rating_change));
    g_set.you_won_set = g_set.wins[0] > g_set.wins[1];
    if (!g_set.opponent[0] && prev_opp[0]) copy(g_set.opponent, sizeof g_set.opponent, prev_opp);
    if (!g_set.opponent[0]) {
        int you = int(j.GetNum(sv, "you", int(j.GetNum(root, "slot", 0))));
        const int pl = j.Get(root, "players");
        for (int i = 0; i < j.Size(pl); i++) {
            int q = j.At(pl, i);
            if (int(j.GetNum(q, "slot", -1)) != you && !j.GetStr(q, "name").empty()) {
                copy(g_set.opponent, sizeof g_set.opponent, j.GetStr(q, "name"));
                break;
            }
        }
    }
}

void on_room_view(const Json& j, int v, bool fromQueue) {
    if (j.Has(j.Get(v, "changed")) && !j.GetBool(v, "changed", true)) return;
    if (!j.Has(j.Get(v, "state")) || !j.Has(j.Get(v, "code"))) return;
    const std::string state = j.GetStr(v, "state");
    g_roomState = state;
    if (state == "closed" || state == "expired") {
        const std::string why = j.GetStr(v, "closedReason");
        bool was = g_room.state == OC_READY;
        bool keep_set = false;
        const int sv = j.Get(v, "set");
        if (j.Has(sv)) {
            apply_set(j, sv, j, v);
            g_set.state = OC_READY;
            g_set.phase = OC_SET_DONE;
            keep_set = true;
        } else if (g_set.state == OC_READY && g_set.phase == OC_SET_DONE) {
            keep_set = true;
        }
        clear_room(keep_set);
        if (was && !keep_set) g_notices.push_back(why == "host_left" ? "The host left the room." : why == "kicked" ? "You were removed from the room." : why == "match_over" ? "The set is over." : "The room was closed.");
        return;
    }
    const std::string rawCode = j.GetStr(v, "code");
    if (code_path(rawCode.c_str()).empty()) return;
    OcRoomView& R = g_room;
    OcRoomView old = R;
    memset(&R, 0, sizeof R);
    R.state = OC_READY;
    g_roomCode = rawCode;
    copy(R.code, sizeof R.code, g_roomCode);
    copy(R.name, sizeof R.name, j.GetStr(v, "name"));
    R.mode = mode_index(j.GetStr(v, "mode"));
    R.visibility = vis_index(j.GetStr(v, "visibility"));
    R.rotation = rot_index(j.GetStr(v, "rotation"));
    R.max_players = int(j.GetNum(v, "maxPlayers", 2));
    R.max_spectators = int(j.GetNum(v, "maxSpectators", 0));
    copy(R.ruleset_token, sizeof R.ruleset_token, j.GetStr(v, "ruleset"));
    R.badges = badges_of(j, j.Get(v, "badges"));
    g_roomVersion = uint32_t(j.GetNum(v, "version", 0));
    const std::string role = j.GetStr(v, "role");
    R.you_host = role == "host";
    g_spectator = role == "spectator";
    g_mySlot = int(j.GetNum(v, "slot", j.GetNum(j.Get(v, "you"), "slot", -1)));
    g_matchId = j.Has(j.Get(v, "matchId")) ? (j.TypeOf(j.Get(v, "matchId")) == Json::STR ? j.GetStr(v, "matchId") : std::to_string((long long)j.GetNum(v, "matchId", 0))) : "";
    if (g_matchId == "0" || !is_safe_token(g_matchId)) g_matchId.clear();
    const int members = j.Get(v, "members");
    g_playersInRoom = 0;
    for (int i = 0; i < j.Size(members) && R.member_count < OC_MAX_MEMBERS; i++) {
        int m = j.At(members, i);
        OcMember& o = R.members[R.member_count++];
        o.slot = int(j.GetNum(m, "slot", i));
        copy(o.name, sizeof o.name, j.GetStr(m, "name"));
        copy(o.code, sizeof o.code, j.GetStr(m, "code"));
        o.host = j.GetBool(m, "host", false);
        o.you = o.slot == g_mySlot;
        o.muted = j.GetBool(m, "muted", false);
        o.ready = true;
        const std::string& link = j.GetStr(m, "link");
        o.link = link == "lost" ? 2 : link == "quiet" ? 1 : 0;
        o.ping_ms = -1;
        o.ch = -1;
        o.spectator = j.GetStr(m, "role") == "spec" || j.GetStr(m, "role") == "spectator" || o.slot >= 4;
        if (!o.spectator) g_playersInRoom++;
    }
    bool relay = false;
    const int peers = j.Get(v, "peers");
    for (int i = 0; i < j.Size(peers); i++) if (j.GetBool(j.Get(j.At(peers, i), "steer"), "relay", false)) relay = true;
    R.p2p = !relay;
    R.rtt_ms = NpNetRttMs();
    R.jitter_ms = NpNetJitterMs();
    /* lobby chat; control lines (start / rematch tokens) are consumed here and never shown (B25 / SEC-NET #10) */
    int hostSlot = int(j.GetNum(v, "hostSlot", -1));
    if (hostSlot < 0) {
        for (int i = 0; i < R.member_count; i++) if (R.members[i].host) { hostSlot = R.members[i].slot; break; }
    }
    auto member_by_slot = [&](int slot) -> const OcMember* {
        for (int k = 0; k < R.member_count; k++) if (R.members[k].slot == slot) return &R.members[k];
        return nullptr;
    };
    const int chat = j.Get(v, "chat");
    std::vector<OcChatLine> lines;
    int startSeq = 0;
    int theirs = 0;
    for (int i = 0; i < j.Size(chat); i++) {
        int c = j.At(chat, i);
        const std::string& text = j.GetStr(c, "text");
        const int slotNode = j.Get(c, "slot");
        const bool hasSlot = j.Has(slotNode);
        const int cslot = hasSlot ? int(j.Num(slotNode, -1)) : -1;
        const OcMember* sender = hasSlot ? member_by_slot(cslot) : nullptr;
        std::string nm = j.GetStr(c, "name");
        if (nm.empty()) nm = j.GetStr(c, "from");
        if (nm.empty() && sender) nm = sender->name;
        if (!sender && !nm.empty()) {
            for (int k = 0; k < R.member_count; k++) if (nm == R.members[k].name) { sender = &R.members[k]; break; }
        }
        if (text.compare(0, 9, kStartToken) == 0) {
            bool fromHost = hasSlot ? (hostSlot >= 0 && cslot == hostSlot) : (sender != nullptr && sender->host);
            if (fromHost) {
                startSeq = bounded_seq(text.c_str() + 9);
                if (startSeq == 0) startSeq = 1;
            }
            continue;
        }
        if (text.compare(0, 8, "~~AFTER ") == 0) {
            bool fromOtherPlayer = false;
            if (hasSlot) {
                bool isSpec = (cslot >= 4) || (sender != nullptr && sender->spectator);
                fromOtherPlayer = (cslot >= 0 && g_mySlot >= 0 && cslot != g_mySlot && !isSpec);
            } else if (!nm.empty()) {
                bool isSpec = (sender != nullptr && sender->spectator);
                fromOtherPlayer = (nm != g_acct.name && !isSpec);
            }
            if (fromOtherPlayer) {   /* "~~AFTER <choice> <match id>": only the answer for this match counts */
                size_t sp = text.find(' ', 8);
                if (sp != std::string::npos && text.compare(sp + 1, std::string::npos, g_matchId) == 0) theirs = bounded_seq(text.c_str() + 8);
            }
            continue;
        }
        if (nm.empty() && hasSlot && cslot >= 0) {
            char fb[16];
            snprintf(fb, sizeof fb, cslot < 4 ? "P%d" : "SPEC", cslot + 1);
            nm = fb;
        }
        OcChatLine l;
        memset(&l, 0, sizeof l);
        copy(l.name, sizeof l.name, nm);
        copy(l.text, sizeof l.text, text);
        l.system = nm.empty();
        lines.push_back(l);
    }
    for (size_t i = lines.size() > OC_MAX_CHAT ? lines.size() - OC_MAX_CHAT : 0; i < lines.size(); i++) R.chat[R.chat_count++] = lines[i];
    if (startSeq) g_startSeq = startSeq;
    if (g_baseline) { g_startDone = g_startSeq; g_baseline = false; }
    if (g_startSeq != g_startDone) { R.starting = true; R.countdown_sec = old.starting ? old.countdown_sec : 3; }
    if (theirs) g_afterTheirs = theirs;
    apply_set(j, j.Get(v, "set"), j, v);
    /* what a spectator sees: the two fighters, the score; the service gives spectators no live stocks, so those stay 0 */
    memset(&g_spec, 0, sizeof g_spec);
    g_spec.state = g_spectator ? OC_READY : OC_IDLE;
    g_spec.live = state == "started";
    g_spec.ch[0] = g_spec.ch[1] = -1;
    g_spec.stage = g_set.stage;
    g_spec.game = g_set.game;
    g_spec.wins[0] = g_set.wins[0]; g_spec.wins[1] = g_set.wins[1];
    {
        int np = 0;
        for (int i = 0; i < R.member_count; i++) {
            if (R.members[i].spectator) { g_spec.spectators++; continue; }
            if (np < 2) copy(g_spec.name[np], sizeof g_spec.name[np], R.members[i].name);
            np++;
        }
    }
    w_room.on = true;
    cancel_held_friends();
    if (fromQueue) { g_queue.matched = true; for (int i = 0; i < R.member_count; i++) if (!R.members[i].you) copy(g_queue.opponent, sizeof g_queue.opponent, R.members[i].name); }
    if (g_pendingAfter && state != "started") {
        g_pendingAfterNext = 0;
        try_send_pending_after(nowms());
    }
}

/* sets the next poll from the server's hints (with jitter and hot-loop guard) */
void pace(Watch* w, const Json& j, int root, bool wasHeld, uint64_t elapsedMs = 0) {
    double nw = j.GetNum(root, "nextWaitSec", -1), np = j.GetNum(root, "nextPollMs", -1), sc = j.GetNum(root, "pollScale", 1);
    w->scale = (sc >= 1.0 && sc <= 3.0) ? sc : (sc > 3.0 ? 3.0 : 1.0);
    if (nw >= 0.0) {
        double scaled = nw * w->scale;
        w->wait = !(scaled >= 0.0) ? 0u : (scaled > 55.0 ? 55u : uint32_t(scaled));
    }
    if (np >= 0.0) w->gap = clamp_delay_ms(np, w->gap, 500u, 60000u);
    double heldMs = j.GetNum(root, "heldMs", 0.0);
    bool unchanged = j.Has(j.Get(root, "changed")) && !j.GetBool(root, "changed", true);
    bool reallyHeld = wasHeld && ((heldMs >= 1000.0) || (unchanged && elapsedMs >= 1000u));
    if (reallyHeld) {
        w->next = nowms() + 80u;
    } else {
        uint32_t gap = clamp_delay_ms(double(w->gap) * w->scale, w->gap, 500u, 60000u);
        w->next = nowms() + jitter_pct20(gap);
    }
}

void apply_queue(const Json& j, int r) {
    OcQueue& Q = g_queue;
    const std::string st = j.GetStr(r, "status");
    if (st == "matched") {
        Q.state = OC_READY; Q.matched = false;
        on_room_view(j, j.Get(r, "room"), true);
        if (g_room.state == OC_READY) { Q.matched = true; w_queue.on = false; }
        return;
    }
    if (st == "queued") {
        Q.state = OC_READY;
        Q.waited_sec = int(j.GetNum(r, "waitedMs", 0) / 1000);
        Q.searching = int(j.GetNum(j.Get(r, "live"), "searching", Q.searching));
        Q.widened = Q.waited_sec >= 20;
        w_queue.on = true;
        cancel_held_friends();
        return;
    }
    /* "none": the entry is gone (dropped, or taken into a pairing that fell through) */
    if (Q.state == OC_READY && !Q.matched) { Q.state = OC_IDLE; g_notices.push_back("The search ended. Try again."); }
    w_queue.on = false;
}

void apply_friends(const Json& j, int r) {
    OcFriends& F = g_friends;
    uint32_t rev = F.rev;
    std::string newRev = j.GetStr(r, "rev");
    if (!is_safe_token(newRev)) newRev.clear();
    if (j.Has(j.Get(r, "changed")) && !j.GetBool(r, "changed", true)) { F.state = OC_READY; return; }
    /* the recent players come from their own request, which a held or background poll does not repeat */
    OcFriend recent[10];
    const int recent_count = F.recent_count;
    memcpy(recent, F.recent, sizeof recent);
    memset(&F, 0, sizeof F);
    F.state = OC_READY;
    F.rev = rev;
    F.recent_count = recent_count;
    memcpy(F.recent, recent, sizeof recent);
    if (newRev != g_friendsRev) { g_friendsRev = newRev; F.rev = ++g_friendsRevSeen; }
    const int fr = j.Get(r, "friends");
    for (int i = 0; i < j.Size(fr) && F.count < OC_MAX_FRIENDS; i++) {
        int f = j.At(fr, i);
        OcFriend& o = F.friends[F.count++];
        copy(o.name, sizeof o.name, j.GetStr(f, "name"));
        copy(o.code, sizeof o.code, j.GetStr(f, "code"));
        copy(o.status, sizeof o.status, j.GetStr(f, "status"));
        const std::string& p = j.GetStr(f, "presence");
        o.presence = p == "online" ? OC_ONLINE : p == "searching" ? OC_SEARCHING : p == "room" ? OC_IN_ROOM : p == "match" ? OC_IN_MATCH : OC_OFFLINE;
        o.rating = int(j.GetNum(f, "rating", 0));
        o.tier = -1;
        const int pr = j.Get(f, "presence");
        if (j.TypeOf(pr) == Json::OBJ) copy(o.room, sizeof o.room, j.GetStr(pr, "room"));
        if (!j.GetStr(f, "room").empty()) copy(o.room, sizeof o.room, j.GetStr(f, "room"));
        for (int t = (int)g_tiers.size() - 1; t >= 0 && o.rating > 0; t--) if (o.rating >= g_tiers[t].min) { o.tier = t; break; }
    }
    const int rq = j.Get(r, "requestsReceived");
    for (int i = 0; i < j.Size(rq) && F.request_count < OC_MAX_REQUESTS; i++) {
        OcFriend& o = F.requests[F.request_count++];
        int q = j.At(rq, i);
        copy(o.name, sizeof o.name, j.GetStr(q, "name"));
        copy(o.code, sizeof o.code, j.GetStr(q, "code"));
        o.tier = -1;
    }
    const int inv = j.Get(r, "invites");
    for (int i = 0; i < j.Size(inv) && F.invite_count < 4; i++) {
        int q = j.At(inv, i);
        OcInvite& o = F.invites[F.invite_count++];
        copy(o.from_name, sizeof o.from_name, j.GetStr(j.Get(q, "from"), "name"));
        copy(o.from_code, sizeof o.from_code, j.GetStr(j.Get(q, "from"), "code"));
        copy(o.room, sizeof o.room, j.GetStr(q, "room"));
        o.age_sec = int(j.GetNum(q, "ageSec", 0));
        std::string key = std::string(o.from_code) + "/" + o.room;
        bool seen = false;
        for (const std::string& k : g_seenInvites) if (k == key) seen = true;
        if (!seen && g_toast.empty()) {
            g_seenInvites.push_back(key);
            if (g_seenInvites.size() > 16) g_seenInvites.pop_front();
            g_toast = std::string(o.from_name) + (j.GetBool(q, "call", false) ? " is calling you" : " invited you to a room");
            g_toastRoom = o.room;
        }
    }
    const int bl = j.Get(r, "blocked");
    for (int i = 0; i < j.Size(bl) && F.blocked_count < OC_MAX_BLOCKED; i++) {
        OcFriend& o = F.blocked[F.blocked_count++];
        int q = j.At(bl, i);
        copy(o.name, sizeof o.name, j.GetStr(q, "name"));
        copy(o.code, sizeof o.code, j.GetStr(q, "code"));
        o.tier = -1;
    }
    const int sent = j.Get(r, "requestsSent");
    F.sent_count = j.Size(sent);
    for (int i = 0; i < F.sent_count && i < 4; i++) copy(F.sent[i], sizeof F.sent[i], j.GetStr(j.At(sent, i), "name"));
}

void apply_recent(const Json& j, int r) {
    OcFriends& F = g_friends;
    F.recent_count = 0;
    memset(g_recentMeta, 0, sizeof g_recentMeta);
    const int pl = j.Get(r, "players");
    for (int i = 0; i < j.Size(pl) && F.recent_count < 10; i++) {
        int p = j.At(pl, i);
        int idx = F.recent_count++;
        OcFriend& o = F.recent[idx];
        memset(&o, 0, sizeof o);
        copy(o.name, sizeof o.name, j.GetStr(p, "name"));
        copy(o.code, sizeof o.code, j.GetStr(p, "code"));
        o.tier = -1;
        HdsvcRecentMeta& rm = g_recentMeta[idx];
        rm.last_ms = int64_t(j.GetNum(p, "lastMs", 0));
        rm.games = int(j.GetNum(p, "games", 0));
        rm.is_friend = j.GetBool(p, "friend", false);
        int64_t now_epoch = g_haveClock ? server_now() : (int64_t(time(0)) * 1000LL);
        rm.age_min = rm.last_ms > 0 && now_epoch >= rm.last_ms ? int((now_epoch - rm.last_ms) / 60000) : 0;
        if (rm.age_min < 0) rm.age_min = 0;
    }
}

const char* const kBoards[] = {"season", "around", "friends", "daily", "weekly", "alltime", "targets", "homerun"};

void apply_board(const Json& j, int r) {
    OcBoard& B = g_board;
    int kind = B.kind, ch = B.ch;
    memset(&B, 0, sizeof B);
    memset(g_boardCodes, 0, sizeof g_boardCodes);
    B.kind = kind; B.ch = ch; B.state = OC_READY;
    B.season = int(j.GetNum(j.Get(r, "season"), "index", 0));
    const int rows = j.Get(r, "rows");
    for (int i = 0; i < j.Size(rows) && B.count < OC_MAX_BOARD; i++) {
        int q = j.At(rows, i);
        int idx = B.count++;
        OcBoardRow& o = B.rows[idx];
        o.rank = int(j.GetNum(q, "rank", i + 1));
        copy(o.name, sizeof o.name, j.GetStr(q, "name"));
        o.tier = j.Has(j.Get(q, "tier")) ? tier_index(j.GetStr(q, "tier")) : -1;
        o.rating = int(j.GetNum(q, "rating", 0));
        o.wins = int(j.GetNum(q, "wins", 0));
        o.losses = int(j.GetNum(q, "losses", 0));
        o.value = int(j.GetNum(q, "value", (kind == OC_BOARD_DAILY || kind == OC_BOARD_WEEKLY) ? o.wins : 0));
        o.ch = int(j.GetNum(q, "mainChar", ch));
        const std::string& code = j.GetStr(q, "code");
        copy(g_boardCodes[idx], sizeof g_boardCodes[idx], code);
        o.me = !code.empty() && code == g_acct.code;
        for (int f = 0; f < g_friends.count; f++) if (!code.empty() && code == g_friends.friends[f].code) o.friend_ = true;
    }
    const int me = j.Get(r, "me");
    B.my_rank = int(j.GetNum(me, "rank", 0));
    B.my_value = int(j.GetNum(me, "value", 0));
}

void apply_matches(const Json& j, int r) {
    OcMatches& M = g_matches;
    memset(&M, 0, sizeof M);
    M.state = OC_READY;
    const int ms = j.Get(r, "matches");
    for (int i = 0; i < j.Size(ms) && M.count < OC_MAX_MATCHES; i++) {
        int m = j.At(ms, i);
        OcMatch& o = M.rows[M.count++];
        memset(&o, 0, sizeof o);
        int mine = int(j.GetNum(m, "slot", 0));
        const int pl = j.Get(m, "players");
        for (int p = 0; p < j.Size(pl); p++) {
            int q = j.At(pl, p);
            if (int(j.GetNum(q, "slot", -1)) != mine) { copy(o.opp_name, sizeof o.opp_name, j.GetStr(q, "name")); break; }
        }
        const int out = j.Get(m, "outcome");
        const int chars = j.Get(out, "chars");
        o.my_ch = j.Size(chars) > mine ? int(j.Num(j.At(chars, mine))) : -1;
        o.opp_ch = j.Size(chars) > 1 - mine ? int(j.Num(j.At(chars, 1 - mine))) : -1;
        o.stage = int(j.GetNum(m, "stage", -1));
        double w = j.GetNum(out, "winner", -2);
        o.result = w == -2 ? 2 : w < 0 ? 2 : int(w) == mine ? 1 : 0;
        o.rating_change = int(j.GetNum(j.Get(m, "set"), "ratingChange", 0));
        const std::string& k = j.GetStr(m, "kind");
        o.kind = k == "ranked" ? 1 : k == "custom" ? 2 : 0;
        double ended = j.GetNum(m, "endedMs", j.GetNum(m, "createdMs", 0));
        o.age_min = ended > 0 ? int((server_now() - int64_t(ended)) / 60000) : 0;
        if (o.age_min < 0) o.age_min = 0;
    }
}

void apply_rooms(const Json& j, int r) {
    OcRooms& R = g_rooms;
    memset(&R, 0, sizeof R);
    memset(g_roomMeta, 0, sizeof g_roomMeta);
    R.state = OC_READY;
    R.total = int(j.GetNum(r, "total", 0));
    const int rs = j.Get(r, "rooms");
    for (int i = 0; i < j.Size(rs) && R.count < OC_MAX_ROOMS; i++) {
        int q = j.At(rs, i);
        int idx = R.count++;
        OcRoomSummary& o = R.rows[idx];
        HdsvcRoomMeta& meta = g_roomMeta[idx];
        copy(o.code, sizeof o.code, j.GetStr(q, "code"));
        copy(o.name, sizeof o.name, j.GetStr(q, "name"));
        const int host = j.Get(q, "host");
        copy(o.host, sizeof o.host, j.GetStr(host, "name"));
        copy(meta.host_code, sizeof meta.host_code, j.GetStr(host, "code"));
        copy(meta.state, sizeof meta.state, j.GetStr(q, "state"));
        copy(meta.ruleset, sizeof meta.ruleset, j.GetStr(q, "ruleset"));
        meta.rotation = rot_index(j.GetStr(q, "rotation"));
        meta.items = j.GetBool(q, "items", false);
        o.mode = mode_index(j.GetStr(q, "mode"));
        o.region = int(j.GetNum(q, "region", 0));
        o.players = int(j.GetNum(j.Get(q, "players"), "n", 0));
        o.max_players = int(j.GetNum(j.Get(q, "players"), "max", 2));
        o.spectators = int(j.GetNum(j.Get(q, "spectators"), "n", 0));
        o.max_spectators = int(j.GetNum(j.Get(q, "spectators"), "max", 0));
        o.badges = badges_of(j, j.Get(q, "badges"));
        o.ping_ms = j.Has(j.Get(q, "pingMs")) ? int(j.GetNum(q, "pingMs", -1)) : -1;
        meta.full = j.GetBool(q, "full", o.players >= o.max_players);
        o.joinable = j.GetBool(q, "joinable", true);
        o.compatible = j.GetBool(q, "compatible", true);
    }
    note_server_clock(j, r);
}

/* ---- ops ------------------------------------------------------------------------------------------------------------------------ */
void op_pump_start() {
    if (g_opBusy || g_ops.empty()) return;
    OpReq& o = g_ops.front();
    g_op = OC_LOADING;
    if (!send(K_OP, o.method.c_str(), o.path, o.body, 0, o.tag)) {
        if (o.tag == OP_AFTER) {
            g_pendingAfterInflight = false;
            g_pendingAfterNext = nowms() + 1000u;
        }
        g_op = OC_ERROR; g_ops.pop_front(); return;
    }
    g_opBusy = true;
}
void op_add(int tag, const char* method, const std::string& path, const std::string& body, const std::string& arg = "") {
    if (g_acct.registered == false && tag != OP_NONE) { /* the screens only call these with an account */ }
    OpReq o; o.tag = tag; o.method = method; o.path = path; o.body = body; o.arg = arg;
    g_ops.push_back(o);
    g_op = OC_LOADING;
    if (!g_opBusy) op_pump_start();
}

void try_send_pending_after(uint64_t t) {
    if (!g_pendingAfter || g_pendingAfterInflight || g_roomCode.empty()) return;
    if (g_roomState == "started") {
        if (!g_pendingAfterNext || t < g_pendingAfterNext) return;
    } else if (g_pendingAfterNext && t < g_pendingAfterNext) {
        return;
    }
    const std::string mid = !g_pendingAfterMatch.empty() ? g_pendingAfterMatch : g_matchId;
    std::string cp = code_path(g_roomCode.c_str());
    if (cp.empty()) return;
    std::string line = "~~AFTER " + std::to_string(g_pendingAfter) + " " + mid;
    std::string b = "{\"text\":";
    JsonEscapeAppend(&b, line.c_str());
    b += "}";
    g_pendingAfterInflight = true;
    g_pendingAfterNext = 0;
    op_add(OP_AFTER, "POST", "/v1/rooms/" + cp + "/chat", b, std::to_string(g_pendingAfter));
    w_room.next = 0;
}

void op_done(const Done& d, int tag) {
    OpReq cur = g_ops.empty() ? OpReq() : g_ops.front();
    if (!g_ops.empty()) g_ops.pop_front();
    g_opBusy = false;
    if (tag == OP_DELETE && d.account_gone()) {
        /* C61: deleting an already-deleted account is success. */
        drop_account(false);
        clear_room();
        memset(&g_prof, 0, sizeof g_prof);
        g_prof.tier = OC_TIER_UNRANKED;
        g_op = OC_READY;
        op_pump_start();
        return;
    }
    if (d.account_gone()) { drop_account(true); }
    if (tag == OP_ROOM_LEAVE_RECOVERY) {
        if (!g_ops.empty()) {
            op_pump_start();
        } else {
            g_op = OC_READY;
        }
        return;
    }
    if (!d.ok()) {
        note_busy(d);
        if (tag == OP_FRIEND && cur.path == "/v1/friends/status") g_notices.push_back("Status not changed: " + sentence(d));   /* nobody waits for it */
        if (tag == OP_FRIEND && cur.path == "/v1/friends/add" && g_addOppPending) {
            g_addOppPending = false;
            g_addedOpp = false; g_after.is_friend = false;
            g_notices.push_back("Friend request not sent: " + sentence(d));
        }
        if (tag == OP_AFTER) {
            g_pendingAfterInflight = false;
            if (d.status == 409 && d.code == "use_p2p") {
                /* Room is still in "started" while match results settle; retry once room view flips back to open/ready (or timer fires). */
                g_roomState = "started";
                g_pendingAfterNext = nowms() + 1500u;
                w_room.next = 0;
                g_op = OC_READY;
            } else if (d.status == 0 || d.status == 429 || d.status == 503) {
                g_pendingAfterNext = nowms() + clamp_delay_ms(d.retryAfter * 1000.0, 1500u);
                g_op = OC_READY;
            } else {
                clear_pending_after();
                g_op = OC_ERROR; set_err(sentence(d));
            }
            op_pump_start();
            return;
        }
        /* B20: recover once from stale in_match room after crash/disconnect by leaving it and retrying the original room request. */
        if ((tag == OP_ROOM_CREATE || tag == OP_ROOM_JOIN || tag == OP_ROOM_QUICK) && d.code == "in_match" && !cur.retried) {
            std::string stale = code_path(d.room.c_str());
            if (!stale.empty()) {
                cur.retried = true;
                g_ops.push_front(cur);
                OpReq lv;
                lv.tag = OP_ROOM_LEAVE_RECOVERY;
                lv.method = "POST";
                lv.path = "/v1/rooms/" + stale + "/leave";
                lv.body = "{}";
                lv.retried = true;
                g_ops.push_front(lv);
                op_pump_start();
                return;
            }
        }
        if (tag == OP_QUEUE_RESUME) { g_op = OC_ERROR; set_err(sentence(d)); }
        else {
            g_op = OC_ERROR; set_err(sentence(d));
            if (tag == OP_ROOM_QUICK && d.code == "no_room") set_err("There is no open room right now. Create one!");
            if (tag == OP_ROOM_LEAVE) { clear_room(); g_op = OC_READY; }
            if (tag == OP_ROOM_MISC && cur.path.find("/settings") != std::string::npos) g_hasPendingRoomSettings = false;
        }
        op_pump_start();
        return;
    }
    Json j;
    bool parsed = j.Parse(d.body.data(), d.body.size());
    int r = parsed ? j.Root() : -1;
    switch (tag) {
    case OP_RENAME: case OP_RELAY: if (parsed) { apply_me(j, r); } (void) save_acct(); break;
    case OP_DELETE: drop_account(false); clear_room(); memset(&g_prof, 0, sizeof g_prof); g_prof.tier = OC_TIER_UNRANKED; break;
    case OP_ROOM_CREATE: case OP_ROOM_JOIN: case OP_ROOM_QUICK: if (parsed) { g_chatSeen = 0; g_startSeq = g_startDone = 0; g_baseline = true; g_afterTheirs = 0; clear_pending_after(); on_room_view(j, r, false); } break;
    case OP_ROOM_LEAVE: clear_room(); break;
    case OP_ROOM_MISC:
        if (cur.path.find("/settings") != std::string::npos) {
            if (parsed && j.Has(j.Get(r, "code")) && j.Has(j.Get(r, "state"))) {
                on_room_view(j, r, false);
            } else if (g_hasPendingRoomSettings && g_room.state == OC_READY) {
                if (g_pendingRoomSettings.name[0]) copy(g_room.name, sizeof g_room.name, g_pendingRoomSettings.name);
                g_room.visibility = g_pendingRoomSettings.visibility;
                g_room.rotation = g_pendingRoomSettings.rotation;
                g_room.max_spectators = g_pendingRoomSettings.max_spectators;
                g_room.badges = g_pendingRoomSettings.badges;
            }
            g_hasPendingRoomSettings = false;
            w_room.next = 0;
        }
        break;
    case OP_AFTER:
        g_pendingAfterInflight = false;
        if (g_pendingAfter && cur.arg == std::to_string(g_pendingAfter)) {
            clear_pending_after();
        } else if (g_pendingAfter) {
            g_pendingAfterNext = 0;
            try_send_pending_after(nowms());
        }
        w_room.next = 0;
        break;
    case OP_FRIEND:
        if (parsed && cur.path == "/v1/friends/add") {
            g_friendAdded = j.GetStr(r, "status") == "friends" ? 1 : 0;
            copy(g_friendAddedName, sizeof g_friendAddedName, j.GetStr(r, "name"));
            g_addOppPending = false;
        }
        refresh_friends(false);
        ask_recent();   /* who is blocked or a friend changed */
        break;
    case OP_STRIKE:
        if (parsed) {
            if (j.TypeOf(j.Get(r, "room")) == Json::OBJ) on_room_view(j, j.Get(r, "room"), false);
            else if (j.Has(j.Get(r, "state")) && j.Has(j.Get(r, "code"))) on_room_view(j, r, false);
            else if (j.Has(j.Get(r, "phase"))) apply_set(j, r, j, r);
        }
        w_room.next = 0;
        break;
    default: break;
    }
    g_op = OC_READY;
    op_pump_start();
}

void refresh_friends(bool held, bool bg) {
    if (!g_acct.registered || pending_kind(K_FRIENDS_WATCH) || pending_kind(K_FRIENDS)) return;
    char q[96];
    const bool use_hold = held && !has_primary_hold();
    if (use_hold && is_safe_token(g_friendsRev)) snprintf(q, sizeof q, "/v1/friends?v=%s&wait=%u", g_friendsRev.c_str(), w_friends.wait ? w_friends.wait : 25u);
    else snprintf(q, sizeof q, "/v1/friends");
    send(use_hold ? K_FRIENDS_WATCH : K_FRIENDS, "GET", q, "", use_hold ? (w_friends.wait ? w_friends.wait : 25u) * 1000u : 0u, bg ? 1 : 0);
    if (g_friends.state == OC_IDLE) g_friends.state = OC_LOADING;
}

} // namespace

/* ======================================================================================= completion, watchers, register, tests, reports */
namespace {

bool g_matchActive = false;          /* hdnet owns the room traffic while a match runs */
hdsvc_pow::Solver g_solver;
bool g_solving = false;
std::string g_powChallenge;
std::string g_regName;
int g_regRegion = 2;
bool g_regWaiting = false;
uint64_t g_infoAt = 0, g_statusAt = 0;
int g_profWho = 0;                    /* 0 own, 1 another */

/* result report */
std::string g_resBody, g_reportedId;
uint64_t g_peekNext = 0;
int g_peekCount = 0;
int g_resState = 0, g_resFinal = 0, g_resChange = 0, g_resAttempt = 0;
uint64_t g_resNext = 0;
bool g_resPolling = false;
/* problem report */
int g_repState = 0;
/* connection test */
uint64_t g_ctT0 = 0;
/* queue in_match recovery (B20) */
std::string g_queueRetryBody;

void send_register() {
    std::string b = "{";
    bool first = true;
    kv_str(&b, "name", g_regName, &first);
    kv_int(&b, "region", g_regRegion, &first);
    if (g_acct.relay_only) kv_bool(&b, "relayOnly", true, &first);
    if (!g_powChallenge.empty() && g_solver.nonce[0]) {
        b += ",\"pow\":{\"challenge\":"; JsonEscapeAppend(&b, g_powChallenge.c_str());
        b += ",\"nonce\":"; JsonEscapeAppend(&b, g_solver.nonce);
        b += "}";
    }
    b += "}";
    g_regWaiting = true;
    if (!send(K_REGISTER, "POST", "/v1/register", b)) { g_op = OC_ERROR; g_regWaiting = false; }
}

void begin_pow(const Json& j, int r) {
    int bits = int(j.GetNum(r, "bits", 0));
    std::string ch = j.GetStr(r, "challenge");
    if (!bits || ch.empty()) { send_register(); return; }
    if (!g_solver.Start(ch.c_str(), bits)) { g_op = OC_ERROR; set_err("Online play is busy. Please try again later."); return; }
    g_powChallenge = ch;
    g_solving = true;
}

void solve_slice() {
    if (!g_solving) return;
    uint64_t t0 = nowms();
    int rc = 0;
    do rc = g_solver.Step(2000); while (rc == 0 && nowms() - t0 < 5);
    if (rc == 1) { g_solving = false; send_register(); }
    else if (rc < 0) { g_solving = false; g_op = OC_ERROR; set_err("Online play is busy. Please try again later."); }
}

void ask_info() { if (!pending_kind(K_INFO)) { send(K_INFO, "GET", "/v1/info", ""); g_infoAt = nowms(); } }

void send_room_watch() {
    if (g_roomCode.empty() || pending_kind(K_ROOM_WATCH)) return;
    std::string cp = code_path(g_roomCode.c_str());
    if (cp.empty()) return;
    char q[128];
    uint32_t wait = w_room.wait ? w_room.wait : 20;
    if (wait > 25) wait = 25;
    snprintf(q, sizeof q, "/v1/rooms/%s?v=%u&wait=%u", cp.c_str(), (unsigned)g_roomVersion, (unsigned)wait);
    send(K_ROOM_WATCH, "GET", q, "", wait * 1000u);
}

void start_watchers() { w_room.next = 0; }

void result_tick();

void dispatch(Req& rq, const Done& d) {
    const int kind = rq.kind, tag = rq.tag;
    static int trace = -1;
    if (trace < 0) trace = HDNET_DEVENV("HDSVC_TRACE") != 0;
    if (trace) fprintf(stderr, "[hdsvc] %s %s -> %d%s%s\n", rq.method.c_str(), rq.path.c_str(), d.status, d.code.empty() ? "" : " ", d.code.c_str());
    Json j;
    bool parsed = !d.body.empty() && j.Parse(d.body.data(), d.body.size());
    int r = parsed ? j.Root() : -1;
    if (d.ok()) g_busyUntil = 0;
    switch (kind) {
    case K_STATUS:
        if (d.ok() && parsed) { g_updateRequired = false; apply_status(j, r); g_status.state = OC_READY; } else { note_busy(d); g_status.state = OC_ERROR; set_err(sentence(d)); }
        break;
    case K_INFO:
        if (d.ok() && parsed) { g_updateRequired = false; apply_info(j, r); } else { note_busy(d); }
        break;
    case K_CHAL:
        if (d.ok() && parsed) begin_pow(j, r); else { note_busy(d); g_op = OC_ERROR; set_err(sentence(d)); }
        break;
    case K_REGISTER:
        g_regWaiting = false;
        if (d.ok() && parsed) {
            g_token = j.GetStr(r, "token");
            g_acct.registered = g_token.size() == 43;
            apply_me(j, r);
            g_powChallenge.clear();
            if (g_acct.registered) {
                g_acctBaseMismatch = false;
                g_acctExistedOnDisk = true;
            }
            bool saved = save_acct();
            if (!g_acct.registered) {
                g_op = OC_ERROR;
                set_err("The service sent an unexpected answer.");
            } else if (!saved) {
                /* C61: report memory-card save failure at registration instead of silently dropping the token. */
                g_op = OC_ERROR;
                set_err("Could not save your online account. Check free space.");
            } else {
                g_op = OC_READY;
                send(K_ME, "GET", "/v1/me", "");
                refresh_friends(false);
            }
        } else if (d.status == 428 && parsed && g_powChallenge.empty()) {
            int src = j.TypeOf(j.Get(r, "error")) == Json::OBJ ? j.Get(r, "error") : j.Has(j.Get(r, "details")) ? j.Get(r, "details") : r;
            begin_pow(j, src);
        } else {
            note_busy(d);
            g_op = OC_ERROR;
            if (d.code == "name_taken") set_err("That name is taken. Pick another.");
            else if (d.code == "bad_name") set_err("That name is not allowed. Pick another.");
            else set_err(sentence(d));
            g_powChallenge.clear();
        }
        break;
    case K_ME:
        if (d.ok() && parsed) { apply_me(j, r); if (!g_prof.code[0] || g_profWho == 0) { fill_profile(j, r, &g_prof, true); g_prof.state = OC_READY; } (void) save_acct(); note_server_clock(j, r); }
        else if (d.account_gone()) { drop_account(true); if (g_profWho == 0) { g_prof.state = OC_ERROR; set_err(sentence(d)); } }
        else { note_busy(d); if (g_profWho == 0) { g_prof.state = OC_ERROR; set_err(sentence(d)); } }
        break;
    case K_PROFILE:
        if (d.ok() && parsed) { fill_profile(j, r, &g_prof, tag == 0); g_prof.state = OC_READY; }
        else { note_busy(d); g_prof.state = OC_ERROR; set_err(d.code == "player_not_found" ? "No player has that code." : sentence(d)); }
        if (d.account_gone()) drop_account(true);
        break;
    case K_MATCHES:
        if (d.ok() && parsed) apply_matches(j, r); else { note_busy(d); g_matches.state = OC_ERROR; set_err(sentence(d)); }
        break;
    case K_ROOMS:
        if (d.ok() && parsed) apply_rooms(j, r); else { note_busy(d); g_rooms.state = OC_ERROR; set_err(sentence(d)); }
        break;
    case K_BOARD:
        if (d.ok() && parsed) apply_board(j, r); else { note_busy(d); g_board.state = OC_ERROR; set_err(sentence(d)); }
        break;
    case K_RECENT:
        if (d.ok() && parsed) apply_recent(j, r);
        break;
    case K_FRIENDS: case K_FRIENDS_WATCH:
        if (d.ok() && parsed) {
            g_friendsFails = 0;
            apply_friends(j, r);
            if (has_primary_hold()) w_friends.next = nowms() + jitter_pct20(60000u);
            else if (kind == K_FRIENDS_WATCH) pace(&w_friends, j, r, true, nowms() - rq.t0);
            else w_friends.next = nowms() + jitter_pct20(1500u);
            if (kind == K_FRIENDS && tag == 0) ask_recent();
        } else if (d.account_gone()) {
            drop_account(true);
        } else {
            note_busy(d);
            if (g_friends.state != OC_READY) { g_friends.state = OC_ERROR; set_err(sentence(d)); }
            if (g_friendsFails < 5) g_friendsFails++;
            uint32_t base = d.status == 0 ? 4000u : 10000u;
            uint32_t backoff = base << (g_friendsFails - 1);
            if (backoff > 60000u) backoff = 60000u;
            if (d.retryAfter > 0.0) {
                uint32_t ra = clamp_delay_ms(d.retryAfter * 1000.0, backoff, 5000u, 60000u);
                if (ra > backoff) backoff = ra;
            }
            w_friends.next = nowms() + jitter_pct20(backoff);
        }
        break;
    case K_ROOM_WATCH:
        if (d.ok() && parsed) { on_room_view(j, r, false); pace(&w_room, j, r, j.Has(j.Get(r, "changed")) && !j.GetBool(r, "changed", true), nowms() - rq.t0); }
        else if (d.status == 404 || d.status == 410 || (d.status == 403 && (d.code == "banned" || d.code == "kicked"))) {
            /* D50: clear room on 403 only for explicit banned/kicked; generic WAF/Cloudflare 403 is treated as transient. */
            bool was = g_room.state == OC_READY;
            bool keep_set = (g_set.state == OC_READY && g_set.phase == OC_SET_DONE);
            clear_room(keep_set);
            if (was && !keep_set) g_notices.push_back(d.status == 403 ? "You were removed from the room." : "The room was closed.");
        } else if (d.account_gone()) drop_account(true);
        else {
            note_busy(d);
            uint32_t backoff = clamp_delay_ms(d.retryAfter * 1000.0, d.status == 0 ? 1500u : 3000u, 500u, 60000u);
            w_room.next = nowms() + jitter_pct20(backoff);
        }
        break;
    case K_ROOM_PEEK:
        if (d.ok() && parsed) on_room_view(j, r, false);
        else if (d.status == 404 || d.status == 410) clear_room(g_set.state == OC_READY && g_set.phase == OC_SET_DONE);
        break;
    case K_QUEUE_POST:
        if (d.ok() && parsed) { g_queueRetryBody.clear(); g_queue.state = OC_READY; apply_queue(j, r); w_queue.next = 0; if (g_room.state == OC_READY) start_watchers(); }
        else {
            /* B20: recover once from stale in_match room after crash by leaving it and retrying POST /v1/queue. */
            if (d.code == "in_match" && tag == 0) {
                std::string stale = code_path(d.room.c_str());
                if (!stale.empty()) {
                    g_queueRetryBody = rq.body;
                    g_queue.state = OC_LOADING;
                    if (send(K_QUEUE_LEAVE_RECOVERY, "POST", "/v1/rooms/" + stale + "/leave", "{}")) break;
                    g_queueRetryBody.clear();
                }
            }
            note_busy(d);
            g_queueRetryBody.clear();
            g_queue.state = OC_ERROR;
            if (d.status == 429 && d.code == "cooldown") g_queue.cooldown_sec = int(clamp_delay_ms(d.retryAfter * 1000.0, 0u, 1000u, 86400000u) / 1000u);
            set_err(sentence(d));
        }
        break;
    case K_QUEUE_LEAVE_RECOVERY:
        if (d.account_gone()) {
            drop_account(true);
            g_queueRetryBody.clear();
            g_queue.state = OC_ERROR;
            set_err(sentence(d));
        } else if (g_queue.state == OC_LOADING && !g_queueRetryBody.empty()) {
            std::string body = g_queueRetryBody;
            g_queueRetryBody.clear();
            if (!send(K_QUEUE_POST, "POST", "/v1/queue", body, 0, 1)) g_queue.state = OC_ERROR;
        } else {
            g_queueRetryBody.clear();
        }
        break;
    case K_QUEUE_WATCH:
        if (d.ok() && parsed) { apply_queue(j, r); if (g_room.state == OC_READY) start_watchers(); pace(&w_queue, j, r, g_queue.state == OC_READY && w_queue.on && !g_queue.matched, nowms() - rq.t0); }
        else {
            note_busy(d);
            uint32_t backoff = clamp_delay_ms(d.retryAfter * 1000.0, d.status == 0 ? 1500u : 4000u, 500u, 60000u);
            w_queue.next = nowms() + jitter_pct20(backoff);
        }
        break;
    case K_QUEUE_DEL:
        break;
    case K_OP:
        op_done(d, tag);
        break;
    case K_RESULT:
        if (d.ok() && parsed) {
            g_resFinal = j.GetBool(r, "final", false) ? 1 : 0;
            g_resChange = int(j.GetNum(j.Get(r, "set"), "ratingChange", 0));
            g_resState = 2;
            if (!g_resFinal) { g_resPolling = true; g_resNext = nowms() + clamp_delay_ms(j.GetNum(r, "nextPollMs", 4000.0), 4000u, 4000u); }
            else { w_room.next = 0; }
            if (g_set.state == OC_READY) g_set.rating_change = g_resChange;
            apply_set_summary(j, j.Get(r, "set"), r);
        } else if (d.status == 429 || d.status == 0 || d.status == 503) {
            g_resState = 1; g_resNext = nowms() + clamp_delay_ms(d.retryAfter * 1000.0, 8000u);
            if (++g_resAttempt > 8) g_resState = -1;
        } else if (d.status == 409) { g_resState = 2; }
        else g_resState = -1;
        break;
    case K_MATCHVIEW:
        if (d.ok() && parsed) {
            g_resFinal = j.GetBool(r, "final", false) ? 1 : 0;
            g_resChange = int(j.GetNum(j.Get(r, "set"), "ratingChange", g_resChange));
            if (g_set.state == OC_READY) g_set.rating_change = g_resChange;
            apply_set_summary(j, j.Get(r, "set"), r);
            if (!g_resFinal) g_resNext = nowms() + clamp_delay_ms(j.GetNum(r, "nextPollMs", 4000.0), 4000u, 4000u); else g_resPolling = false;
        } else g_resPolling = false;
        break;
    case K_REPORT:
        g_repState = d.ok() ? 2 : -1;
        break;
    case K_CT_INFO: {
        OcConnTest& T = g_ct;
        uint64_t ms = nowms() - g_ctT0;
        if (d.ok() && parsed) {
            T.step[OC_CT_SERVER] = OC_STEP_OK;
            snprintf(T.detail[OC_CT_SERVER], sizeof T.detail[0], "answered in %u ms", (unsigned)ms);
            apply_info(j, r);
            double sm = j.GetNum(r, "serverMs", 0);
            if (sm > 1e12) {
                long long diff = ((long long)time(0) * 1000LL - (long long)sm) / 1000LL;
                long long ad = diff < 0 ? -diff : diff;
                T.step[OC_CT_CLOCK] = ad > 300 ? OC_STEP_FAIL : ad > 30 ? OC_STEP_WARN : OC_STEP_OK;
                int adi = ad > 999999 ? 999999 : (int) ad;   /* no %lld: the Vita's libc mishandles 64-bit length modifiers (netfix B8a) */
                snprintf(T.detail[OC_CT_CLOCK], sizeof T.detail[0], ad > 30 ? "off by %d s" : "ok (%d s off)", adi);
            } else { T.step[OC_CT_CLOCK] = OC_STEP_WARN; snprintf(T.detail[OC_CT_CLOCK], sizeof T.detail[0], "unknown"); }
            T.step[OC_CT_NAT] = OC_STEP_WARN; snprintf(T.detail[OC_CT_NAT], sizeof T.detail[0], "checked per match");
            T.step[OC_CT_UPNP] = OC_STEP_WARN; snprintf(T.detail[OC_CT_UPNP], sizeof T.detail[0], "not used");
            bool turn = j.GetBool(j.Get(r, "features"), "turn", true);
            T.step[OC_CT_RELAY] = turn ? OC_STEP_OK : OC_STEP_WARN;
            snprintf(T.detail[OC_CT_RELAY], sizeof T.detail[0], turn ? "relay offered" : "relay is off");
            snprintf(T.verdict, sizeof T.verdict, "The service is reachable. A direct link or the relay will be chosen per match.");
        } else {
            T.step[OC_CT_SERVER] = OC_STEP_FAIL;
            snprintf(T.detail[OC_CT_SERVER], sizeof T.detail[0], "no answer");
            for (int i = OC_CT_CLOCK; i < OC_CT_STEPS; i++) if (i != OC_CT_SERVER) T.step[i] = OC_STEP_WAIT;
            snprintf(T.verdict, sizeof T.verdict, "%s", trim(sentence(d), 90).c_str());
            if (d.status == 0) T.step[OC_CT_CLOCK] = OC_STEP_WARN;
        }
        T.running = false; T.done = true;
        break;
    }
    default: break;
    }
}

void pump_all() {
    for (Req& rq : g_req) {
        if (!rq.h) continue;
        HttpResponse resp;
        int pr = HttpPoll(rq.h, &resp);
        if (pr == 0) {
            /* a held poll gives way to a request that is waiting for the one HTTPS worker */
            if (rq.holdMs && HttpOthersWaiting(rq.h)) { HttpCancel(rq.h); rq.h = 0; int k = rq.kind; rq.kind = K_NONE;
                if (k == K_ROOM_WATCH) w_room.next = nowms() + 400;
                else if (k == K_QUEUE_WATCH) w_queue.next = nowms() + 400;
                else if (k == K_FRIENDS_WATCH) w_friends.next = nowms() + (has_primary_hold() ? jitter_pct20(60000u) : 400u); }
            else if (nowms() - rq.t0 > (rq.holdMs ? rq.holdMs + 40000u : 60000u)) { HttpCancel(rq.h); Done d; d.status = 0; d.text = "The online service did not answer."; Req c = rq; rq.h = 0; rq.kind = K_NONE; c.h = 0; dispatch(c, d); }
            continue;
        }
        Req c = rq;
        rq.h = 0; rq.kind = K_NONE;
        if (pr < 0) { Done d; d.status = 0; d.text = "The online service did not answer."; dispatch(c, d); continue; }
        Done d = make_done(resp);
        if (d.status == 426 || d.code == "update_required") { g_updateRequired = true; set_err(sentence(d)); }
        dispatch(c, d);
    }
}

void sync_transport_match_id() {
    if (g_spectator) return;
    char mid[64] = {};
    if (NpNetMatchId(mid, int(sizeof mid)) && mid[0] && strcmp(mid, "0") != 0 && is_safe_token(mid)) {
        if (g_matchId != mid) {
            g_matchId = mid;
            g_roomState = "started";
        }
    }
}

void watch_tick() {
    uint64_t t = nowms();
    if (!g_haveInfo && !pending_kind(K_INFO) && t >= g_busyUntil && t - g_infoAt > 8000) ask_info();
    if (!g_acct.registered) return;
    if (g_matchActive) {
        /* Melee HD 1.2: OnlineNet's POST /v1/rooms/{code}/started already receives matchId from the server.
         * Pull it directly from NpNetMatchId() so we skip K_ROOM_PEEK TLS bursts over the 2.4 GHz radio at match start! */
        sync_transport_match_id();
        std::string cp = code_path(g_roomCode.c_str());
        if (!cp.empty() && (g_matchId.empty() || g_matchId == g_reportedId || g_spectator) && t >= g_peekNext && !pending_kind(K_ROOM_PEEK)) {
            g_peekNext = t + (++g_peekCount < 12 ? 1000u : 4000u);   /* fallback only if POST /started has not yet delivered matchId */
            send(K_ROOM_PEEK, "GET", "/v1/rooms/" + cp, "");
        }
        result_tick();
        return;
    }
    const bool primary = has_primary_hold();
    if (w_room.on && !g_roomCode.empty() && t >= w_room.next && !pending_kind(K_ROOM_WATCH)) send_room_watch();
    if (w_queue.on && g_queue.state == OC_READY && !g_queue.matched && t >= w_queue.next && !pending_kind(K_QUEUE_WATCH)) {
        uint32_t wait = w_queue.wait ? w_queue.wait : 20; if (wait > 25) wait = 25;
        char q[48]; snprintf(q, sizeof q, "/v1/queue?wait=%u", (unsigned)wait);
        send(K_QUEUE_WATCH, "GET", q, "", wait * 1000u);
    }
    if (w_friends.on && t >= w_friends.next && t >= g_busyUntil) {
        /* B7: while a room or queue long-poll is active, poll friends non-waiting (every 60 s) so two held polls never cancel each other. */
        if (primary) refresh_friends(false, true);
        else refresh_friends(g_friends.state == OC_READY, false);
    }
    result_tick();
    try_send_pending_after(t);
    if (g_opBusy == false && !g_ops.empty()) op_pump_start();
}

/* the result and its poll go to the match that was reported: the room view may already show the next game's pending match */
void result_tick() {
    uint64_t t = nowms();
    if (!is_safe_token(g_reportedId)) return;
    if (g_resState == 1 && t >= g_resNext && !pending_kind(K_RESULT)) {
        std::string b = g_resBody;
        send(K_RESULT, "POST", "/v1/matches/" + g_reportedId + "/result", b);
    }
    if (g_resPolling && t >= g_resNext && !pending_kind(K_MATCHVIEW)) send(K_MATCHVIEW, "GET", "/v1/matches/" + g_reportedId, "");
}

void init_once() {
    if (g_inited) return;
    g_inited = true;
    resolve_base_env();   /* harness: a local copy of the service */
    load_acct();
    memset(&g_prof, 0, sizeof g_prof); g_prof.tier = OC_TIER_UNRANKED;
    g_queue.mode = 0;
    memset(g_err, 0, sizeof g_err);
    g_set.stage = -1;
    if (g_acct.registered) { send(K_ME, "GET", "/v1/me", ""); }
    ask_info();
    w_friends.on = g_acct.registered;
    w_friends.next = nowms() + 3000;
}

/* The account file the card did not give at the start: once it does, go on as init_once does. */
void watch_acct() {
    if (!g_acctUnread || nowms() < g_acctNext) return;
    load_acct();
    if (g_acctUnread || !g_acct.registered) return;
    send(K_ME, "GET", "/v1/me", "");
    w_friends.on = true;
    w_friends.next = nowms() + 3000;
}

uint32_t fnv32(const char* s) { uint32_t h = 2166136261u; for (; s && *s; s++) { h ^= (uint8_t)*s; h *= 16777619u; } return h; }

bool need_acct() {
    if (!g_inited) init_once();
    if (g_acct.registered) return true;
    if (g_acctUnread) { g_op = OC_ERROR; set_err(kAcctUnread); return false; }
    g_op = OC_ERROR; set_err("Register an online name first.");
    return false;
}

std::string room_path(const char* suffix) {
    std::string cp = code_path(g_roomCode.c_str());
    return cp.empty() ? std::string() : ("/v1/rooms/" + cp + suffix);
}

std::atomic<int> g_keepAwakeActive{0};
void refresh_keep_awake() {
    const bool on = g_matchActive ||
                    (w_queue.on && g_queue.state == OC_READY && !g_queue.matched) ||
                    (g_queue.state == OC_LOADING) ||
                    (g_room.state == OC_READY && !g_roomCode.empty()) ||
                    (g_spectator && g_spec.state == OC_READY);
    g_keepAwakeActive.store(on ? 1 : 0, std::memory_order_release);
}

} // namespace

/* ======================================================================================= the contract (online_client.h) */
extern "C" {

void oc_tick(void) {
    if (!g_inited) init_once();
    watch_acct();
    solve_slice();
    pump_all();
    watch_tick();
    refresh_keep_awake();
}
const char* oc_error(void) { return g_err[0] ? g_err : "Something went wrong."; }

void oc_status_request(void) {
    if (!g_inited) init_once();
    if (g_status.state != OC_IDLE && nowms() < g_busyUntil) return;
    g_status.state = g_status.state == OC_READY ? OC_READY : OC_LOADING;
    if (!pending_kind(K_STATUS)) { if (!send(K_STATUS, "GET", "/v1/status", "")) g_status.state = OC_ERROR; }
    g_statusAt = nowms();
}
const OcStatus* oc_status(void) { if (!g_inited) init_once(); return &g_status; }

const OcAccount* oc_account(void) { if (!g_inited) init_once(); refresh_rename_cooldown(); return &g_acct; }

void oc_register(const char* name) {
    if (!g_inited) init_once();
    if (g_opBusy || g_regWaiting || g_solving || pending_kind(K_CHAL)) return;
    if (g_acct.registered) { g_op = OC_READY; return; }
    if (g_acctUnread) { g_op = OC_ERROR; set_err(kAcctUnread); return; }
    g_regName = name ? name : "";
    if (g_regName.size() < 2) { g_op = OC_ERROR; set_err("A name needs at least 2 characters."); return; }
    int why = mp_nf::Reason(g_regName.c_str(), g_regName.size());
    if (why) { g_op = OC_ERROR; set_err("That name is not allowed. Pick another."); return; }
    g_regRegion = g_acct.region ? g_acct.region : 2;
    g_powChallenge.clear();
    g_solver.nonce[0] = 0;
    g_op = OC_LOADING;
    if (!send(K_CHAL, "GET", "/v1/register/challenge", "")) g_op = OC_ERROR;
}
void oc_rename(const char* name) {
    if (!need_acct()) return;
    if (name && mp_nf::Reason(name, strlen(name))) { g_op = OC_ERROR; set_err("That name is not allowed. Pick another."); return; }
    std::string b = "{"; bool f = true; kv_str(&b, "name", name ? name : "", &f); b += "}";
    op_add(OP_RENAME, "PUT", "/v1/me", b);
}
void oc_set_relay_only(bool on) {
    if (!g_acctLoaded) load_acct_offline();
    g_acct.relay_only = on;
    if (g_inited || g_acctExistedOnDisk) (void) save_acct();
    if (!g_inited || !g_acct.registered) return;
    std::string b = "{"; bool f = true; kv_bool(&b, "relayOnly", on, &f); b += "}";
    op_add(OP_RELAY, "PUT", "/v1/me", b);
}
int oc_input_delay(void) {
    if (!g_acctLoaded) load_acct_offline();
    if (g_acctUnread || g_acctBaseMismatch || !g_acctExistedOnDisk) return -1;
    int d = g_acct.input_delay;
    if (d < 0) d = 0;
    if (d > 6) d = 6;
    return d;
}
void oc_set_input_delay(int delay) {
    if (delay < 0) delay = 0;
    if (delay > 6) delay = 6;
    if (!g_acctLoaded) load_acct_offline();
    g_acct.input_delay = delay;
    if (pc_net_set_manual_delay != nullptr) pc_net_set_manual_delay(delay);
    if (melee_options_sync_net_delay != nullptr) melee_options_sync_net_delay(delay);
    if (g_inited || g_acctExistedOnDisk) (void) save_acct();
}
void oc_set_ping_hud(bool on) {
    if (!g_acctLoaded) load_acct_offline();
    g_acct.ping_hud = on;
    if (g_inited || g_acctExistedOnDisk) (void) save_acct();
}
void oc_set_replays(bool on) {
    if (!g_acctLoaded) load_acct_offline();
    g_acct.replays = on;
    if (g_inited || g_acctExistedOnDisk) (void) save_acct();
}
void oc_delete_account(void) { if (need_acct()) op_add(OP_DELETE, "DELETE", "/v1/account", ""); }
OcState oc_op(void) { return g_op; }

void oc_profile_request(const char* code) {
    if (!need_acct()) { g_prof.state = OC_ERROR; return; }
    g_profWho = code && *code ? 1 : 0;
    std::string cp = g_profWho ? code_path(code) : "";
    if (g_profWho && cp.empty()) { g_prof.state = OC_ERROR; set_err("That player code is not valid."); return; }
    g_prof.state = OC_LOADING;
    std::string path = g_profWho ? ("/v1/players/" + cp) : "/v1/me";
    if (!send(g_profWho ? K_PROFILE : K_ME, "GET", path, "", 0, g_profWho ? 1 : 0)) g_prof.state = OC_ERROR;
}
const OcProfile* oc_profile(void) { return &g_prof; }

void oc_matches_request(void) {
    if (!need_acct()) { g_matches.state = OC_ERROR; return; }
    g_matches.state = OC_LOADING;
    if (!send(K_MATCHES, "GET", "/v1/me/matches?limit=12", "")) g_matches.state = OC_ERROR;
}
const OcMatches* oc_matches(void) { return &g_matches; }

void oc_rooms_request(const OcRoomFilter* f) {
    if (!need_acct()) { g_rooms.state = OC_ERROR; return; }
    g_rooms.state = OC_LOADING;
    std::string q = "/v1/rooms/public?compatible=1&from=" + std::to_string(region_bits(g_acct.region));
    if (f && f->mode >= 0 && f->mode < OC_MODES) q += std::string("&mode=") + mode_name(f->mode);
    if (f && f->region) q += "&region=" + std::to_string(f->region);
    if (f && f->open_only) q += "&open=1";
    if (!send(K_ROOMS, "GET", q, "")) g_rooms.state = OC_ERROR;
}
void hdsvc_rooms_poll(int mode, int region, bool open_only) {
    if (!g_inited) init_once();
    if (!g_acct.registered || pending_kind(K_ROOMS) || nowms() < g_busyUntil) return;
    if (g_rooms.state == OC_IDLE) g_rooms.state = OC_LOADING;
    std::string q = "/v1/rooms/public?compatible=1&from=" + std::to_string(region_bits(g_acct.region));
    if (mode >= 0 && mode < OC_MODES) q += std::string("&mode=") + mode_name(mode);
    if (region) q += "&region=" + std::to_string(region);
    if (open_only) q += "&open=1";
    send(K_ROOMS, "GET", q, "");
}
const OcRooms* oc_rooms(void) { return &g_rooms; }

void oc_room_create(const OcRoomCreate* c) {
    if (!need_acct() || !c) return;
    int maxp = c->max_players >= 2 && c->max_players <= 4 ? c->max_players : 2;
    int mode = c->mode >= 0 && c->mode < OC_MODES ? c->mode : OC_MODE_1V1;
    if (mode == OC_MODE_1V1 && maxp != 2) mode = OC_MODE_FFA;
    else if (mode == OC_MODE_TEAMS && maxp != 4) maxp = 4;
    int rot = maxp >= 3 ? c->rotation : OC_ROT_NONE;
    std::string b = "{"; bool f = true;
    if (c->name[0]) kv_str(&b, "name", c->name, &f);
    kv_str(&b, "visibility", vis_name(c->visibility), &f);
    kv_str(&b, "mode", mode_name(mode), &f);
    kv_int(&b, "maxPlayers", maxp, &f);
    kv_int(&b, "maxSpectators", c->max_spectators, &f);
    if (rot) kv_str(&b, "rotation", rot_name(rot), &f);
    static const char* const rs[] = {"competitive", "casual", "teams", "custom"};
    if (c->ruleset >= 0 && c->ruleset < 4) {
        /* Every room preset carries explicit gameplay options in the token (hdnet_rules.h); Competitive guarantees UCF + Frozen Stadium ON matching the FS badge. */
        HdnetRules r;
        hdnet_rules_local(&r);
        if (c->ruleset == 0) {
            r.ucf = 1;
            r.opt[0] = 1;
        }
        char t[36];
        std::string tok = hdnet_rules_encode(&r, rs[c->ruleset], t, sizeof t) ? std::string(t) : std::string(rs[c->ruleset]);
        kv_str(&b, "ruleset", tok, &f);
    }
    b += ",\"settings\":{\"items\":";
    b += (c->badges & OC_BADGE_ITEMS) ? "true}" : "false}";
    b += ",\"badges\":[";
    static const struct { int bit; const char* n; } bn[] = {{OC_BADGE_UCF, "ucf"}, {OC_BADGE_FROZEN, "frozen"}, {OC_BADGE_STOCKS, "stocks"}, {OC_BADGE_TIMED, "timed"}, {OC_BADGE_ITEMS, "items"}, {OC_BADGE_TEAMS, "teams"}};
    bool bf = true;
    for (auto& e : bn) if (c->badges & e.bit) { if (!bf) b += ','; bf = false; b += '"'; b += e.n; b += '"'; }
    b += "]}";
    op_add(OP_ROOM_CREATE, "POST", "/v1/rooms", b);
}
void oc_room_join(const char* code, bool spectate) {
    if (!need_acct() || !code) return;
    std::string b = "{"; bool f = true;
    kv_str(&b, "code", code_path(code), &f);
    if (spectate) kv_bool(&b, "spectate", true, &f);
    b += "}";
    op_add(OP_ROOM_JOIN, "POST", "/v1/rooms/join", b);
}
/* Direct connect by code: the service opens a private 1v1 room for the caller (or puts the caller into the room of a callee who dialled first) and rings the
 * callee through the friends invites. Same answer as oc_room_join: oc_op(), then oc_room(). */
void hdsvc_hangup(void) { oc_room_leave(); }
bool hdsvc_call(const char* code) {
    if (!need_acct() || !code || !*code) return false;
    std::string b = "{"; bool f = true;
    kv_str(&b, "code", code, &f);
    b += "}";
    op_add(OP_ROOM_JOIN, "POST", "/v1/call", b);
    return true;
}
void oc_room_quick(int mode) {
    if (!need_acct()) return;
    std::string b = "{"; bool f = true;
    if (mode >= 0 && mode < OC_MODES) kv_str(&b, "mode", mode_name(mode), &f);
    b += "}";
    op_add(OP_ROOM_QUICK, "POST", "/v1/quick/room", b);
}

const OcRoomView* oc_room(void) { return &g_room; }
static void room_leave_body(const char* body) {
    if (g_roomCode.empty()) { clear_room(); return; }
    std::string path = room_path("/leave");
    clear_room();
    g_queue.matched = false;
    if (!path.empty()) op_add(OP_ROOM_LEAVE, "POST", path, body);
}
void oc_room_leave(void) { room_leave_body("{}"); }
void hdsvc_room_forfeit(void) { room_leave_body("{\"forfeit\":true}"); }
void oc_room_kick(int slot) {
    std::string path = room_path("/kick");
    if (path.empty()) return;
    std::string b = "{\"slot\":" + std::to_string(slot) + "}";
    op_add(OP_ROOM_MISC, "POST", path, b); w_room.next = 0;
}
static const char* member_code(int slot) {
    for (int i = 0; i < g_room.member_count; i++) if (g_room.members[i].slot == slot) return g_room.members[i].code;
    return "";
}
void oc_room_mute(int slot, bool on) {
    const char* code = member_code(slot); if (!*code) return;
    std::string b = "{"; bool f = true; kv_str(&b, "code", code_path(code), &f); b += "}";
    op_add(OP_ROOM_MISC, "POST", on ? "/v1/friends/mute" : "/v1/friends/unmute", b);
    for (int i = 0; i < g_room.member_count; i++) if (g_room.members[i].slot == slot) g_room.members[i].muted = on;
}
void oc_room_block(int slot) {
    const char* code = member_code(slot); if (!*code) return;
    std::string b = "{"; bool f = true; kv_str(&b, "code", code_path(code), &f); b += "}";
    op_add(OP_ROOM_MISC, "POST", "/v1/friends/block", b);
}
void oc_room_chat_send(const char* text) {
    std::string path = room_path("/chat");
    if (path.empty() || !text || !*text) return;
    std::string t = text;
    if (t.size() > 80) t.resize(80);
    if (t[0] == '~' && t.size() > 1 && t[1] == '~') return;   /* control lines are not typed */
    std::string b = "{"; bool f = true; kv_str(&b, "text", t, &f); b += "}";
    op_add(OP_CHAT, "POST", path, b); w_room.next = 0;
}
void oc_room_start(void) {
    std::string path = room_path("/chat");
    if (path.empty() || !g_room.you_host) return;
    int seq = int((nowms() % 999998u) + 1u);
    if (seq == g_startSeq) seq = (seq % 999998) + 1;
    std::string b = "{\"text\":\"" + std::string(kStartToken) + " " + std::to_string(seq) + "\"}";
    op_add(OP_CHAT, "POST", path, b);
    g_startSeq = g_startDone = seq;   /* the host launches itself right away: its own press is consumed */
    g_room.starting = false;
}

void oc_queue_start(int mode) {
    if (!need_acct()) { g_queue.state = OC_ERROR; return; }
    static const char* const m[] = {"unranked", "ranked", "ffa"};
    hdsvc_clear_set();
    g_queueRetryBody.clear();
    memset(&g_queue, 0, sizeof g_queue);
    g_queue.mode = mode;
    g_queue.state = OC_LOADING;
    std::string b = "{"; bool f = true;
    kv_str(&b, "mode", m[mode >= 0 && mode < 3 ? mode : 0], &f);
    kv_int(&b, "region", g_acct.region ? g_acct.region : 2, &f);
    b += "}";
    if (!send(K_QUEUE_POST, "POST", "/v1/queue", b, 0, 0)) g_queue.state = OC_ERROR;
    refresh_keep_awake();
}
void oc_queue_cancel(void) {
    w_queue.on = false;
    g_queueRetryBody.clear();
    if (g_queue.state == OC_READY || g_queue.state == OC_LOADING) send(K_QUEUE_DEL, "DELETE", "/v1/queue", "");
    int mode = g_queue.mode;
    memset(&g_queue, 0, sizeof g_queue);
    g_queue.mode = mode;
    if (!has_primary_hold() && w_friends.on) {
        uint64_t soon = nowms() + 3000u;
        if (w_friends.next > soon) w_friends.next = soon;
    }
    refresh_keep_awake();
}
const OcQueue* oc_queue(void) { return &g_queue; }

const OcSet* oc_set(void) { return &g_set; }
static void set_move(const char* what, int stage) {
    if (!is_safe_token(g_setId)) return;
    std::string b = "{\"stage\":" + std::to_string(stage) + "}";
    op_add(OP_STRIKE, "POST", "/v1/sets/" + g_setId + "/" + what, b);
}
void oc_set_strike(int stage) { set_move("strike", stage); }
void oc_set_pick(int stage) { set_move("pick", stage); }

/* The results screen's view: who we played (the other player of the room; the last one seen is kept so the screen can say "LEFT" when they go), the
 * answers, whether they can be added as a friend. */
const OcRematch* oc_after(void) {
    g_after.theirs = g_afterTheirs;
    bool seen = false;
    if (!g_roomCode.empty()) {
        for (int i = 0; i < g_room.member_count; i++) {
            const OcMember& m = g_room.members[i];
            if (m.you || m.spectator) continue;
            copy(g_lastOpp, sizeof g_lastOpp, m.name); copy(g_lastOppCode, sizeof g_lastOppCode, m.code);
            seen = true; break;
        }
    }
    copy(g_after.opponent, sizeof g_after.opponent, g_lastOpp);
    g_after.opponent_left = g_lastOpp[0] && !seen;
    g_after.is_friend = false;
    for (int i = 0; i < g_friends.count; i++) if (!strcmp(g_friends.friends[i].code, g_lastOppCode)) g_after.is_friend = true;
    if (g_after.is_friend) g_after.can_add_friend = false;
    else if (!g_addedOpp) g_after.can_add_friend = seen && g_lastOppCode[0];
    return &g_after;
}
void hdsvc_start_consume(void) { g_startDone = g_startSeq; g_room.starting = false; }
void hdsvc_game_begin(void) { memset(&g_after, 0, sizeof g_after); g_afterTheirs = 0; g_addedOpp = false; clear_pending_after(); }
void oc_after_choose(int choice) {
    g_after.mine = choice;
    if (g_roomCode.empty()) return;
    g_pendingAfter = choice;
    g_pendingAfterMatch = g_matchId;
    if (g_roomState != "started") {
        g_pendingAfterNext = 0;
        try_send_pending_after(nowms());
    } else {
        g_pendingAfterNext = nowms() + 1500u;
        w_room.next = 0;
    }
}
void oc_after_add_friend(void) {
    for (int i = 0; i < g_room.member_count; i++) if (!g_room.members[i].you && !g_room.members[i].spectator) { oc_friend_add(g_room.members[i].code); g_addOppPending = true; break; }
    g_after.is_friend = true; g_after.can_add_friend = false; g_addedOpp = true;
}

void oc_friends_request(void) {
    if (!need_acct()) { g_friends.state = OC_ERROR; return; }
    if (g_friends.state != OC_READY) g_friends.state = OC_LOADING;
    g_friendsFails = 0;
    w_friends.on = true;
    if (pending_kind(K_FRIENDS_WATCH)) ask_recent();   /* the list is being watched already */
    refresh_friends(false);
}
const OcFriends* oc_friends(void) { return &g_friends; }
static void friend_op(const char* path, const char* code, const char* extraKey = 0, const std::string& extra = "") {
    if (!need_acct() || !code) return;
    std::string b = "{"; bool f = true;
    kv_str(&b, "code", code_path(code), &f);
    if (extraKey) kv_str(&b, extraKey, extra, &f);
    b += "}";
    op_add(OP_FRIEND, "POST", path, b);
}
void oc_friend_add(const char* code) { g_friendAdded = -1; friend_op("/v1/friends/add", code); }
void oc_friend_accept(const char* code) { oc_friend_add(code); }
int hdsvc_friend_added(char* name, int cap) {
    if (name && cap > 0) snprintf(name, (size_t) cap, "%s", g_friendAddedName);
    return g_friendAdded;
}
void oc_friend_decline(const char* code) { friend_op("/v1/friends/decline", code); }
void oc_friend_remove(const char* code) { friend_op("/v1/friends/remove", code); }
void oc_friend_block(const char* code) { friend_op("/v1/friends/block", code); }
void oc_friend_unblock(const char* code) { friend_op("/v1/friends/unblock", code); }
void oc_friend_invite(const char* code) {
    if (g_roomCode.empty()) friend_op("/v1/friends/invite", code);
    else friend_op("/v1/friends/invite", code, "room", code_path(g_roomCode.c_str()));
}
void oc_friend_set_status(const char* text) {
    if (!need_acct()) return;
    std::string t = text ? text : "";
    std::string clean;
    for (char c : t) if (c >= 32 && c < 127 && clean.size() < 40) clean += c;
    std::string b = "{"; bool f = true; kv_str(&b, "text", clean, &f); b += "}";
    op_add(OP_FRIEND, "POST", "/v1/friends/status", b);
}
bool oc_toast_take(char* out, int out_size, char* room_out) {
    if (g_toast.empty()) return false;
    snprintf(out, (size_t)out_size, "%s", g_toast.c_str());
    if (room_out) snprintf(room_out, 8, "%s", g_toastRoom.c_str());
    g_toast.clear(); g_toastRoom.clear();
    return true;
}

void oc_board_request(int kind, int ch) {
    if (!need_acct()) { g_board.state = OC_ERROR; return; }
    if (kind < 0 || kind >= OC_BOARDS) kind = 0;
    g_board.state = OC_LOADING; g_board.kind = kind; g_board.ch = ch; g_board.count = 0;
    std::string q = std::string("/v1/boards/") + kBoards[kind] + "?limit=50";
    if (kind == OC_BOARD_SEASON && g_boardSeason > 0 && g_seasonIndex - g_boardSeason >= 1) q = "/v1/boards/archive?limit=50&season=" + std::to_string(g_seasonIndex - g_boardSeason);
    if ((kind == OC_BOARD_TARGETS || kind == OC_BOARD_HOMERUN) && ch >= 0) q += "&ch=" + std::to_string(ch);
    if (!send(K_BOARD, "GET", q, "")) g_board.state = OC_ERROR;
}
const OcBoard* oc_board(void) { return &g_board; }

void oc_room_update(const OcRoomCreate* c) {
    std::string path = room_path("/settings");
    if (!need_acct() || !c || path.empty()) return;
    std::string b = "{"; bool f = true;
    if (c->name[0]) kv_str(&b, "name", c->name, &f);
    kv_str(&b, "visibility", vis_name(c->visibility), &f);
    kv_int(&b, "maxSpectators", c->max_spectators, &f);
    kv_str(&b, "rotation", rot_name(c->rotation), &f);
    b += ",\"badges\":[";
    static const struct { int bit; const char* n; } bn[] = {{OC_BADGE_UCF, "ucf"}, {OC_BADGE_FROZEN, "frozen"}, {OC_BADGE_STOCKS, "stocks"}, {OC_BADGE_TIMED, "timed"}, {OC_BADGE_ITEMS, "items"}, {OC_BADGE_TEAMS, "teams"}};
    bool bf = true;
    for (auto& e : bn) if (c->badges & e.bit) { if (!bf) b += ','; bf = false; b += '"'; b += e.n; b += '"'; }
    b += "]}";
    g_pendingRoomSettings = *c;
    g_hasPendingRoomSettings = true;
    op_add(OP_ROOM_MISC, "POST", path, b); w_room.next = 0;
}
int oc_board_seasons(void) { return g_seasonIndex > 1 ? g_seasonIndex - 1 : 0; }
void oc_board_season(int season) { g_boardSeason = season < 0 ? 0 : season; }
const OcSpectate* oc_spectate(void) { return &g_spec; }

void oc_conntest_start(void) {
    if (!g_inited) init_once();
    memset(&g_ct, 0, sizeof g_ct);
    g_ct.running = true;
    for (int i = 0; i < OC_CT_STEPS; i++) g_ct.step[i] = OC_STEP_WAIT;
    g_ct.step[OC_CT_WIFI] = OC_STEP_OK;
    snprintf(g_ct.detail[OC_CT_WIFI], sizeof g_ct.detail[0], "connected");
    g_ct.step[OC_CT_SERVER] = OC_STEP_RUN;
    g_ctT0 = nowms();
    if (!send(K_CT_INFO, "GET", "/v1/info", "")) {
        g_ct.running = false; g_ct.done = true;
        g_ct.step[OC_CT_WIFI] = OC_STEP_FAIL; g_ct.step[OC_CT_SERVER] = OC_STEP_FAIL;
        snprintf(g_ct.verdict, sizeof g_ct.verdict, "%s", g_err);
    }
}
const OcConnTest* oc_conntest(void) { return &g_ct; }

bool oc_notice_take(char* out, int out_size) {
    if (g_notices.empty()) return false;
    snprintf(out, (size_t)out_size, "%s", g_notices.front().c_str());
    g_notices.pop_front();
    return true;
}

/* ---------------------------------------------------------------------------------------------------------- hdsvc_* */
void hdsvc_configure(const char* base_url, const char* app_version, const char* build_hex, const char* data_dir) {
    if (base_url && *base_url) { C.base = base_url; while (!C.base.empty() && C.base.back() == '/') C.base.pop_back(); }
    resolve_base_env();
    if (app_version && *app_version) C.app = app_version;
    if (build_hex && *build_hex) C.build = build_hex;
    if (data_dir && *data_dir) C.dir = data_dir;
    g_inited = false;      /* reload the account for the new address */
    g_acctLoaded = false;
    g_acctExistedOnDisk = false;
    g_acctBaseMismatch = false;
    g_acctUnread = false;
    g_token.clear();
    memset(&g_acct, 0, sizeof g_acct);
    g_busyUntil = 0; g_updateRequired = false; g_queueRetryBody.clear(); g_friendsFails = 0;
    init_once();
}
bool hdsvc_update_required(void) { return g_updateRequired; }
void hdsvc_set_build(const char* build_hex) { C.build = build_hex ? build_hex : ""; }
const char* hdsvc_build_hex(void) { return C.build.c_str(); }
uint32_t hdsvc_build_fingerprint(void) { return fnv32(C.build.c_str()) ? fnv32(C.build.c_str()) : 1u; }
void hdsvc_pump(void) { oc_tick(); }
void hdsvc_shutdown(void) {
    for (Req& r : g_req) if (r.h) { HttpCancel(r.h); r.h = 0; r.kind = K_NONE; }
    clear_pending_after();
    g_keepAwakeActive.store(0, std::memory_order_release);
    if (g_inited && g_acct.registered) save_acct();
    g_inited = false;
    g_acctLoaded = false;
    g_acctExistedOnDisk = false;
    g_acctBaseMismatch = false;
    g_acctUnread = false;
    g_token.clear();
    memset(&g_acct, 0, sizeof g_acct);
}
void hdsvc_set_match_active(bool on) {
    g_matchActive = on;
    g_peekCount = 0;
    if (on) {
        sync_transport_match_id();
        /* Give POST /v1/rooms/{code}/started a 3 s window to hand matchId over via NpNetMatchId() before falling back to K_ROOM_PEEK. */
        g_peekNext = (!g_spectator && NpNetActive()) ? (nowms() + 3000u) : 0;
    } else {
        g_peekNext = 0;
        w_room.next = 0;
    }
    refresh_keep_awake();
}
bool hdsvc_prepare_transport(void) {
    if (!g_inited) init_once();
    if (!g_acct.registered || g_token.empty()) return false;
    NpNetConfigureService(C.base.c_str(), g_token.c_str(), C.app.c_str(), C.build.c_str());
    return true;
}
const char* hdsvc_account_name(void) { return g_acct.name; }
void hdsvc_account_options(int* relay_only, int* input_delay) {
    if (!g_acctLoaded) load_acct_offline();
    if (relay_only) *relay_only = g_acct.relay_only ? 1 : 0;
    if (input_delay) *input_delay = g_acct.input_delay;
}
void hdsvc_set_region(int region) {
    if (!g_acctLoaded) load_acct_offline();
    g_acct.region = region_bits(region);
    if (g_inited || g_acctExistedOnDisk) (void) save_acct();
    if (!g_inited || !g_acct.registered) return;
    std::string b = "{"; bool f = true; kv_int(&b, "region", g_acct.region, &f); b += "}";
    op_add(OP_RELAY, "PUT", "/v1/me", b);
}
void hdsvc_clear_set(void) {
    memset(&g_set, 0, sizeof g_set);
    g_set.stage = -1;
    g_setId.clear();
}
const char* hdsvc_board_code(int idx) {
    if (idx < 0 || idx >= g_board.count || idx >= OC_MAX_BOARD) return "";
    return g_boardCodes[idx];
}
bool hdsvc_room_meta(int idx, HdsvcRoomMeta* out) {
    if (!out || idx < 0 || idx >= g_rooms.count || idx >= OC_MAX_ROOMS) return false;
    *out = g_roomMeta[idx];
    return true;
}
bool hdsvc_room_meta_get(int idx, char* state_out, size_t state_cap, char* ruleset_out, size_t ruleset_cap,
                         char* host_code_out, size_t host_cap, int* rotation_out, bool* items_out, bool* full_out) {
    if (idx < 0 || idx >= g_rooms.count || idx >= OC_MAX_ROOMS) return false;
    const HdsvcRoomMeta& m = g_roomMeta[idx];
    if (state_out && state_cap) snprintf(state_out, state_cap, "%s", m.state);
    if (ruleset_out && ruleset_cap) snprintf(ruleset_out, ruleset_cap, "%s", m.ruleset);
    if (host_code_out && host_cap) snprintf(host_code_out, host_cap, "%s", m.host_code);
    if (rotation_out) *rotation_out = m.rotation;
    if (items_out) *items_out = m.items;
    if (full_out) *full_out = m.full;
    return true;
}
bool hdsvc_recent_meta(int idx, HdsvcRecentMeta* out) {
    if (!out || idx < 0 || idx >= g_friends.recent_count || idx >= 10) return false;
    *out = g_recentMeta[idx];
    return true;
}
bool hdsvc_recent_meta_get(int idx, int64_t* last_ms_out, int* games_out, int* age_min_out, bool* is_friend_out) {
    if (idx < 0 || idx >= g_friends.recent_count || idx >= 10) return false;
    const HdsvcRecentMeta& m = g_recentMeta[idx];
    if (last_ms_out) *last_ms_out = m.last_ms;
    if (games_out) *games_out = m.games;
    if (age_min_out) *age_min_out = m.age_min;
    if (is_friend_out) *is_friend_out = m.is_friend;
    return true;
}
bool hdsvc_match_active(void) { return g_matchActive; }
bool hdsvc_keep_awake_active(void) { return g_keepAwakeActive.load(std::memory_order_acquire) != 0; }
const char* hdsvc_room_code(void) { return g_roomCode.c_str(); }
const char* hdsvc_match_id(void) { return g_matchId.c_str(); }
const char* hdsvc_room_ruleset(void) { return g_room.ruleset_token; }
bool hdsvc_room_is_spectator(void) { return g_spectator; }
int hdsvc_room_player_count(void) { return g_playersInRoom; }

bool hdsvc_report_result(const char* body_json) {
    if (!is_safe_token(g_matchId) || !body_json || !g_acct.registered) return false;
    std::string b = body_json;
    /* add build + attempt just before the closing brace */
    size_t p = b.rfind('}');
    if (p == std::string::npos) return false;
    std::string add;
    if (!C.build.empty() && b.find("\"build\"") == std::string::npos) add += ",\"build\":\"" + C.build + "\"";
    b.insert(p, add);
    g_reportedId = g_matchId;
    g_resBody = b; g_resState = 1; g_resAttempt = 0; g_resFinal = 0; g_resChange = 0; g_resNext = 0; g_resPolling = false;
    return true;
}
int hdsvc_result_state(int* final_out, int* rating_change) {
    if (final_out) *final_out = g_resFinal;
    if (rating_change) *rating_change = g_resChange;
    return g_resState;
}
int hdsvc_report_problem(const char* note, const char* log, const char* conn) {
    if (!g_acct.registered || g_repState == 1) return -1;
    std::string b = "{"; bool f = true;
    kv_int(&b, "v", 1, &f);
    kv_str(&b, "app", C.app, &f);
    if (!C.build.empty()) kv_str(&b, "build", C.build, &f);
    kv_str(&b, "note", trim(note ? note : "", 400), &f);
    if (log && *log) { std::string l = log; if (l.size() > 24000) l = l.substr(l.size() - 24000); kv_str(&b, "log", l, &f); }
    if (conn && *conn) kv_str(&b, "conn", trim(conn, 300), &f);
    b += "}";
    g_repState = 1;
    if (!send(K_REPORT, "POST", "/v1/report", b)) { g_repState = -1; return -1; }
    return 0;
}
int hdsvc_report_state(void) { return g_repState; }
int hdsvc_name_filtered(const char* utf8) { return utf8 && mp_nf::Reason(utf8, strlen(utf8)) ? 1 : 0; }

} // extern "C"
