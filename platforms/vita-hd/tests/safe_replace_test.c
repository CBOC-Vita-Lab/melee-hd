/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Host test of vita_safe_replace.h recovery: a complete newer .tmp is preferred over .bak, an incomplete one is not. */
#include "vita_safe_replace.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int s_fail;
#define CHECK(c, what) do { if (!(c)) { fprintf(stderr, "FAIL: %s (%s:%d)\n", what, __FILE__, __LINE__); ++s_fail; } } while (0)

static char s_dir[256];

static void put(const char* name, const char* text)
{
    char p[320];
    FILE* f;
    snprintf(p, sizeof p, "%s/%s", s_dir, name);
    f = fopen(p, "wb");
    if (f) { fputs(text, f); fclose(f); }
}
static int is(const char* name, const char* text)
{
    char p[320], buf[128];
    size_t n;
    FILE* f;
    snprintf(p, sizeof p, "%s/%s", s_dir, name);
    f = fopen(p, "rb");
    if (!f) return text == NULL;
    n = fread(buf, 1, sizeof buf - 1, f);
    fclose(f);
    buf[n] = 0;
    return text != NULL && strcmp(buf, text) == 0;
}
static void clear(void)
{
    static const char* const names[] = { "f", "f.tmp", "f.bak" };
    for (size_t i = 0; i < 3; ++i) { char p[320]; snprintf(p, sizeof p, "%s/%s", s_dir, names[i]); remove(p); }
}
static int only_new(const char* candidate, void* ctx)
{
    char buf[16] = { 0 };
    FILE* f = fopen(candidate, "rb");
    (void) ctx;
    if (!f) return 0;
    if (fread(buf, 1, sizeof buf - 1, f) == 0) buf[0] = 0;
    fclose(f);
    return strncmp(buf, "NEW", 3) == 0 || strncmp(buf, "OLD", 3) == 0;
}

int main(int argc, char** argv)
{
    char path[320];
    snprintf(s_dir, sizeof s_dir, "%s", argc > 1 ? argv[1] : "/tmp");
    snprintf(path, sizeof path, "%s/f", s_dir);

    clear(); put("f.tmp", "NEW1"); put("f.bak", "OLD1");
    CHECK(melee_safe_recover_file(path) == 2 && is("f", "NEW1") && is("f.bak", "OLD1") && is("f.tmp", NULL),
          "a complete .tmp (same size as .bak) beside .bak wins: it is the newer copy");

    clear(); put("f.tmp", "NE"); put("f.bak", "OLD1");
    CHECK(melee_safe_recover_file(path) == 1 && is("f", "OLD1"), "a short .tmp loses to .bak");

    clear(); put("f.tmp", ""); put("f.bak", "OLD1");
    CHECK(melee_safe_recover_file(path) == 1 && is("f", "OLD1"), "an empty .tmp loses to .bak");

    clear(); put("f.tmp", "NEW1");
    CHECK(melee_safe_recover_file(path) == 2 && is("f", "NEW1"), "only a .tmp: it is used");

    clear(); put("f.bak", "OLD1");
    CHECK(melee_safe_recover_file(path) == 1 && is("f", "OLD1"), "only a .bak: it is used");

    clear(); put("f", "CUR"); put("f.tmp", "NEW1"); put("f.bak", "OLD1");
    CHECK(melee_safe_recover_file(path) == 0 && is("f", "CUR") && is("f.tmp", "NEW1") && is("f.bak", "OLD1"), "an existing file is left alone");

    clear(); put("f.tmp", "XXXXXXXX"); put("f.bak", "OLD1");
    CHECK(melee_safe_recover_file_ex(path, only_new, NULL) == 1 && is("f", "OLD1"), "a validator rejecting .tmp: .bak");

    clear(); put("f.tmp", "NEW-LONGER"); put("f.bak", "OLD1");
    CHECK(melee_safe_recover_file_ex(path, only_new, NULL) == 2 && is("f", "NEW-LONGER"), "a validator accepting .tmp of another size: .tmp");

    clear(); put("f.tmp", "XXXX"); put("f.bak", "YYYY");
    CHECK(melee_safe_recover_file_ex(path, only_new, NULL) == 0 && is("f", NULL), "nothing valid: nothing restored");

    clear();
    CHECK(melee_safe_write_file(path, "ONE", 3) && melee_safe_write_file(path, "TWO", 3) && is("f", "TWO") && is("f.tmp", NULL),
          "write + replace leaves the new file and no .tmp");
    clear();
    if (s_fail) { fprintf(stderr, "safe_replace_test: %d failure(s)\n", s_fail); return 1; }
    printf("safe replace recovery: all cases OK\n");
    return 0;
}
