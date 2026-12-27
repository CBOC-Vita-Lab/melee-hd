/* gcc -Wall -I .. hdnet_rules_test.c && ./a.out */
#include <assert.h>
#include <stdio.h>
#include "hdnet_rules.h"
int main(void) {
    HdnetRules a, b, d;
    char tok[40];
    hdnet_rules_default(&a);
    assert(a.ucf == 1 && a.wide == 1 && a.opt[0] == 1 && a.opt[1] == 1); /* B4 + B8: frozen_stadium=1 & unlock_all=1 by default */
    assert(hdnet_rules_encode(&a, "casual", tok, sizeof tok) > 0);
    assert(!strcmp(tok, "casual.r101010101"));
    assert(hdnet_rules_parse(tok, &b) == 1 && b.ucf == 1 && b.wide == 1 && b.opt[0] == 1 && b.opt[1] == 1);
    a.ucf = 0; a.wide = 0; a.opt[0] = 0; a.opt[1] = 0xab;
    assert(hdnet_rules_encode(&a, "custom", tok, sizeof tok) > 0);
    assert(hdnet_rules_parse(tok, &b) == 1 && b.ucf == 0 && b.wide == 0 && b.opt[0] == 0 && b.opt[1] == 0xab);
    /* B4 + B8: hdnet_rules_enforce_net unconditionally forces frozen_stadium=1 and unlock_all=1 even on tokens that disabled them */
    {
        HdnetRules parsed;
        assert(hdnet_rules_parse("casual.r101000000", &parsed) == 1);
        assert(parsed.ucf == 1 && parsed.wide == 0 && parsed.opt[0] == 0 && parsed.opt[1] == 0);
        hdnet_rules_enforce_net(&parsed);
        assert(parsed.ucf == 1 && parsed.wide == 0 && parsed.opt[0] == 1 && parsed.opt[1] == 1);
    }
    assert(hdnet_rules_parse("competitive", &d) == 0 && d.ucf == 1 && d.wide == 1 && d.opt[0] == 1 && d.opt[1] == 1); /* no block: defaults */
    assert(hdnet_rules_parse("casual.r1zz000000", &d) == 0 && d.ucf == 1 && d.opt[0] == 1 && d.opt[1] == 1);           /* garbage: defaults */
    assert(hdnet_rules_parse("casual.r10100", &d) == 0 && d.opt[0] == 1 && d.opt[1] == 1);                              /* short: defaults */
    assert(hdnet_rules_fp(0x1234, &a) == hdnet_rules_fp(0x1234, &b));        /* equal rules, equal fingerprint */
    { HdnetRules w = a; w.wide = 1; assert(hdnet_rules_fp(0x1234, &a) != hdnet_rules_fp(0x1234, &w)); }   /* widescreen alone changes it */
    assert(hdnet_rules_fp(0x1234, &a) != hdnet_rules_fp(0x1234, &d));        /* a different option, a different fingerprint */
    assert(hdnet_rules_fp(0x1234, &d) != hdnet_rules_fp(0x1235, &d));        /* a different build, a different fingerprint */
    /* opt[0] = frozen_stadium, opt[1] = unlock_all */
    {
        HdnetRules f = {1, 1, {1, 1}};
        assert(hdnet_rules_encode(&f, "casual", tok, sizeof tok) > 0);
        assert(!strcmp(tok, "casual.r101010101"));
        assert(hdnet_rules_parse(tok, &b) == 1 && b.ucf == 1 && b.wide == 1 && b.opt[0] == 1 && b.opt[1] == 1);
        HdnetRules f0 = {1, 1, {1, 0}}, f1 = {1, 1, {0, 1}}, def;
        hdnet_rules_default(&def);
        assert(hdnet_rules_fp(0x1234, &f0) != hdnet_rules_fp(0x1234, &def));
        assert(hdnet_rules_fp(0x1234, &f1) != hdnet_rules_fp(0x1234, &def));
        assert(hdnet_rules_fp(0x1234, &f0) != hdnet_rules_fp(0x1234, &f1));
        assert(hdnet_rules_fp(0x1234, &f) == hdnet_rules_fp(0x1234, &def));
    }
    assert(hdnet_rules_encode(&a, "custom", tok, 8) == 0);                    /* does not fit */
    puts("hdnet_rules_test: all passed");
    return 0;
}
