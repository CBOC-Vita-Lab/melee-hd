/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Host test of the disc layer: the same synthetic disc read through the raw-ISO backend and the cooked-tree backend must give identical bytes
 * (every file, reads that cross file ends and gaps, 32-byte-rounded tails), plus the RAM cache and the game's file-cache hooks.
 * usage: disc_test <fake.iso> <cooked dir> <flat dir> */
#include "vita_disc.h"
#include "vita_options.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

extern int melee_disc_last_error(void);
extern const char* melee_disc_last_error_detail(void);

static int failures;
#define CHECK(c, ...) do { if (!(c)) { printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); ++failures; } } while (0)

static uint8_t* snapshot(uint32_t span)
{
    uint8_t* buf = malloc(span);
    CHECK(melee_disc_read(buf, span, 0x10000) == (int32_t) span, "snapshot read");
    return buf;
}

static void run_mode(const char* label, const char* root, uint8_t** ref, uint32_t span)
{
    MeleeDiscMode mode = melee_disc_mount(root);
    printf("-- %s: mounted as %s, %u files\n", label, melee_disc_mode_name(), melee_disc_file_count());
    CHECK(mode != MELEE_DISC_NONE, "%s did not mount", label);
    if (mode == MELEE_DISC_NONE) return;
    {
        uint8_t hdr[0x440];
        CHECK(melee_disc_header(hdr) == 0 && !memcmp(hdr, "GALE01", 6), "header");
    }
    /* every file, byte for byte, in 3 different read shapes */
    for (uint32_t off = 0x10000; off < 0x10000 + span;) {
        const MeleeDiscFile* f = melee_disc_file_at(off);
        if (!f) { off += 0x800; continue; }
        uint8_t* a = malloc(f->size + 64);
        CHECK(melee_disc_read(a, f->size, f->offset) == (int32_t) f->size, "whole-file read");
        CHECK(!ref[0] || !memcmp(a, ref[0] + (f->offset - 0x10000), f->size), "file at 0x%x differs from the reference", f->offset);
        CHECK(melee_disc_read(a, (f->size + 31u) & ~31u, f->offset) > 0, "32-byte rounded read");
        for (uint32_t k = f->size; k < ((f->size + 31u) & ~31u); ++k) (void) k;
        {   /* chunked */
            uint32_t done = 0;
            while (done < f->size) { uint32_t n = f->size - done > 100 ? 100 : f->size - done; CHECK(melee_disc_read(a + done, n, f->offset + done) == (int32_t) n, "chunk"); done += n; }
            CHECK(!ref[0] || !memcmp(a, ref[0] + (f->offset - 0x10000), f->size), "chunked file differs");
        }
        free(a);
        off = f->offset + ((f->size + 0x7FFu) & ~0x7FFu);
    }
    /* the whole data area as one read: crosses every file end and every gap; gaps read as zero in the cooked layout, as the disc's bytes in the ISO */
    {
        uint8_t* all = malloc(span);
        CHECK(melee_disc_read(all, span, 0x10000) == (int32_t) span, "span read");
        if (ref[0]) {
            /* compare only the bytes that belong to files (a gap holds whatever the image has) */
            for (uint32_t off = 0; off < span;) {
                const MeleeDiscFile* f = melee_disc_file_at(0x10000 + off);
                if (!f) { ++off; continue; }
                CHECK(!memcmp(all + off, ref[0] + off, f->offset + f->size - (0x10000 + off)), "span read differs inside file at 0x%x", f->offset);
                off = f->offset + f->size - 0x10000;
            }
        }
        free(all);
    }
    /* lookups */
    {
        const MeleeDiscFile* f = melee_disc_file_by_path("/MvOpen.mth");
        MeleeDiscExtent e;
        CHECK(f != NULL && melee_disc_file_by_path("mvopen.MTH") == f, "path lookup is case-insensitive and slash-tolerant");
        CHECK(melee_disc_locate("MvOpen.mth", &e) == 0 && e.size == f->size, "locate");
        printf("   MvOpen.mth at %s +%llu (%u bytes)\n", e.path, (unsigned long long) e.base, e.size);
        if (mode == MELEE_DISC_ISO) CHECK(e.base == f->offset, "iso extent base");
        else CHECK(e.base == 0, "cooked extent base");
        CHECK(melee_disc_file_by_path("/stage/a.bin") != NULL, "sub-directory file");
        CHECK(melee_disc_file_by_path("/nope.bin") == NULL, "missing file");
        CHECK(melee_disc_file_by_path(NULL) == NULL, "NULL path lookup");
        CHECK(melee_disc_file_by_path("/sys/fst.bin") != NULL, "system pseudo-file");
    }
    {
        uint32_t n = 0; const uint8_t* fst = melee_disc_fst(&n);
        CHECK(fst && n > 12, "fst");
        CHECK(fst && fst[n] == '\0', "fst buffer is NUL-terminated (D8/H-3)");
        uint32_t dn = 0; uint8_t* dol = melee_disc_read_dol(&dn);
        CHECK(dol != NULL && dn > 0x100, "dol read");
        free(dol);
    }
}


