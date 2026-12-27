/* Unit test of the id tables in hdnet_ids.h against the service's list (online-api.md). The game's own enums (CharacterKind, StKind) are tied to the same
 * numbers by _Static_asserts in hdnet_game.c, so a moved enum breaks that build.  Build: gcc -I .. hdnet_ids_test.c -o hdnet_ids_test */
#include <stdio.h>
#include <string.h>
#include "hdnet_ids.h"

static int bad;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); bad++; } } while (0)

int main(void) {
    /* every playable fighter of the game keeps the service's id (Slippi / online-api.md order) */
    static const struct { int ck; int ext; const char* name; } chars[] = {
        { 0, 0, "Captain Falcon" }, { 1, 1, "Donkey Kong" }, { 2, 2, "Fox" }, { 3, 3, "Mr. Game & Watch" },
        { 4, 4, "Kirby" }, { 5, 5, "Bowser" }, { 6, 6, "Link" }, { 7, 7, "Luigi" }, { 8, 8, "Mario" },
        { 9, 9, "Marth" }, { 10, 10, "Mewtwo" }, { 11, 11, "Ness" }, { 12, 12, "Peach" }, { 13, 13, "Pikachu" },
        { 14, 14, "Ice Climbers" }, { 15, 15, "Jigglypuff" }, { 16, 16, "Samus" }, { 17, 17, "Yoshi" },
        { 18, 18, "Zelda" }, { 19, 19, "Sheik" }, { 20, 20, "Falco" }, { 21, 21, "Young Link" },
        { 22, 22, "Dr. Mario" }, { 23, 23, "Roy" }, { 24, 24, "Pichu" }, { 25, 25, "Ganondorf" },
    };
    for (unsigned i = 0; i < sizeof chars / sizeof chars[0]; i++) {
        CHECK(hdnet_ext_char(chars[i].ck) == chars[i].ext);
        CHECK(strcmp(hdnet_ext_char_name[chars[i].ext], chars[i].name) == 0);
    }
    CHECK(sizeof chars / sizeof chars[0] == HDNET_EXT_CHARS && 26 == HDNET_EXT_CHARS);
    /* what is not a playable fighter is unknown */
    CHECK(hdnet_ext_char(26) == -1);
    CHECK(hdnet_ext_char(27) == -1 && hdnet_ext_char(28) == -1 && hdnet_ext_char(29) == -1 && hdnet_ext_char(30) == -1);
    CHECK(hdnet_ext_char(31) == -1 && hdnet_ext_char(32) == -1 && hdnet_ext_char(33) == -1);
    CHECK(hdnet_ext_char(-1) == -1 && hdnet_ext_char(1000) == -1);
    /* the six stages the server's ranked pools use, by name */
    CHECK(hdnet_ext_stage(31) == 31 && hdnet_ext_stage(32) == 32 && hdnet_ext_stage(3) == 3);
    CHECK(hdnet_ext_stage(2) == 2 && hdnet_ext_stage(8) == 8 && hdnet_ext_stage(28) == 28);
    /* every real stage kind is itself, the dummy / test / out of range ones are -1 */
    for (int st = 2; st <= 32; st++) CHECK(hdnet_ext_stage(st) == st);
    CHECK(hdnet_ext_stage(0) == -1 && hdnet_ext_stage(1) == -1 && hdnet_ext_stage(-1) == -1 && hdnet_ext_stage(85) == -1 && hdnet_ext_stage(328) == -1);
    printf(bad ? "hdnet_ids_test: %d FAILED\n" : "hdnet_ids_test: all passed\n", bad);
    return bad != 0;
}
