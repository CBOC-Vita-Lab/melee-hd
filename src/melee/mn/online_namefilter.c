/* Online text filter (see online_namefilter.h). The list is data: it is never printed or logged. */
#include "online_namefilter.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

static const char* const kNfSubstring[] = {"fuck", "shit", "cunt", "nigg", "fagg", "bitch", "whore", "nazi", "hitler", "pussy", "vagina", "asshole", "bastard", "retard", "molest", "pedoph", "paedo", "cumshot", "blowjob", "handjob", "dildo", "jizz", "suckmyd", "killkid", "killyour", "wetback", "penis", "cocksuck", "motherfu", "dickhead", "masturb", "orgasm", "genocide", "kikes", "chinks"};
static const int kNfSubstringN = 35;
static const char* const kNfWord[] = {"slut", "rape", "raper", "rapes", "raped", "cock", "dick", "anus", "twat", "wank", "porn", "pedo", "kike", "spic", "chink", "coon", "gook", "paki", "tranny", "trannie", "nonce", "anal", "boob", "boobs", "tits", "cum", "tard", "kys", "sexy", "nude", "heil", "adolf", "fuk", "fuq", "phuk", "dyke", "whor", "hoe", "bollocks", "jerkoff", "nigga", "nigger", "ass", "fag", "rapist", "rapists"};
static const int kNfWordN = 46;
static const char* const kNfExact[] = {"ass", "fag", "cum", "tit", "sex", "kkk", "gay", "jew", "xxx", "rtard", "fvck"};
static const int kNfExactN = 11;
static const char* const kNfReservedExact[] = {"admin", "administrator", "moderator", "mod", "system", "server", "staff", "support", "official", "cboc", "null", "undefined", "nintendo", "nextlevel", "anonymous"};
static const int kNfReservedExactN = 15;
static const char* const kNfReservedWord[] = {"admin", "administrator", "moderator", "mod", "staff", "support", "official", "cboc", "gm", "sysop", "nintendo", "developer", "server", "system", "helpdesk"};
static const int kNfReservedWordN = 15;
static const char* const kNfReservedPrefix[] = {"admin", "moderat", "cboc", "nintendo", "sysop", "staff"};
static const int kNfReservedPrefixN = 6;

#define NF_MAXFOLD 96
#define NF_MAXWORDS 24

static uint32_t nfNext(const uint8_t* s, size_t len, size_t* i)
{
    uint8_t c = s[*i];
    if (c < 0x80) { ++*i; return c; }
    if (c >= 0xC2 && c < 0xE0 && *i + 1 < len && (s[*i + 1] & 0xC0) == 0x80) {
        uint32_t v = (uint32_t) (c & 0x1F) << 6 | (s[*i + 1] & 0x3F);
        *i += 2;
        return v;
    }
    if (c >= 0xE0 && c < 0xF0 && *i + 2 < len && (s[*i + 1] & 0xC0) == 0x80 && (s[*i + 2] & 0xC0) == 0x80) {
        uint32_t v = (uint32_t) (c & 0x0F) << 12 | (uint32_t) (s[*i + 1] & 0x3F) << 6 | (s[*i + 2] & 0x3F);
        *i += 3;
        return v;
    }
    ++*i;
    return 0xFFFFFFFFu;
}

static char nfWide(uint32_t c)
{
    switch (c) {
    case 0xe0: case 0xe1: case 0xe2: case 0xe3: case 0xe4: case 0xe5: return 'a';
    case 0xe7: return 'c';
    case 0xe8: case 0xe9: case 0xea: case 0xeb: return 'e';
    case 0xec: case 0xed: case 0xee: case 0xef: return 'i';
    case 0xf1: return 'n';
    case 0xf2: case 0xf3: case 0xf4: case 0xf5: case 0xf6: return 'o';
    case 0xf9: case 0xfa: case 0xfb: case 0xfc: return 'u';
    case 0xfd: case 0xff: return 'y';
    case 0x430: return 'a'; case 0x435: return 'e'; case 0x43e: return 'o'; case 0x440: return 'p';
    case 0x441: return 'c'; case 0x445: return 'x'; case 0x443: return 'y'; case 0x43a: return 'k';
    default: return 0;
    }
}