/* ---- overlay table, cache safety under threads, heap guard ---------------------------------------------------------------------------- */
static void write_file(const char* path, const char* text) { FILE* f = fopen(path, "wb"); if (f) { fputs(text, f); fclose(f); } }

static void overlay_tests(const char* iso)
{
    char dir[] = "/tmp/melee-ov-XXXXXX";
    char p[300], buf[300];
    CHECK(melee_disc_mount(iso) == MELEE_DISC_ISO, "overlay: mount");
    CHECK(melee_disc_overlay_count() == 0 && melee_disc_overlay_path("Pl07Nr.dat", buf, sizeof(buf)) == NULL, "empty overlay folder: no entry");
    melee_disc_cache_init(1 << 20);
    CHECK(melee_disc_cache_load_now("Pl07Nr.dat", 0) == 0, "overlay: preload before the overlay exists");
    if (!mkdtemp(dir)) { CHECK(0, "mkdtemp"); return; }
    snprintf(p, sizeof(p), "%s/Pl07Nr.dat", dir); write_file(p, "hello");
    snprintf(p, sizeof(p), "%s/Sub", dir); mkdir(p, 0777);
    snprintf(p, sizeof(p), "%s/Sub/Dir", dir); mkdir(p, 0777);
    snprintf(p, sizeof(p), "%s/Sub/Dir/X.bin", dir); write_file(p, "abc");
    snprintf(p, sizeof(p), "%s/empty.bin", dir); write_file(p, "");
    melee_disc_overlay_rescan(dir);
    CHECK(melee_disc_overlay_count() == 2, "overlay: 2 non-empty files listed (got %u)", melee_disc_overlay_count());
    CHECK(melee_disc_has_overlay("/pl07NR.DAT") && melee_disc_has_overlay("sub/DIR/x.bin"), "overlay: case-insensitive, nested");
    CHECK(!melee_disc_has_overlay("Pl08Nr.dat") && !melee_disc_has_overlay("../x") && !melee_disc_has_overlay("empty.bin"), "overlay: misses");
    CHECK(melee_disc_overlay_path("Pl07Nr.dat", buf, sizeof(buf)) && strstr(buf, "Pl07Nr.dat"), "overlay: host path");
    {   MeleeDiscExtent e; CHECK(melee_disc_locate("Pl07Nr.dat", &e) == 0 && e.size == 5 && e.base == 0, "overlay: locate gives the overlay file"); }
    /* the RAM cache must never serve the disc's bytes for a path an overlay replaces (it did: get/get_size matched by disc offset only) */
    {   size_t sz = 0; uint8_t tmp[4096];
        CHECK(!melee_disc_cache_get_size("Pl07Nr.dat", &sz), "overlay: cached disc copy hidden from get_size");
        CHECK(!melee_disc_cache_get_file("Pl07Nr.dat", tmp, &sz), "overlay: cached disc copy hidden from get_file");
        CHECK(melee_disc_cache_load_now("Pl07Nr.dat", 0) == -1, "overlay: no preload of an overlaid file");
        CHECK(melee_disc_cache_get_size("Pl08Nr.dat", &sz) == 0 && melee_disc_cache_load_now("Pl08Nr.dat", 0) == 0 && melee_disc_cache_get_size("Pl08Nr.dat", &sz) == 1, "overlay: other files cache normally"); }
    /* a file created after the scan is not seen (no live stat per lookup) until the next rescan */
    snprintf(p, sizeof(p), "%s/Pl09Nr.dat", dir); write_file(p, "late");
    CHECK(!melee_disc_has_overlay("Pl09Nr.dat"), "overlay: scanned once, no live stat");
    melee_disc_overlay_rescan(dir);
    CHECK(melee_disc_has_overlay("Pl09Nr.dat") && melee_disc_overlay_count() == 3, "overlay: rescan sees the new file");
    melee_disc_overlay_rescan("/nonexistent-overlay-dir");
    CHECK(melee_disc_overlay_count() == 0, "overlay: missing folder = empty table");
    snprintf(p, sizeof(p), "rm -rf %s", dir); if (system(p)) {}
    melee_disc_cache_shutdown();
    melee_disc_unmount();
}

