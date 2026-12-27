/* Gameplay options that change the simulation, agreed per ROOM and folded into the match fingerprint (so two consoles with different local settings play
 * with the room's values, and a build or option that differs is refused at the join, never a silent desync).
 *
 * The room's `ruleset` token on the service carries them: "<preset>.r1<8 hex digits>" (preset competitive | casual | teams | custom; the block is the
 * four option bytes below). The host's LOCAL options go into the token when the room is created; every console (host included) applies the TOKEN of the
 * room it plays in, whatever its own settings say. Ranked / unranked queue rooms carry no block: the default (competitive) values apply.
 *
 * New simulation options: add a byte to HdnetRules (opt[0] = frozen_stadium, opt[1] = unlock_all), set it in the game's local-options hook
 * (melee_net_local_rules), read it through the locked options store / hdnet_rules_active() in the game code (non-NULL while an online match runs;
 * NULL = use the local setting). */
#ifndef HDNET_RULES_H
#define HDNET_RULES_H
#include <stdio.h>
#include <string.h>

#define HDNET_MATCH_TIMED 1u
#define HDNET_MATCH_ITEMS 2u
#define HDNET_MATCH_TEAMS 4u

typedef struct HdnetRules {
    unsigned char ucf;         /* 1 = UCF (the community's shield-drop / dash-back fixes) */
    unsigned char wide;        /* 1 = widescreen offscreen bounds (blast zones / camera) in the simulation */
    unsigned char opt[2];      /* opt[0] = frozen_stadium (0/1), opt[1] = unlock_all (0/1) */
    unsigned char match_flags; /* bit 0 = timed, bit 1 = items, bit 2 = teams (0 = default stock/no-items/FFA) */
} HdnetRules;

static inline void hdnet_rules_default(HdnetRules* r) {
    memset(r, 0, sizeof *r);
    r->ucf = 1;
    r->wide = 1;
    r->opt[0] = 1; /* frozen_stadium: mandatory online/LAN to prevent async GrPs*.dat desyncs */
    r->opt[1] = 1; /* unlock_all: mandatory online/LAN so differing saves never desync */
}

/* Enforce non-negotiable networked simulation invariants regardless of room token or local settings. */
static inline void hdnet_rules_enforce_net(HdnetRules* r) {
    r->opt[0] = 1; /* frozen_stadium */
    r->opt[1] = 1; /* unlock_all */
}

/* "<preset>.r1<hex>" into out; returns the length, 0 when it does not fit */
static inline int hdnet_rules_encode(const HdnetRules* r, const char* preset, char* out, int cap) {
    int n = snprintf(out, (size_t) cap, "%s.r1%02x%02x%02x%02x", preset, r->ucf, r->wide, r->opt[0], r->opt[1]);
    return n > 0 && n < cap ? n : 0;
}

static inline int hdnet_rules_hex(const char* s, unsigned char* out) {
    unsigned v = 0;
    for (int i = 0; i < 2; i++) {
        char c = s[i];
        v <<= 4;
        if (c >= '0' && c <= '9') v |= (unsigned) (c - '0');
        else if (c >= 'a' && c <= 'f') v |= (unsigned) (c - 'a' + 10);
        else return 0;
    }
    *out = (unsigned char) v;
    return 1;
}

/* 1 when the token carries a rules block (out = its values); 0 otherwise (out = the defaults) */
static inline int hdnet_rules_parse(const char* token, HdnetRules* out) {
    hdnet_rules_default(out);
    const char* p = token ? strstr(token, ".r1") : NULL;
    if (!p || strlen(p) < 3 + 8) return 0;
    p += 3;
    HdnetRules r;
    memset(&r, 0, sizeof r);
    if (!hdnet_rules_hex(p, &r.ucf) || !hdnet_rules_hex(p + 2, &r.wide) || !hdnet_rules_hex(p + 4, &r.opt[0]) || !hdnet_rules_hex(p + 6, &r.opt[1])) return 0;
    *out = r;
    return 1;
}

/* the fingerprint two consoles must share: the build's, mixed with the option bytes (FNV-1a) */
static inline unsigned hdnet_rules_fp(unsigned build_fp, const HdnetRules* r) {
    unsigned h = build_fp ? build_fp : 2166136261u;
    const unsigned char b[5] = {r->ucf, r->wide, r->opt[0], r->opt[1], r->match_flags};
    for (int i = 0; i < 5; i++) { h ^= b[i]; h *= 16777619u; }
    return h ? h : 1u;
}
#ifdef __cplusplus
extern "C" {
#endif
void hdnet_rules_local(HdnetRules* out);          /* this console's own settings (weak game hook melee_net_local_rules, harness env overrides) */
void hdnet_hub_rules_release(void);               /* match over (any path): the local options apply again */
const HdnetRules* hdnet_rules_active(void);       /* the room's options while an online/LAN match runs, else NULL */
void hdnet_core_set_session_rules(const HdnetRules* r); /* host: attach HdnetRules to R_WELCOME / R_START handshake */
int hdnet_core_get_session_rules(HdnetRules* out);      /* client/host: 1 if session rules were agreed/received, else 0 */
#ifdef __cplusplus
}
#endif
#endif