static char nfFoldCp(uint32_t cp)
{
    char c = 0;
    if (cp < 0x80) {
        c = (char) cp;
        if (c >= 'A' && c <= 'Z') c = (char) (c - 'A' + 'a');
    } else {
        uint32_t lo = cp;
        if (cp >= 0xC0 && cp <= 0xDE && cp != 0xD7) lo = cp + 0x20;
        else if (cp >= 0x410 && cp <= 0x42F) lo = cp + 0x20;
        c = nfWide(lo);
    }
    if (!c) return 0;
    switch (c) {
    case '0': c = 'o'; break; case '1': c = 'l'; break; case '3': c = 'e'; break; case '4': c = 'a'; break; case '5': c = 's'; break;
    case '7': c = 't'; break; case '8': c = 'b'; break; case '9': c = 'g'; break; case '@': c = 'a'; break; case '$': c = 's'; break;
    case '!': c = 'l'; break; case '+': c = 't'; break; case '|': c = 'l'; break;
    default: break;
    }
    if (c < 'a' || c > 'z') return 0;
    return c == 'i' ? 'l' : c == 'v' ? 'u' : c == 'q' ? 'g' : c;
}

static size_t nfFold(const uint8_t* s, size_t len, char* out)
{
    char tmp[NF_MAXFOLD + 1];
    size_t n = 0, o = 0, i;
    for (i = 0; i < len && s[i] && n < NF_MAXFOLD;) {
        char c = nfFoldCp(nfNext(s, len, &i));
        if (c) tmp[n++] = c;
    }
    for (i = 0; i < n; ++i) {
        if (tmp[i] == 'p' && i + 1 < n && tmp[i + 1] == 'h') { out[o++] = 'f'; ++i; }
        else out[o++] = tmp[i];
    }
    out[o] = 0;
    return o;
}
static size_t nfFoldStr(const char* s, char* out) { return nfFold((const uint8_t*) s, strlen(s), out); }

static size_t nfCollapse(const char* in, size_t n, int keep, char* out)
{
    size_t o = 0, i = 0;
    while (i < n) {
        size_t j = i, run, put, k;
        while (j < n && in[j] == in[i]) ++j;
        run = j - i;
        put = run > (size_t) keep ? (size_t) keep : run;
        for (k = 0; k < put; ++k) out[o++] = in[i];
        i = j;
    }
    out[o] = 0;
    return o;
}
static int nfHasDouble(const char* e) { size_t i; for (i = 0; e[i] && e[i + 1]; ++i) if (e[i] == e[i + 1]) return 1; return 0; }

typedef struct NfViews { char v[3][NF_MAXFOLD + 1]; size_t n[3]; } NfViews;
static void nfMakeViews(const char* f, size_t n, NfViews* w)
{
    memcpy(w->v[0], f, n + 1); w->n[0] = n;
    w->n[1] = nfCollapse(f, n, 2, w->v[1]);
    w->n[2] = nfCollapse(f, n, 1, w->v[2]);
}
static int nfContains(const char* hay, size_t hn, const char* e, size_t en)
{
    size_t i;
    if (!en || en > hn) return 0;
    for (i = 0; i + en <= hn; ++i) if (!memcmp(hay + i, e, en)) return 1;
    return 0;
}
static int nfContainsEntry(const NfViews* w, const char* e)
{
    size_t en = strlen(e); int dbl = nfHasDouble(e), i;
    for (i = 0; i < 3; ++i) if ((i < 2 || !dbl) && nfContains(w->v[i], w->n[i], e, en)) return 1;
    return 0;
}
static int nfEqualsEntry(const NfViews* w, const char* e)
{
    size_t en = strlen(e); int dbl = nfHasDouble(e), i;
    for (i = 0; i < 3; ++i) if ((i < 2 || !dbl) && w->n[i] == en && !memcmp(w->v[i], e, en)) return 1;
    return 0;
}