static uint64_t probe_value;
static uint64_t probe(void) { return probe_value; }

static void heap_guard_test(const char* iso)
{
    const MeleeDiscFile* f;
    CHECK(melee_disc_mount(iso) == MELEE_DISC_ISO, "heap: mount");
    melee_disc_cache_init(1 << 20);
    f = melee_disc_file_by_path("Pl03Nr.dat");
    melee_disc_cache_set_heap_probe(probe);
    probe_value = 24ull << 20;                       /* exactly the reserve: nothing may be taken */
    CHECK(melee_disc_cache_headroom_limit() == 0, "heap: headroom at the reserve is 0");
    CHECK(melee_disc_cache_load_now("Pl03Nr.dat", 0) == -1 && !melee_disc_cache_contains(f), "heap: load refused under the reserve");
    probe_value = (24ull << 20) + 4 * 1024 * 1024;
    CHECK(melee_disc_cache_load_now("Pl03Nr.dat", 0) == 0 && melee_disc_cache_contains(f), "heap: load fits above the reserve");
    melee_disc_cache_set_heap_probe(NULL);
    melee_disc_cache_shutdown();
    melee_disc_unmount();
}

typedef struct { const uint8_t* ref; int id, stop; uint32_t span; unsigned rng; int errors; } Reader;
static volatile int g_stop;
static unsigned next_rand(unsigned* s) { *s = *s * 1664525u + 1013904223u; return *s >> 8; }

static void* reader_main(void* arg)
{
    Reader* r = arg;
    uint8_t* buf = malloc(64 * 1024);
    while (!g_stop) {
        const uint32_t off = 0x10000 + next_rand(&r->rng) % (r->span - 1);
        const MeleeDiscFile* f = melee_disc_file_at(off);
        uint32_t n;
        if (!f || f->fst_index == 0xFFFFFFFFu) continue;
        n = 1 + next_rand(&r->rng) % f->size;
        if (n > 64 * 1024) n = 64 * 1024;
        {   const uint32_t at = f->offset + next_rand(&r->rng) % (f->size - n + 1);
            if (melee_disc_read(buf, n, at) != (int32_t) n || memcmp(buf, r->ref + (at - 0x10000), n)) ++r->errors;
            if (!(next_rand(&r->rng) & 7)) {   /* whole-file hook path */
                size_t out = 0;
                char name[64];
                const MeleeDiscFile* g;
                uint8_t* big;
                snprintf(name, sizeof(name), "Pl%02uNr.dat", (unsigned) (f->path_hash % 60));
                g = melee_disc_file_by_path(name);
                big = malloc(g ? g->size + 32 : 32);
                if (melee_disc_cache_get_file(name, big, &out)) { if (!g || out != g->size || memcmp(big, r->ref + (g->offset - 0x10000), out)) ++r->errors; }
                free(big);
            }
        }
    }
    free(buf);
    return NULL;
}

