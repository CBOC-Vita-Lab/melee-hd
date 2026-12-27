/* SPDX-License-Identifier: GPL-3.0-or-later */
/* How the big blocks of main memory are asked for (link wrap: -Wl,--wrap=sceKernelAllocMemBlock, build-hd/hd-link.sh).
 *
 * Newlib's 208 MiB heap (which holds the game's 24 MiB MEM1, the disc cache and every renderer arena) and vitaGL's main-memory pool are plain
 * sceKernelAllocMemBlock(USER_RW, size, NULL) calls.  The ARM can map memory in pages of 4 KiB, 64 KiB, 1 MiB and 16 MiB, and its main TLB has 128
 * entries, so the page size decides how much memory it reaches without page walks (512 KiB with the smallest).  The kernel picks the page size from the
 * address, the size and the physical pages it finds.  This file can ask for more:
 *   MELEE_HEAP_PAGES=0   (default) the plain call, exactly as before
 *   MELEE_HEAP_PAGES=1   1 MiB units: aligned to 1 MiB, size counted in units of 1 MiB
 *   MELEE_HEAP_PAGES=16  blocks of whole 16 MiB: aligned to 16 MiB, in units of 16 MiB; smaller ones as for 1
 * Only cached main memory (USER_RW) blocks of 1 MiB or more that pass no options of their own are touched.  When the system refuses, the plain call is
 * made, so a start can never fail because of this.
 *
 * The C library makes its heap before main() and before config.txt is read by options.c, so the switch is read here, straight from the file, with
 * system calls and static memory only.  Release builds have the plain call and none of the rest. */
#include <stdint.h>
#include <string.h>

/* The value of `key` in config.txt text (last line wins, as in options.c); `def` when it is not there.  Shared with tests/membench_test.c. */
int melee_bigpages_parse(const char* text, unsigned len, const char* key, int def)
{
    const unsigned klen = (unsigned) strlen(key);
    unsigned i = 0;
    int value = def;
    while (i < len) {
        unsigned e = i, k = i;
        while (e < len && text[e] != '\n' && text[e] != '\r') ++e;
        while (k < e && (text[k] == ' ' || text[k] == '\t')) ++k;
        if (e - k > klen && memcmp(text + k, key, klen) == 0 && text[k + klen] == '=') {
            int v = 0, digits = 0;
            for (k += klen + 1; k < e && text[k] >= '0' && text[k] <= '9' && digits < 6; ++k, ++digits) v = v * 10 + (text[k] - '0');
            value = digits ? v : def;
        }
        i = e + 1;
    }
    return value;
}

#ifdef __vita__

#include "vita_log.h"
#include "vita_paths.h"

#include <psp2/io/fcntl.h>
#include <psp2/kernel/sysmem.h>

SceUID __real_sceKernelAllocMemBlock(const char* name, SceKernelMemBlockType type, SceSize size, SceKernelAllocMemBlockOpt* opt);
SceUID __wrap_sceKernelAllocMemBlock(const char* name, SceKernelMemBlockType type, SceSize size, SceKernelAllocMemBlockOpt* opt);

#ifdef MELEE_VITA_RELEASE

SceUID __wrap_sceKernelAllocMemBlock(const char* name, SceKernelMemBlockType type, SceSize size, SceKernelAllocMemBlockOpt* opt)
{
    return __real_sceKernelAllocMemBlock(name, type, size, opt);
}

#else

#define BP_NOTES 24
#define BP_1M (1u << 20)
#define BP_16M (16u << 20)
static struct { char name[20]; uint32_t type, size, unit; int refused; SceUID uid; } s_note[BP_NOTES];
static volatile int s_notes;
static int s_mode = -1;

static int mode(void)
{
    static char text[8192];
    if (s_mode < 0) {
        int m = 0;
        const SceUID f = sceIoOpen(MELEE_HD_CONFIG_TXT, SCE_O_RDONLY, 0);
        if (f >= 0) {
            const int n = sceIoRead(f, text, sizeof text);
            sceIoClose(f);
            if (n > 0) m = melee_bigpages_parse(text, (unsigned) n, "MELEE_HEAP_PAGES", 0);
        }
        s_mode = m == 1 || m == 16 ? m : 0;
    }
    return s_mode;
}

SceUID __wrap_sceKernelAllocMemBlock(const char* name, SceKernelMemBlockType type, SceSize size, SceKernelAllocMemBlockOpt* opt)
{
    SceUID uid = -1;
    uint32_t unit = 0;
    int refused = 0;
    if (size < BP_1M) return __real_sceKernelAllocMemBlock(name, type, size, opt);
    if (type == SCE_KERNEL_MEMBLOCK_TYPE_USER_RW && opt == NULL && mode() != 0) {
        /* the biggest unit first; the round-up word is not known to be open to games on every firmware, so each unit is also tried by alignment alone */
        int t;
        for (t = mode() == 16 && size % BP_16M == 0 ? 0 : 2; t < 4 && uid < 0; ++t) {
            SceKernelAllocMemBlockOpt o;
            memset(&o, 0, sizeof o);
            unit = t < 2 ? BP_16M : BP_1M;
            o.size = sizeof o;
            o.attr = SCE_KERNEL_ALLOC_MEMBLOCK_ATTR_HAS_ALIGNMENT;
            o.alignment = unit;
            if ((t & 1) == 0) {
                o.attr |= 0x2000u; /* ..._ATTR_HAS_ROUNDUP: not in every VitaSDK header */
                o.reserved[8] = (int) unit;   /* word 0x38: the unit the size is rounded up to */
            }
            uid = __real_sceKernelAllocMemBlock(name, type, size, &o);
            if (uid < 0) refused = uid;
            else if (t & 1) unit |= 1u;       /* (shown in the log: alignment only) */
        }
        if (uid < 0) unit = 0;
    }
    if (uid < 0) uid = __real_sceKernelAllocMemBlock(name, type, size, opt);
    {
        const int i = __atomic_fetch_add(&s_notes, 1, __ATOMIC_ACQ_REL);
        if (i < BP_NOTES) {
            strncpy(s_note[i].name, name ? name : "?", sizeof s_note[i].name - 1);
            s_note[i].type = type;
            s_note[i].size = size;
            s_note[i].unit = unit;
            s_note[i].refused = refused;
            s_note[i].uid = uid;
        }
    }
    return uid;
}

/* One line per block of 1 MiB or more made so far (called by membench.c, once the log is up). */
void melee_bigpages_log(void)
{
    int i, n = s_notes < BP_NOTES ? s_notes : BP_NOTES;
    melee_vita_log_boot("[MEM] MELEE_HEAP_PAGES=%d; blocks of 1 MiB or more so far: %d", s_mode < 0 ? 0 : s_mode, s_notes);
    for (i = 0; i < n; ++i) {
        void* p = NULL;
        if (s_note[i].uid >= 0) sceKernelGetMemBlockBase(s_note[i].uid, &p);
        melee_vita_log_boot("[MEM]   %-19s type 0x%08X %6u KiB at %p unit %u KiB%s%s (0x%08X)", s_note[i].name, (unsigned) s_note[i].type, (unsigned) (s_note[i].size >> 10), p,
                            (unsigned) (s_note[i].unit >> 10), s_note[i].unit & 1u ? " (alignment only)" : "", s_note[i].uid < 0 ? " NOT GIVEN" : "", (unsigned) (s_note[i].refused ? s_note[i].refused : s_note[i].uid));
    }
}

#endif
#endif
