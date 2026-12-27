/* hdnet ids: the game's character and stage numbers as the online service wants them in a result report (online-api.md section 1 and 7).
 * Characters: external ids 0..25 (Captain Falcon 0 ... Ganondorf 25), the order of the game's CharacterKind (Player_GetPlayerCharacter), so the
 * table is the identity for the 26 playable fighters and -1 for everything else (Master Hand, wireframes, Giga Bowser, Crazy Hand, sandbag, Popo alone,
 * "none"). Stages: the game's StKind (Stage_80225194), 2..0x20 are the real stages, anything else (dummy, test, the move-test stages) is -1.
 * Pure functions with no game dependency, so a plain host test can check the tables (tests/hdnet_ids_test.c). */
#ifndef HDNET_IDS_H
#define HDNET_IDS_H

#ifdef __cplusplus
extern "C" {
#endif

#define HDNET_EXT_CHARS 26

/* CharacterKind -> the service's character id, -1 = unknown / not playable */
static inline int hdnet_ext_char(int ckind) { return ckind >= 0 && ckind < HDNET_EXT_CHARS ? ckind : -1; }
/* StKind -> the service's stage id, -1 = unknown */
static inline int hdnet_ext_stage(int stkind) { return stkind >= 2 && stkind <= 0x20 ? stkind : -1; }
/* The service's short names (for logs and the test): index = external id */
static const char* const hdnet_ext_char_name[HDNET_EXT_CHARS] = {
    "Captain Falcon", "Donkey Kong", "Fox", "Mr. Game & Watch", "Kirby", "Bowser", "Link", "Luigi", "Mario", "Marth", "Mewtwo", "Ness", "Peach",
    "Pikachu", "Ice Climbers", "Jigglypuff", "Samus", "Yoshi", "Zelda", "Sheik", "Falco", "Young Link", "Dr. Mario", "Roy", "Pichu", "Ganondorf",
};

#ifdef __cplusplus
}
#endif
#endif
