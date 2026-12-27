/* Regression test for Level 1 SFX Bank 2 defrag deadlock (HSD_SynthSFXBankDeflagSync),
 * DevCom soft-reset wait (HSD_DevComIsBusy), and Bank 2 overflow re-queue loop
 * (HSD_SynthSFXHeaderLoadCallback + lbaudio_ax.c fn_80026C04).
 *
 * Modes:
 *   ./sfx_defrag_test                  Synthetic no-disc test: builds 5 valid .ssm files,
 *                                      loads Bank 2, evicts the first group, runs
 *                                      HSD_SynthSFXBankDeflag(2) + HSD_SynthSFXBankDeflagSync()
 *                                      under a SIGALRM watchdog, verifies ARAM byte relocation,
 *                                      verifies Bank 2 overflow callback (-1, entrynum), and
 *                                      verifies HSD_DevComIsBusy(1) drains via pc_os_yield().
 *   ./sfx_defrag_test <GALE01.iso>     Real-disc lbAudioAx integration test: cycles 6 waves of
 *                                      4-fighter + stage SFX groups through lbAudioAx_80027168()
 *                                      + lbAudioAx_80027648() to force real Bank 2 eviction +
 *                                      defrag, then forces genuine Bank 2 overflow through
 *                                      fn_80026C04() and verifies it terminates cleanly instead
 *                                      of infinitely re-queueing the overflowing group.
 */

#include <dolphin/ar.h>
#include <dolphin/arq.h>
#include <dolphin/dvd.h>
#include <dolphin/os.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <melee/lb/lbaudio_ax.h>
#include <melee/lb/lblanguage.h>
#include <sysdolphin/baselib/devcom.h>
#include <sysdolphin/baselib/synth.h>

#include "host.h"
#include "pc/pc.h"

static int g_fails = 0;
static const char* g_phase = "init";