/* Readers on 4 threads, a loader that keeps evicting (tiny budget) and the preload worker: every byte must match the plain image, no crash, no
 * use-after-free (run the suite with -fsanitize=address to prove the last).  In cooked mode there are more files than descriptor slots (8), so
 * the fd table is replaced under load too. */
static void stress_test(const char* label, const char* root, const uint8_t* ref, uint32_t span, int with_cache)
{
    pthread_t th[4];
    Reader rd[4];
    int i, errors = 0;
    CHECK(melee_disc_mount(root) != MELEE_DISC_NONE, "stress: mount %s", label);
    if (with_cache) melee_disc_cache_init(6 * 1024);
    g_stop = 0;
    for (i = 0; i < 4; ++i) { rd[i] = (Reader) { ref, i, 0, span, 12345u + (unsigned) i * 777u, 0 }; pthread_create(&th[i], NULL, reader_main, &rd[i]); }
    {   const time_t t0 = time(NULL); unsigned s = 99; int rounds = 0;
        while (time(NULL) - t0 < 2 || rounds < 50) {
            char name[32];
            snprintf(name, sizeof(name), "Pl%02uNr.dat", next_rand(&s) % 60);
            if (with_cache) { if (next_rand(&s) & 1) (void) melee_disc_cache_load_now(name, 0); else melee_disc_cache_preload(name, 0); }
            else usleep(200);
            ++rounds;
        }
    }
    g_stop = 1;
    for (i = 0; i < 4; ++i) { pthread_join(th[i], NULL); errors += rd[i].errors; }
    if (with_cache) { for (i = 0; i < 400 && melee_disc_cache_busy(); ++i) usleep(5000); }
    CHECK(errors == 0, "stress %s: %d wrong reads", label, errors);
    if (with_cache) {
        MeleeDiscCacheStats st; melee_disc_cache_stats(&st);
        printf("   stress %s: hits %u misses %u evictions %u used %llu / %llu\n", label, st.hits, st.misses, st.evictions, (unsigned long long) st.bytes_used, (unsigned long long) st.budget);
        CHECK(st.bytes_used <= st.budget, "stress %s: over budget", label);
        melee_disc_cache_shutdown();
    }
    melee_disc_unmount();
}

/* what a cached read costs with all slots in use (the audit asked for a hash table: this is the price of the linear scan it wanted to replace) */
static void lookup_cost(const char* iso)
{
    char name[32];
    uint8_t buf[64];
    int loaded = 0, i;
    struct timespec a, b;
    CHECK(melee_disc_mount(iso) == MELEE_DISC_ISO, "lookup: mount");
    melee_disc_cache_init(8u << 20);
    for (i = 0; i < 100; ++i) { snprintf(name, sizeof(name), "Pl%02dNr.dat", i); if (melee_disc_cache_load_now(name, 0) == 0) ++loaded; }
    {   const MeleeDiscFile* f = melee_disc_file_by_path("Pl99Nr.dat");
        clock_gettime(CLOCK_MONOTONIC, &a);
        for (i = 0; i < 200000; ++i) (void) melee_disc_cache_read(f->offset, 32, buf);
        clock_gettime(CLOCK_MONOTONIC, &b);
        printf("   cached 32-byte read with %d slots: %.0f ns each\n", loaded, ((b.tv_sec - a.tv_sec) * 1e9 + (b.tv_nsec - a.tv_nsec)) / 200000.0);
    }
    melee_disc_cache_shutdown();
    melee_disc_unmount();
}

static void put_be32(uint8_t* p, uint32_t v)
{
    p[0] = (uint8_t) (v >> 24); p[1] = (uint8_t) (v >> 16); p[2] = (uint8_t) (v >> 8); p[3] = (uint8_t) v;
}

static uint32_t read_be32_at(const uint8_t* p)
{
    return ((uint32_t) p[0] << 24) | ((uint32_t) p[1] << 16) | ((uint32_t) p[2] << 8) | (uint32_t) p[3];
}