typedef struct NfWord { char f[NF_MAXFOLD + 1]; size_t n; } NfWord;
static int nfAlnum(uint32_t c) { return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z'); }

int oc_text_filter(const char* utf8)
{
    const uint8_t* s = (const uint8_t*) utf8;
    size_t len = strlen(utf8), wn, i;
    char whole[NF_MAXFOLD + 1], folded[NF_MAXFOLD + 1], plural[NF_MAXFOLD + 2];
    static NfWord words[NF_MAXWORDS * 2];
    static NfViews wv[NF_MAXWORDS * 2];
    NfViews whv;
    int nw = 0, e, reserved = 0;
    uint8_t cur[NF_MAXFOLD * 3 + 4];
    size_t cl = 0;
    uint32_t prev = 0;

    wn = nfFold(s, len, whole);
    if (!wn) return 0;
#define NF_FLUSH() do { \
        if (cl) { \
            if (nw < NF_MAXWORDS * 2 - 1) { \
                words[nw].n = nfFold(cur, cl, words[nw].f); \
                if (words[nw].n) { \
                    size_t b = 0, en = cl; int changed; \
                    while (b < en && cur[b] >= '0' && cur[b] <= '9') ++b; \
                    while (en > b && cur[en - 1] >= '0' && cur[en - 1] <= '9') --en; \
                    changed = (b != 0 || en != cl) && en > b; \
                    ++nw; \
                    if (changed) { words[nw].n = nfFold(cur + b, en - b, words[nw].f); if (words[nw].n) ++nw; } \
                } \
            } \
            cl = 0; \
        } } while (0)
    for (i = 0; i < len && s[i];) {
        size_t at = i;
        uint32_t cp = nfNext(s, len, &i);
        if (cp == 0xFFFFFFFFu) { NF_FLUSH(); prev = 0; continue; }
        if (!(nfAlnum(cp) || cp >= 0xC0)) { NF_FLUSH(); prev = 0; continue; }
        if (prev >= 'a' && prev <= 'z' && cp >= 'A' && cp <= 'Z') NF_FLUSH();
        if (cl + (i - at) < sizeof cur) { memcpy(cur + cl, s + at, i - at); cl += i - at; }
        prev = cp;
    }
    NF_FLUSH();
#undef NF_FLUSH
    for (i = 0; i < (size_t) nw; ++i) nfMakeViews(words[i].f, words[i].n, &wv[i]);
    nfMakeViews(whole, wn, &whv);
    for (e = 0; e < kNfReservedWordN && !reserved; ++e) {
        nfFoldStr(kNfReservedWord[e], folded);
        snprintf(plural, sizeof plural, "%ss", folded);
        for (i = 0; i < (size_t) nw && !reserved; ++i) reserved = nfEqualsEntry(&wv[i], folded) || nfEqualsEntry(&wv[i], plural);
    }
    for (e = 0; e < kNfReservedPrefixN && !reserved; ++e) {
        nfFoldStr(kNfReservedPrefix[e], folded);
        for (i = 0; i < (size_t) nw && !reserved; ++i) reserved = !strncmp(words[i].f, folded, strlen(folded));
    }
    for (e = 0; e < kNfReservedExactN && !reserved; ++e) {
        nfFoldStr(kNfReservedExact[e], folded);
        reserved = !strcmp(whole, folded);
    }
    if (reserved) return 2;
    for (e = 0; e < kNfSubstringN; ++e) { nfFoldStr(kNfSubstring[e], folded); if (nfContainsEntry(&whv, folded)) return 1; }
    for (e = 0; e < kNfExactN; ++e) { nfFoldStr(kNfExact[e], folded); if (nfEqualsEntry(&whv, folded)) return 1; }
    for (e = 0; e < kNfWordN; ++e) {
        nfFoldStr(kNfWord[e], folded);
        snprintf(plural, sizeof plural, "%ss", folded);
        for (i = 0; i < (size_t) nw; ++i) if (nfEqualsEntry(&wv[i], folded) || nfEqualsEntry(&wv[i], plural)) return 1;
    }
    return 0;
}