#define CHECK(cond)                                                            \
    do {                                                                       \
        if (!(cond)) {                                                         \
            fprintf(stderr, "FAIL [%s] %s:%d: %s\n", g_phase, __FILE__,        \
                    __LINE__, #cond);                                          \
            g_fails++;                                                         \
        }                                                                      \
    } while (0)

static void on_watchdog(int sig)
{
    (void) sig;
    fprintf(stderr, "FATAL: watchdog timeout (DEADLOCK) in phase '%s'!\n",
            g_phase);
    _exit(124);
}

static void noop_poll(void)
{
}

void pc_bootui_scene(int in_match)
{
    (void) in_match;
}

void host_boot_mark(const char* name)
{
    (void) name;
}

static void put_be32(u8* p, u32 v)
{
    p[0] = (u8) (v >> 24);
    p[1] = (u8) (v >> 16);
    p[2] = (u8) (v >> 8);
    p[3] = (u8) v;
}

/* Write a minimal valid Melee .ssm file with 1 entry, 1 voice, and `sample_bytes`
 * of deterministic ARAM sample data filled with `fill_byte`. */
static int write_synth_ssm(const char* path, u32 sample_bytes, u32 base_sfx_id,
                           u8 fill_byte)
{
    /* Entry stream layout for 1 entry with 1 voice:
     *   +0x00: voice count = 1
     *   +0x04: sample rate = 32000
     *   +0x08: 0x40-byte AX voice block (loopFlag=1, loopAddr, endAddr, curAddr, ADPCM)
     * Total header_size = 0x48. Sample data begins at OSRoundUp32B(0x48 + 0x10) = 0x60. */
    const u32 header_size = 0x48;
    const u32 sample_off = 0x60;
    u32 total = sample_off + sample_bytes;
    u8* buf = (u8*) calloc(1, total);
    FILE* f;
    if (!buf) {
        return -1;
    }

    /* 0x00..0x0F: SSM header */
    put_be32(buf + 0x00, header_size);
    put_be32(buf + 0x04, sample_bytes);
    put_be32(buf + 0x08, 1); /* entry count */
    put_be32(buf + 0x0C, base_sfx_id);

    /* 0x10..0x1F: first 16 bytes of entry stream (read with header) */
    put_be32(buf + 0x10, 1);          /* voice count */
    put_be32(buf + 0x14, 32000);      /* sample rate */
    put_be32(buf + 0x18, 0x00010000); /* loopFlag=1, format=0 */
    put_be32(buf + 0x1C, 0x00000010); /* loopAddress */

    /* 0x20..0x57: remainder of entry stream */
    put_be32(buf + 0x20, sample_bytes * 2); /* endAddress (nibbles) */
    put_be32(buf + 0x24, 0x00000002);       /* currentAddress */

    /* 0x60..: sample payload in ARAM */
    memset(buf + sample_off, fill_byte, sample_bytes);

    f = fopen(path, "wb");
    if (!f) {
        free(buf);
        return -1;
    }
    if (fwrite(buf, 1, total, f) != total) {
        fclose(f);
        free(buf);
        return -1;
    }
    fclose(f);
    free(buf);
    return 0;
}

static int check_aram_fill(u32 aram_off, u32 len, u8 expected)
{
    const u8* aram = aurora_aram_base();
    u32 i;
    if (!aram) {
        return 0;
    }
    for (i = 0; i < len; i++) {
        if (aram[aram_off + i] != expected) {
            fprintf(stderr,
                    "ARAM mismatch at 0x%X+0x%X: got 0x%02X expected 0x%02X\n",
                    aram_off, i, aram[aram_off + i], expected);
            return 0;
        }
    }
    return 1;
}

static int g_overflow_cb_calls = 0;
static int g_overflow_cb_arg0 = 0;
static int g_overflow_cb_arg1 = 0;

static void on_overflow_cb(int arg0, int arg1)
{
    g_overflow_cb_calls++;
    g_overflow_cb_arg0 = arg0;
    g_overflow_cb_arg1 = arg1;
}

static void init_os_and_audio_heap(void)
{
    void* lo;
    void* hi;
    void* audio_lo;
    void* audio_hi;

    OSInit();
    OSInitAlarm();
    lo = OSGetArenaLo();
    hi = OSGetArenaHi();
    lo = OSInitAlloc(lo, hi, 4);
    OSSetArenaLo(lo);

    audio_lo = OSAllocFromArenaLo(4 * 1024 * 1024, 32);
    audio_hi = (u8*) audio_lo + 4 * 1024 * 1024;
    HSD_Synth_804D6018 = OSCreateHeap(audio_lo, audio_hi);
    CHECK(HSD_Synth_804D6018 >= 0);
}

static int run_synthetic_tests(void)
{
    char dir[] = "/tmp/sfxdefragtestXXXXXX";
    char path[512];
    static u32 ar_stack[16];
    const u32 bank0_sz = 0x4000;
    const u32 bank1_sz = 0x4000;
    const u32 bank2_sz = 0x10000;
    u32 bank2_base;
    int entryA, entryB, entryC, entryD, entryHuge;
    u8* read_buf;

    g_phase = "synthetic-setup";
    if (!mkdtemp(dir)) {
        perror("mkdtemp");
        return 1;
    }
    snprintf(path, sizeof(path), "%s/files", dir);
    mkdir(path, 0755);
    snprintf(path, sizeof(path), "%s/files/audio", dir);
    mkdir(path, 0755);
    snprintf(path, sizeof(path), "%s/files/audio/us", dir);
    mkdir(path, 0755);

    snprintf(path, sizeof(path), "%s/files/audio/us/grpA.ssm", dir);
    CHECK(write_synth_ssm(path, 0x4000, 100, 0xA1) == 0);
    snprintf(path, sizeof(path), "%s/files/audio/us/grpB.ssm", dir);
    CHECK(write_synth_ssm(path, 0x4000, 200, 0xB2) == 0);
    snprintf(path, sizeof(path), "%s/files/audio/us/grpC.ssm", dir);
    CHECK(write_synth_ssm(path, 0x4000, 300, 0xC3) == 0);
    snprintf(path, sizeof(path), "%s/files/audio/us/grpD.ssm", dir);
    CHECK(write_synth_ssm(path, 0x6000, 400, 0xD4) == 0);
    snprintf(path, sizeof(path), "%s/files/audio/us/huge.ssm", dir);
    CHECK(write_synth_ssm(path, 0x8000, 500, 0xE5) == 0);

    init_os_and_audio_heap();
    CHECK(host_disc_open(dir) == 0);

    ARInit(ar_stack, 16);
    ARQInit();
    HSD_SynthInit(0, 64, 0, bank0_sz + bank1_sz + bank2_sz);
    /* HSD_SynthInit allocates 0x500 silence buffer first, then bank_size from ARAM */
    bank2_base = 0x4000 + 0x500 + bank0_sz + bank1_sz;
    HSD_SynthSFXAllocateBank(bank0_sz);
    HSD_SynthSFXAllocateBank(bank1_sz);
    HSD_SynthSFXAllocateBank(bank2_sz);

    /* ---- Test 1A: Bank 2 eviction + HSD_SynthSFXBankDeflagSync() ---- */
    g_phase = "synthetic-load-abc";
    alarm(5);
    entryA = HSD_SynthSFXLoad("/audio/us/grpA.ssm", 2, NULL, 0);
    entryB = HSD_SynthSFXLoad("/audio/us/grpB.ssm", 2, NULL, 0);
    entryC = HSD_SynthSFXLoad("/audio/us/grpC.ssm", 2, NULL, 0);
    HSD_SynthSFXWaitForLoadCompletion(noop_poll);
    alarm(0);

    CHECK(entryA >= 0 && entryB >= 0 && entryC >= 0);
    CHECK(check_aram_fill(bank2_base + 0x0000, 0x4000, 0xA1));
    CHECK(check_aram_fill(bank2_base + 0x4000, 0x4000, 0xB2));
    CHECK(check_aram_fill(bank2_base + 0x8000, 0x4000, 0xC3));

    /* Evict grpA to create a hole at the front of Bank 2, forcing ARAM relocation. */
    g_phase = "synthetic-bank2-defrag-sync";
    HSD_SynthSFXGroupDataRemove(entryA);
    alarm(5);
    HSD_SynthSFXBankDeflag(2);
    HSD_SynthSFXBankDeflagSync();
    alarm(0);

    CHECK(!HSD_DevComIsBusy(3));
    CHECK(check_aram_fill(bank2_base + 0x0000, 0x4000, 0xB2));
    CHECK(check_aram_fill(bank2_base + 0x4000, 0x4000, 0xC3));

    /* Load grpD (0x6000) into compacted Bank 2 (0x8000 free now; would have overflowed before defrag). */
    g_phase = "synthetic-load-d-after-defrag";
    alarm(5);
    entryD = HSD_SynthSFXLoad("/audio/us/grpD.ssm", 2, NULL, 0);
    HSD_SynthSFXWaitForLoadCompletion(noop_poll);
    alarm(0);
    CHECK(entryD >= 0);
    CHECK(check_aram_fill(bank2_base + 0x8000, 0x6000, 0xD4));

    /* ---- Test 1B: Bank 2 overflow callback delivers (-1, entrynum) and drains ---- */
    g_phase = "synthetic-bank2-overflow-cb";
    alarm(5);
    entryHuge = HSD_SynthSFXLoad("/audio/us/huge.ssm", 2, on_overflow_cb, 0);
    HSD_SynthSFXWaitForLoadCompletion(noop_poll);
    alarm(0);
    CHECK(entryHuge >= 0);
    CHECK(g_overflow_cb_calls == 1);
    CHECK(g_overflow_cb_arg0 == -1);
    CHECK(g_overflow_cb_arg1 == entryHuge);
    CHECK(HSD_SynthSFXGetPendingLoadCount() == 0);

    /* ---- Test 1C: HSD_DevComIsBusy(1) wait drains via pc_os_yield() ---- */
    g_phase = "synthetic-devcom-busy-yield";
    read_buf = (u8*) OSAllocFromArenaLo(0x100, 32);
    memset(read_buf, 0, 0x100);
    alarm(5);
    HSD_DevComRequest(entryB, 0x60, (uintptr_t) read_buf, 0x40, 0x21, 1, NULL,
                      NULL);
    while (HSD_DevComIsBusy(1)) {
        pc_os_yield();
    }
    alarm(0);
    CHECK(read_buf[0] == 0xB2 && read_buf[0x3F] == 0xB2);

    printf("sfx_defrag_test (synthetic): %s\n",
           g_fails ? "FAILED" : "ALL PASSED");
    return g_fails != 0;
}

static int run_disc_tests(const char* disc_path)
{
    /* 6 distinct waves of 4 fighters + stage (ChKind IDs & StKind IDs) to force
     * repeated Bank 2 evictions and HSD_SynthSFXBankDeflag(2) + DeflagSync(). */
    static const int waves[6][5] = {
        { 8, 1, 6, 16, 31 },  /* Mario, DK, Link, Samus + Battlefield */
        { 17, 4, 2, 12, 32 }, /* Yoshi, Kirby, Fox, Pikachu + Final Destination */
        { 7, 0, 11, 5, 8 },   /* Luigi, Falcon, Ness, Bowser + Yoshi's Story */
        { 9, 10, 18, 19, 2 }, /* Peach, IceClimbers, Zelda, Sheik + FoD */
        { 18, 16, 20, 25, 28 }, /* Zelda, Samus, Falco, Ganondorf + Dream Land */
        { 21, 22, 23, 24, 3 },  /* YoungLink, DrMario, Roy, Pichu + Pokemon Stadium */
    };
    int w;

    g_phase = "disc-init";
    init_os_and_audio_heap();
    CHECK(host_disc_open(disc_path) == 0);
    lbLang_SetSavedLanguage(LANG_US);

    alarm(10);
    lbAudioAx_8002838C();
    lbAudioAx_80028690();
    alarm(0);

    /* ---- Test 2A: Real lbAudioAx Bank 2 eviction + defrag across 6 waves ---- */
    for (w = 0; w < 6; w++) {
        u64 mask = 0;
        int k;
        g_phase = "disc-bank2-defrag-wave";
        for (k = 0; k < 4; k++) {
            mask |= lbAudioAx_80026E84((CharacterKind) waves[w][k]);
        }
        mask |= lbAudioAx_80026EBC((StKind) waves[w][4]);
        CHECK(mask != 0);

        alarm(10);
        lbAudioAx_80026F2C(0xC);
        lbAudioAx_8002702C(0xC, mask);
        lbAudioAx_80027168();
        lbAudioAx_80027648();
        alarm(0);
        printf("  wave %d/6 loaded cleanly (mask=0x%llX)\n", w + 1,
               (unsigned long long) mask);
    }

    /* ---- Test 2B: Force genuine Bank 2 overflow inside lbAudioAx fn_80026C04 ---- */
    g_phase = "disc-bank2-overflow-fn_80026C04";
    {
        /* Consume Bank 2 ARAM directly behind lbAudioAx's back so the next
         * lbAudioAx_80027168() passes its own accounting check, then triggers
         * genuine Bank 2 overflow inside HSD_SynthSFXHeaderLoadCallback ->
         * fn_80026C04(-1, entrynum). Without the fix, fn_80026C04 infinitely
         * re-queues the overflowing group and watchdog aborts! */
        static const char* fillers[] = {
            "/audio/us/fox.ssm",     "/audio/us/mario.ssm",
            "/audio/us/link.ssm",    "/audio/us/samus.ssm",
            "/audio/us/kirby.ssm",   "/audio/us/peach.ssm",
        };
        int f;
        u64 overflow_mask;

        alarm(10);
        for (f = 0; f < 6; f++) {
            HSD_SynthSFXLoad(fillers[f], 2, NULL, 0);
        }
        HSD_SynthSFXWaitForLoadCompletion(noop_poll);

        overflow_mask = lbAudioAx_80026E84((CharacterKind) 5) | /* Bowser */
                        lbAudioAx_80026E84((CharacterKind) 1) | /* DK */
                        lbAudioAx_80026EBC((StKind) 31);        /* Battlefield */
        lbAudioAx_80026F2C(0xC);
        lbAudioAx_8002702C(0xC, overflow_mask);
        lbAudioAx_80027168();
        lbAudioAx_80027648();
        alarm(0);

        CHECK(HSD_SynthSFXGetPendingLoadCount() == 0);
        printf("  forced Bank 2 overflow via fn_80026C04 retired cleanly!\n");

        /* Confirm subsequent normal Bank 2 reload recovers cleanly after overflow. */
        g_phase = "disc-bank2-post-overflow-recovery";
        alarm(10);
        lbAudioAx_80023B24(0x13880); /* dk.ssm (slot 8): unloads Bank 2 & loads DK */
        lbAudioAx_80026F2C(0xC);
        lbAudioAx_8002702C(0xC, lbAudioAx_80026E84((CharacterKind) 8) |
                                    lbAudioAx_80026EBC((StKind) 31));
        lbAudioAx_80027168();
        lbAudioAx_80027648();
        alarm(0);
        CHECK(HSD_SynthSFXGetPendingLoadCount() == 0);
        printf("  post-overflow recovery load succeeded cleanly!\n");
    }

    printf("sfx_defrag_test (disc): %s\n", g_fails ? "FAILED" : "ALL PASSED");
    return g_fails != 0;
}

int main(int argc, char** argv)
{
    signal(SIGALRM, on_watchdog);
    if (argc >= 2) {
        return run_disc_tests(argv[1]);
    }
    return run_synthetic_tests();
}