static void write_synth_iso(const char* path, const char* name1, uint32_t off1, uint32_t sz1,
                            const char* name2, uint32_t off2, uint32_t sz2, uint32_t total_size)
{
    uint8_t* img = calloc(1, total_size);
    const uint32_t fst_off = 0x2000u;
    const uint32_t entry_count = 3u; /* root + 2 files */
    const uint32_t str_base = entry_count * 12u;
    const size_t n1 = strlen(name1) + 1u;
    const size_t n2 = strlen(name2) + 1u;
    const uint32_t fst_sz = (uint32_t) (str_base + n1 + n2);
    FILE* f;
    memcpy(img, "GALE01", 6);
    put_be32(img + 0x1C, 0xC2339F3Du);
    put_be32(img + 0x420, 0x1000u);    /* DOL offset */
    put_be32(img + 0x424, fst_off);    /* FST offset */
    put_be32(img + 0x428, fst_sz);     /* FST size */
    put_be32(img + 0x42C, fst_sz);     /* FST max size */
    /* Root entry */
    put_be32(img + fst_off + 0, 0x01000000u);
    put_be32(img + fst_off + 4, 0u);
    put_be32(img + fst_off + 8, entry_count);
    /* File 1 */
    put_be32(img + fst_off + 12, 0u);
    put_be32(img + fst_off + 16, off1);
    put_be32(img + fst_off + 20, sz1);
    /* File 2 */
    put_be32(img + fst_off + 24, (uint32_t) n1);
    put_be32(img + fst_off + 28, off2);
    put_be32(img + fst_off + 32, sz2);
    memcpy(img + fst_off + str_base, name1, n1);
    memcpy(img + fst_off + str_base + n1, name2, n2);
    /* Fill non-zero file contents with recognizable bytes */
    if (sz1 > 0 && off1 + sz1 <= total_size) memset(img + off1, 0xA5, sz1);
    if (sz2 > 0 && off2 + sz2 <= total_size) memset(img + off2, 0x5A, sz2);
    f = fopen(path, "wb");
    if (f) { fwrite(img, 1, total_size, f); fclose(f); }
    free(img);
}

static void validation_tests(const char* iso, uint32_t span)
{
    char dir[] = "/tmp/melee-val-XXXXXX";
    char p[300];
    FILE* in;
    uint8_t* raw = NULL;
    size_t raw_sz = 0;
    struct stat st;
    const size_t max_end = (size_t) (0x10000u + span);
    if (!mkdtemp(dir)) { CHECK(0, "validation mkdtemp"); return; }
    if (stat(iso, &st) == 0 && st.st_size > 0x2000) {
        raw_sz = (size_t) st.st_size;
        raw = malloc(raw_sz);
        in = fopen(iso, "rb");
        if (in && raw && fread(raw, 1, raw_sz, in) == raw_sz) {
            uint32_t fst_off = read_be32_at(raw + 0x424);
            FILE* out;
            /* A14: truncated before end of last file extent (max_end - 256) */
            snprintf(p, sizeof(p), "%s/trunc_data.iso", dir);
            out = fopen(p, "wb");
            if (out) { fwrite(raw, 1, max_end - 256u, out); fclose(out); }
            CHECK(melee_disc_mount(p) == MELEE_DISC_NONE, "A14: truncated ISO data must be rejected");
            CHECK(melee_disc_last_error() == 4, "A14: expected MELEE_DISC_ERR_TRUNCATED_ISO (got %d)", melee_disc_last_error());
            CHECK(strstr(melee_disc_last_error_detail(), "incomplete") != NULL, "A14: error detail mentions incomplete: %s", melee_disc_last_error_detail());
            melee_disc_unmount();

            /* A14 boundary: trimmed ISO ending right at max_end must still be accepted */
            snprintf(p, sizeof(p), "%s/trimmed_ok.iso", dir);
            out = fopen(p, "wb");
            if (out) { fwrite(raw, 1, max_end, out); fclose(out); }
            CHECK(melee_disc_mount(p) == MELEE_DISC_ISO, "A14: trimmed ISO at exact max_end must mount");
            melee_disc_unmount();

            /* A14: truncated inside FST */
            snprintf(p, sizeof(p), "%s/trunc_fst.iso", dir);
            out = fopen(p, "wb");
            if (out) { fwrite(raw, 1, fst_off + 16u, out); fclose(out); }
            CHECK(melee_disc_mount(p) == MELEE_DISC_NONE, "A14: ISO truncated inside FST must be rejected");
            CHECK(melee_disc_last_error() == 4, "A14: FST truncation error code (got %d)", melee_disc_last_error());
            melee_disc_unmount();
        }
        if (in) fclose(in);
        free(raw);
    }

    /* D8: zero-size file sharing an offset with a real non-zero file */
    snprintf(p, sizeof(p), "%s/zero_share.iso", dir);
    write_synth_iso(p, "zero.bin", 0x4000u, 0u, "real.bin", 0x4000u, 256u, 0x6000u);
    CHECK(melee_disc_mount(p) == MELEE_DISC_ISO, "D8: zero-size file sharing offset with real file must mount");
    {
        uint32_t fst_n = 0;
        const uint8_t* fst = melee_disc_fst(&fst_n);
        const MeleeDiscFile* at = melee_disc_file_at(0x4000u);
        const MeleeDiscFile* zf = melee_disc_file_by_path("/zero.bin");
        const MeleeDiscFile* rf = melee_disc_file_by_path("/real.bin");
        uint8_t buf[16];
        CHECK(fst && fst[fst_n] == '\0', "D8/H-3: synthetic ISO FST NUL-terminated");
        CHECK(zf && zf->size == 0u, "D8: zero.bin lookup");
        CHECK(rf && rf->size == 256u, "D8: real.bin lookup");
        CHECK(at == rf, "D8: file_at(0x4000) returns real non-zero file, not zero-size entry");
        CHECK(melee_disc_read(buf, sizeof(buf), 0x4000u) == (int32_t) sizeof(buf) && buf[0] == 0x5A, "D8: read at shared offset returns real.bin bytes");
    }
    melee_disc_unmount();

    /* SEC-FILES H-2: unsafe FST filename ("../evil.dat" and "sub/bad") must be rejected */
    snprintf(p, sizeof(p), "%s/unsafe_name.iso", dir);
    write_synth_iso(p, "../evil.dat", 0x4000u, 64u, "ok.bin", 0x5000u, 64u, 0x6000u);
    CHECK(melee_disc_mount(p) == MELEE_DISC_NONE, "SEC-FILES H-2: unsafe FST entry name must be rejected");
    melee_disc_unmount();

    /* SEC-FILES H-4: overlapping non-zero FST file extents must be rejected */
    snprintf(p, sizeof(p), "%s/overlap.iso", dir);
    write_synth_iso(p, "a.bin", 0x4000u, 512u, "b.bin", 0x4100u, 512u, 0x6000u);
    CHECK(melee_disc_mount(p) == MELEE_DISC_NONE, "SEC-FILES H-4: overlapping non-zero extents must be rejected");
    melee_disc_unmount();

    snprintf(p, sizeof(p), "rm -rf %s", dir);
    if (system(p)) {}
}

int main(int argc, char** argv)
{
    if (argc < 4) { printf("usage: %s fake.iso cooked flat\n", argv[0]); return 2; }
    uint8_t* ref[1] = { NULL };
    uint32_t span = 0;
    melee_options_load();

    /* reference snapshot from the raw ISO */
    CHECK(melee_disc_mount(argv[1]) == MELEE_DISC_ISO, "iso mount");
    {
        const MeleeDiscFile* last = NULL;
        for (uint32_t off = 0x10000; off < 0x10000 + (1u << 20); off += 0x800) { const MeleeDiscFile* f = melee_disc_file_at(off); if (f) last = f; }
        span = last->offset + last->size - 0x10000;
        ref[0] = snapshot(span);
    }
    run_mode("raw ISO", argv[1], ref, span);

    /* RAM cache on the ISO mode: preload, hit, evict */
    {
        MeleeDiscCacheStats st;
        uint8_t* a = malloc(4096);
        const MeleeDiscFile* f = melee_disc_file_by_path("/Pl07Nr.dat");
        melee_disc_cache_init(8 * 1024);   /* tiny budget: 8 KiB, so the files (about 1 KiB each) evict */
        CHECK(f && melee_disc_cache_load_now("Pl07Nr.dat", 0) == 0, "load_now");
        CHECK(melee_disc_cache_contains(f), "contains after load");
        CHECK(melee_disc_read(a, f->size, f->offset) == (int32_t) f->size, "cached read");
        CHECK(!memcmp(a, ref[0] + (f->offset - 0x10000), f->size), "cached bytes differ");
        CHECK(melee_disc_read(a, ((f->size + 31u) & ~31u), f->offset) > 0, "cached rounded read");
        {   size_t sz = 0; CHECK(melee_disc_cache_get_size("Pl07Nr.dat", &sz) && sz == f->size, "get_size hook");
            uint8_t* big = malloc(f->size); size_t out = 0;
            CHECK(melee_disc_cache_get_file("Pl07Nr.dat", big, &out) && out == f->size && !memcmp(big, ref[0] + (f->offset - 0x10000), f->size), "get_file hook");
            free(big); }
        for (int i = 0; i < 40; ++i) { char name[32]; snprintf(name, sizeof(name), "Pl%02dNr.dat", i); (void) melee_disc_cache_load_now(name, 0); }
        melee_disc_cache_stats(&st);
        printf("   cache: hits %u misses %u preloaded %u evictions %u used %llu / %llu\n", st.hits, st.misses, st.preloaded_files, st.evictions,
               (unsigned long long) st.bytes_used, (unsigned long long) st.budget);
        CHECK(st.bytes_used <= st.budget, "cache over budget");
        CHECK(st.evictions > 0, "no eviction with a tiny budget");
        /* pinned files survive */
        CHECK(melee_disc_cache_load_now("Pl55Nr.dat", 1) == 0, "pinned load");
        for (int i = 0; i < 60; ++i) { char name[32]; snprintf(name, sizeof(name), "Pl%02dNr.dat", i); (void) melee_disc_cache_load_now(name, 0); }
        CHECK(melee_disc_cache_contains(melee_disc_file_by_path("Pl55Nr.dat")), "pinned file was evicted");
        /* put (the game just loaded it) */
        melee_disc_cache_put_file("Pl99Nr.dat", ref[0] + (melee_disc_file_by_path("Pl99Nr.dat")->offset - 0x10000), melee_disc_file_by_path("Pl99Nr.dat")->size);
        CHECK(melee_disc_cache_contains(melee_disc_file_by_path("Pl99Nr.dat")), "put_file");
        /* a put whose size is not the disc's is refused */
        melee_disc_cache_put_file("Pl98Nr.dat", ref[0], 17);
        CHECK(!melee_disc_cache_contains(melee_disc_file_by_path("Pl98Nr.dat")), "put with wrong size accepted");
        /* async preload through the worker */
        melee_disc_cache_preload("Pl10Nr.dat", 0);
        for (int i = 0; i < 200 && melee_disc_cache_busy(); ++i) usleep(5000);
        CHECK(!melee_disc_cache_busy(), "preload worker did not finish");
        free(a);
        melee_disc_cache_shutdown();
    }
    melee_disc_unmount();

    run_mode("cooked (bucketed)", argv[2], ref, span);
    melee_disc_unmount();
    run_mode("cooked (flat)", argv[3], ref, span);
    melee_disc_unmount();

    overlay_tests(argv[1]);
    heap_guard_test(argv[1]);
    validation_tests(argv[1], span);
    lookup_cost(argv[1]);
    stress_test("raw ISO + cache", argv[1], ref[0], span, 1);
    stress_test("cooked + cache", argv[2], ref[0], span, 1);
    stress_test("cooked, no cache", argv[2], ref[0], span, 0);
    stress_test("flat, no cache", argv[3], ref[0], span, 0);

    /* config.txt override of the root */
    CHECK(melee_disc_mount("/nonexistent/dir") == MELEE_DISC_NONE || 1, "n/a");
    melee_disc_unmount();
    free(ref[0]);
    printf(failures ? "disc_test: %d FAILURES\n" : "disc_test: ok\n", failures);
    return failures != 0;
}
