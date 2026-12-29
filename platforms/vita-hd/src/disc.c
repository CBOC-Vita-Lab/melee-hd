/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Disc layer: raw GALE01.iso or a cooked (extracted) tree behind one absolute-offset read.  New for Melee HD (design: docs/DISC.md);
 * the FST handling follows melee-Vita's dvd.c, the bucket-folder rule is Galaxy's (tools/cook/vita_layout.py, platform/src/dvd/dvd.cpp). */
#include "vita_disc.h"
#include "vita_paths.h"
#include "vita_io.h"
#include "vita_sync.h"
#include "vita_options.h"

#include <ctype.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <strings.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define ISO_EXPECTED_SIZE UINT64_C(1459978240)
#define FST_COUNT_MAX 65536u
#define BUCKET_MIN_FILES 64u   /* a directory with MORE files than this is bucketed (Galaxy kBucketMinFiles) */
#define BUCKET_FILES 32u       /* about this many files per bucket folder (Galaxy kBucketFiles) */
#define FD_CACHE 8
#define ISO_FD_SLOTS 4
#define DISC_IO_RETRIES 4
#define DISC_IO_RESUME_RETRIES 24
#define DISC_IO_RETRY_MS 25u
#define DISC_RESUME_WINDOW_US UINT64_C(10000000)
#define OVERLAY_MAX 2048u      /* overlay files listed at mount */
#define OVERLAY_DEPTH 6
#define OVERLAY_FD_CACHE 8
#define OVERLAY_DAT_WARN_BYTES (4u * 1024u * 1024u)
#define OVERLAY_MIN_XFER 32u   /* DVD_MIN_TRANSFER_SIZE: 32-byte rounded tail reads are zero-padded */
#define OVERLAY_MAX_FILE_SIZE 0x7FFFFFE0u /* keeps OSRoundUp32B(size) within signed 32-bit DVD sizes */
#define OVERLAY_HASH_BUF_BYTES (128u * 1024u)
#define OVERLAY_SKIP_LOG_CAP 8u

enum {
    MELEE_DISC_ERR_OK = 0,
    MELEE_DISC_ERR_NOT_FOUND = 1,
    MELEE_DISC_ERR_BAD_HEADER = 2,
    MELEE_DISC_ERR_BAD_FST = 3,
    MELEE_DISC_ERR_TRUNCATED_ISO = 4
};

#ifdef __vita__
#include <psp2/kernel/threadmgr.h>
#include "vita_log.h"
#endif

extern uint32_t melee_vita_resume_epoch(void) __attribute__((weak));

static uint32_t disc_resume_epoch(void)
{
    return melee_vita_resume_epoch != NULL ? melee_vita_resume_epoch() : 0u;
}

static void disc_sleep_ms(unsigned ms)
{
#ifdef __vita__
    sceKernelDelayThread((SceUInt) (ms * 1000u));
#else
    struct timespec ts;
    ts.tv_sec = (time_t) (ms / 1000u);
    ts.tv_nsec = (long) ((ms % 1000u) * 1000000u);
    nanosleep(&ts, NULL);
#endif
}

static MeleeDiscMode s_mode;
static char s_iso_path[200];
static char s_root[200];       /* cooked root (no trailing slash) */
static struct { mio_fd fd; uint32_t epoch; uint32_t refs; int retired; } s_iso_slots[ISO_FD_SLOTS];
static int s_iso_cur = -1;
static uint64_t s_iso_size;
static uint8_t s_header[0x440];
static uint8_t* s_fst;
static uint32_t s_fst_size, s_fst_count;
static MeleeDiscFile* s_files;     /* sorted by offset */
static char** s_paths;             /* parallel: cooked relative path of the bucketed layout */
static char** s_flat;              /* parallel: the flat (Dolphin "Extract Entire Disc") path, tried when the bucketed one is missing */
static char** s_disc_names;        /* parallel: the path inside the disc ("/MvOpen.mth") */
static uint32_t s_file_count;

static struct { int32_t file; mio_fd fd; uint32_t tick; uint32_t refs; uint32_t epoch; int retired; } s_fd[FD_CACHE];   /* refs: readers using fd right now (never evicted, never closed) */
static uint32_t s_fd_tick;
static uint32_t s_cooked_epoch;
static uint32_t s_iso_epoch;
static mt_mutex s_fd_lock;
static int s_lock_ready;
static atomic_ullong s_io_reads, s_io_bytes, s_io_us;     /* reads that went to the card / image (the RAM cache missed) */
static atomic_int s_fg_reads;                              /* active foreground reads: disc_cache worker yields SDIO while > 0 */
static atomic_uint s_last_seen_resume_epoch;

void melee_disc_fg_begin(void) { atomic_fetch_add_explicit(&s_fg_reads, 1, memory_order_acq_rel); }
void melee_disc_fg_end(void) { atomic_fetch_sub_explicit(&s_fg_reads, 1, memory_order_acq_rel); }
int melee_disc_fg_active(void) { return atomic_load_explicit(&s_fg_reads, memory_order_acquire) > 0; }
static atomic_ullong s_last_resume_us;
static int s_mount_err;
static char s_mount_detail[200];

static void set_mount_error(int err, const char* fmt, ...)
{
    va_list ap;
    s_mount_err = err;
    if (fmt != NULL) {
        va_start(ap, fmt);
        vsnprintf(s_mount_detail, sizeof(s_mount_detail), fmt, ap);
        va_end(ap);
    } else {
        s_mount_detail[0] = '\0';
    }
}

int melee_disc_last_error(void) { return s_mount_err; }
const char* melee_disc_last_error_detail(void) { return s_mount_detail; }

static int disc_recently_resumed(uint32_t epoch)
{
    uint32_t prev;
    uint64_t now, seen;
    if (epoch == 0u) return 0;
    now = mio_now_us();
    prev = atomic_load(&s_last_seen_resume_epoch);
    if (epoch > prev) {
        atomic_store(&s_last_seen_resume_epoch, epoch);
        atomic_store(&s_last_resume_us, now);
        return 1;
    }
    seen = atomic_load(&s_last_resume_us);
    return seen != 0u && now >= seen && (now - seen) < DISC_RESUME_WINDOW_US;
}

static unsigned retry_delay_ms(int attempt)
{
    if (attempt <= 1) return DISC_IO_RETRY_MS;
    if (attempt == 2) return 50u;
    if (attempt == 3) return 100u;
    if (attempt == 4) return 200u;
    return 400u;
}

/* Overlay / drop-in mod files, listed once: the key is the lower-case disc path (no leading slash). */
typedef struct {
    uint32_t hash;
    char* key;
    char* host;
    uint32_t size;
    uint8_t mod_class;
    uint8_t source_prio;
    uint8_t auto_mapped;
} OverlayFile;
static OverlayFile* s_ov;
static uint32_t s_ov_count;
static int s_mod_class = MELEE_MOD_NONE;
static uint32_t s_gameplay_mod_hash;
static int s_gameplay_mod_hash_ready;
static uint32_t s_ov_skip_logged;
static struct { int32_t ov; mio_fd fd; uint32_t tick; uint32_t refs; uint32_t epoch; int retired; } s_ov_fd[OVERLAY_FD_CACHE];
static uint32_t s_ov_fd_tick;
static uint32_t s_ov_epoch;
static int s_ov_fd_inited;
static void overlay_free(void);

static uint32_t be32(const uint8_t* p) { return ((uint32_t) p[0] << 24) | ((uint32_t) p[1] << 16) | ((uint32_t) p[2] << 8) | p[3]; }

static uint32_t fnv1a_lower(const char* s)
{
    uint32_t h = 2166136261u;
    for (; *s; ++s) h = (h ^ (uint32_t) (unsigned char) tolower((unsigned char) *s)) * 16777619u;
    return h;
}

static char* dupstr(const char* s) { size_t n = strlen(s) + 1; char* d = malloc(n); if (d) memcpy(d, s, n); return d; }

MeleeDiscMode melee_disc_mode(void) { return s_mode; }
const char* melee_disc_mode_name(void) { return s_mode == MELEE_DISC_ISO ? "iso" : s_mode == MELEE_DISC_COOKED ? "cooked" : "none"; }
uint32_t melee_disc_file_count(void) { return s_file_count; }

static int is_safe_fst_name(const char* name)
{
    const unsigned char* p;
    if (!name || name[0] == '\0') return 0;
    if (strcmp(name, ".") == 0 || strcmp(name, "..") == 0) return 0;
    for (p = (const unsigned char*) name; *p; ++p) {
        if (*p == '/' || *p == '\\' || *p == ':') return 0;
    }
    return 1;
}

static int file_cmp(const void* a, const void* b)
{
    const MeleeDiscFile* x = a; const MeleeDiscFile* y = b;
    if (x->offset != y->offset) return x->offset < y->offset ? -1 : 1;
    if (x->size != y->size) return x->size < y->size ? -1 : 1;
    return x->fst_index < y->fst_index ? -1 : x->fst_index > y->fst_index;
}

/* sorting keeps three string arrays parallel: sort an index permutation instead */
typedef struct { MeleeDiscFile f; char *p, *flat, *name; } Tmp;
static int tmp_cmp(const void* a, const void* b) { return file_cmp(&((const Tmp*) a)->f, &((const Tmp*) b)->f); }

static void free_tmp_entries(Tmp* tmp, uint32_t n)
{
    uint32_t i;
    if (!tmp) return;
    for (i = 0; i < n; ++i) {
        free(tmp[i].p);
        free(tmp[i].flat);
        free(tmp[i].name);
    }
    free(tmp);
}

static int build_tables(void)
{
    uint32_t i, strings, stack_n = 0;
    const int cooked = (s_mode == MELEE_DISC_COOKED);
    struct { uint32_t dir, end; size_t plen; } stack[64];
    uint32_t* dir_files = cooked ? calloc(s_fst_count, sizeof(uint32_t)) : NULL;
    char cur[256];
    Tmp* tmp = calloc(s_fst_count + 3u, sizeof(Tmp));
    uint32_t n = 0;
    uint64_t max_file_end = 0u;
    if ((cooked && !dir_files) || !tmp) { free(dir_files); free(tmp); return -1; }
    strings = s_fst_count * 12u;
    /* pass 1: files per directory (direct children) + nesting depth validation */
    stack[0].dir = 0; stack[0].end = s_fst_count; stack_n = 1;
    for (i = 1; i < s_fst_count; ++i) {
        const uint8_t* e = s_fst + i * 12u;
        while (stack_n > 1 && i >= stack[stack_n - 1].end) --stack_n;
        if (e[0]) {
            /* deeper than the stack: refuse the table (pushing nothing would file this folder's children under its parent) */
            if (stack_n >= 64) {
                set_mount_error(MELEE_DISC_ERR_BAD_FST, "disc file table nests folders too deeply");
                free(dir_files); free(tmp); return -1;
            }
            stack[stack_n].dir = i; stack[stack_n].end = be32(e + 8); ++stack_n;
        } else if (cooked) {
            ++dir_files[stack[stack_n - 1].dir];
        }
    }
    /* pass 2: paths */
    cur[0] = 0;
    stack[0].dir = 0; stack[0].end = s_fst_count; stack[0].plen = 0; stack_n = 1;
    for (i = 1; i < s_fst_count; ++i) {
        const uint8_t* e = s_fst + i * 12u;
        uint32_t name_off = ((uint32_t) e[1] << 16) | ((uint32_t) e[2] << 8) | e[3];
        const char* name;
        while (stack_n > 1 && i >= stack[stack_n - 1].end) --stack_n;
        cur[stack[stack_n - 1].plen] = 0;
        if (strings + name_off >= s_fst_size) {
            set_mount_error(MELEE_DISC_ERR_BAD_FST, "invalid file table name offset");
            free(dir_files); free_tmp_entries(tmp, n); return -1;
        }
        name = (const char*) s_fst + strings + name_off;
        if (!is_safe_fst_name(name)) {
            set_mount_error(MELEE_DISC_ERR_BAD_FST, "invalid file name in disc file table");
            free(dir_files); free_tmp_entries(tmp, n); return -1;
        }
        if (e[0]) {
            size_t pl = strlen(cur);
            if (stack_n >= 64 || pl + strlen(name) + 2 >= sizeof(cur)) {
                /* a folder path that does not fit: refuse the table rather than misplace the folder's files under its parent */
                set_mount_error(MELEE_DISC_ERR_BAD_FST, "disc file table has a folder path that is too deep or too long");
                free(dir_files); free_tmp_entries(tmp, n); return -1;
            }
            snprintf(cur + pl, sizeof(cur) - pl, "/%s", name);
            stack[stack_n].dir = i; stack[stack_n].end = be32(e + 8); stack[stack_n].plen = strlen(cur); ++stack_n;   /* plen: this directory's full path */
        } else {
            const uint32_t foff = be32(e + 4);
            const uint32_t fsize = be32(e + 8);
            const uint64_t fend = (uint64_t) foff + (uint64_t) fsize;
            char rel[320], flat[320], disc[320];
            if (fend > UINT64_C(0x7FFFFFFF)) {
                set_mount_error(MELEE_DISC_ERR_BAD_FST, "disc file table entry out of range");
                free(dir_files); free_tmp_entries(tmp, n); return -1;
            }
            if (strlen(cur) + strlen(name) + 16u >= sizeof(rel)) {   /* "files" + "/_bkNN/" + the name: no path may be cut short */
                set_mount_error(MELEE_DISC_ERR_BAD_FST, "disc file table has a file path that is too long");
                free(dir_files); free_tmp_entries(tmp, n); return -1;
            }
            if (fsize > 0u && fend > max_file_end) max_file_end = fend;
            snprintf(disc, sizeof(disc), "%s/%s", cur, name);
            tmp[n].f.offset = foff;
            tmp[n].f.size = fsize;
            tmp[n].f.fst_index = i;
            tmp[n].f.path_hash = fnv1a_lower(disc);
            tmp[n].f.cache_slot = -1;
            tmp[n].name = dupstr(disc);
            if (cooked) {
                const uint32_t nf = dir_files[stack[stack_n - 1].dir];
                snprintf(flat, sizeof(flat), "files%s/%s", cur, name);
                if (nf > BUCKET_MIN_FILES) {
                    const uint32_t buckets = (nf + BUCKET_FILES - 1u) / BUCKET_FILES;
                    snprintf(rel, sizeof(rel), "files%s/_bk%02u/%s", cur, fnv1a_lower(name) % buckets, name);
                } else {
                    snprintf(rel, sizeof(rel), "%s", flat);
                }
                tmp[n].p = dupstr(rel);
                tmp[n].flat = dupstr(flat);
            }
            if (!tmp[n].name || (cooked && (!tmp[n].p || !tmp[n].flat))) {
                ++n;
                set_mount_error(MELEE_DISC_ERR_BAD_FST, "out of memory reading file table");
                free(dir_files); free_tmp_entries(tmp, n); return -1;
            }
            ++n;
        }
    }
    if (s_mode == MELEE_DISC_ISO && max_file_end > s_iso_size) {
        /* (32-bit formats only: the Vita's C library mishandles %llu, and a second 64-bit value in one string came out wrong) */
        const unsigned got_mb = (unsigned) (s_iso_size / (1024ull * 1024ull));
        const unsigned need_mb = (unsigned) ((max_file_end + 1024ull * 1024ull - 1ull) / (1024ull * 1024ull));
        set_mount_error(MELEE_DISC_ERR_TRUNCATED_ISO,
                        "ISO is incomplete (%u of %u MB) - copy it again",
                        got_mb, need_mb);
        melee_disc_log("ISO truncated: file size %u KiB < FST max extent %u KiB",
                       (unsigned) (s_iso_size >> 10), (unsigned) (max_file_end >> 10));
        free(dir_files); free_tmp_entries(tmp, n); return -1;
    }
    {   /* the three system pseudo-files: boot.bin, main.dol (up to the FST), fst.bin */
        const uint32_t dol_off = be32(s_header + 0x420), fst_off = be32(s_header + 0x424);
        const char* sys_name[3] = { "sys/boot.bin", "sys/main.dol", "sys/fst.bin" };
        const uint32_t off[3] = { 0, dol_off, fst_off }, size[3] = { 0x440, fst_off > dol_off ? fst_off - dol_off : 0, s_fst_size };
        int k;
        for (k = 0; k < 3; ++k) {
            char disc[64];
            if (!size[k]) continue;
            if ((uint64_t) off[k] + (uint64_t) size[k] > UINT64_C(0x7FFFFFFF)) {
                set_mount_error(MELEE_DISC_ERR_BAD_FST, "system extent out of range");
                free(dir_files); free_tmp_entries(tmp, n); return -1;
            }
            snprintf(disc, sizeof(disc), "/%s", sys_name[k]);
            tmp[n].f.offset = off[k]; tmp[n].f.size = size[k]; tmp[n].f.fst_index = 0xFFFFFFFFu;
            tmp[n].f.path_hash = fnv1a_lower(disc); tmp[n].f.cache_slot = -1;
            tmp[n].name = dupstr(disc);
            if (cooked) { tmp[n].p = dupstr(sys_name[k]); tmp[n].flat = dupstr(sys_name[k]); }
            if (!tmp[n].name || (cooked && (!tmp[n].p || !tmp[n].flat))) {
                ++n;
                set_mount_error(MELEE_DISC_ERR_BAD_FST, "out of memory reading file table");
                free(dir_files); free_tmp_entries(tmp, n); return -1;
            }
            ++n;
        }
    }
    qsort(tmp, n, sizeof(Tmp), tmp_cmp);
    {   /* Reject duplicate-offset or overlapping non-zero extents (SEC-FILES H-4). */
        uint64_t prev_end = 0u;
        int have_prev = 0;
        for (i = 0; i < n; ++i) {
            if (tmp[i].f.size == 0u) continue;
            if (have_prev && (uint64_t) tmp[i].f.offset < prev_end) {
                set_mount_error(MELEE_DISC_ERR_BAD_FST, "overlapping file extents in disc file table");
                free(dir_files); free_tmp_entries(tmp, n); return -1;
            }
            prev_end = (uint64_t) tmp[i].f.offset + (uint64_t) tmp[i].f.size;
            have_prev = 1;
        }
    }
    s_files = calloc(n, sizeof(MeleeDiscFile));
    s_disc_names = calloc(n, sizeof(char*));
    s_paths = cooked ? calloc(n, sizeof(char*)) : NULL;
    s_flat = cooked ? calloc(n, sizeof(char*)) : NULL;
    if (!s_files || !s_disc_names || (cooked && (!s_paths || !s_flat))) {
        free(s_files); free(s_paths); free(s_flat); free(s_disc_names);
        s_files = NULL; s_paths = s_flat = s_disc_names = NULL;
        free(dir_files); free_tmp_entries(tmp, n); return -1;
    }
    for (i = 0; i < n; ++i) {
        s_files[i] = tmp[i].f;
        s_disc_names[i] = tmp[i].name;
        if (cooked) { s_paths[i] = tmp[i].p; s_flat[i] = tmp[i].flat; }
    }
    s_file_count = n;
    free(dir_files);
    free(tmp);
    return 0;
}

static int read_exact(const char* path, uint64_t off, void* out, size_t len)
{
    mio_fd fd = mio_open(path);
    size_t done = 0;
    if (fd < 0) return -1;
    while (done < len) {
        const int64_t got = mio_pread(fd, (uint8_t*) out + done, len - done, off + done);
        if (got <= 0) break;
        done += (size_t) got;
    }
    mio_close(fd);
    return done == len ? 0 : -1;
}

static void join(char* out, size_t n, const char* a, const char* b) { snprintf(out, n, "%s/%s", a, b); }

/* disc_root names a disc image (not a cooked folder) when it ends in .iso or .gcm, in any letter case (bootui_vita.c decides the same way) */
static int root_is_image(const char* root)
{
    const size_t n = root ? strlen(root) : 0u;
    return n > 4u && (strcasecmp(root + n - 4u, ".iso") == 0 || strcasecmp(root + n - 4u, ".gcm") == 0);
}

MeleeDiscMode melee_disc_mount(const char* root_override)
{
    char path[260];
    int64_t size;
    if (s_mode != MELEE_DISC_NONE) return s_mode;
    set_mount_error(MELEE_DISC_ERR_OK, NULL);
    if (!s_lock_ready) { mt_mutex_init(&s_fd_lock); s_lock_ready = 1; }
    memset(s_fd, 0, sizeof(s_fd));
    { int i; for (i = 0; i < FD_CACHE; ++i) { s_fd[i].file = -1; s_fd[i].fd = -1; } }
    memset(s_iso_slots, 0, sizeof(s_iso_slots));
    { int i; for (i = 0; i < ISO_FD_SLOTS; ++i) s_iso_slots[i].fd = -1; }
    s_iso_cur = -1;
    s_cooked_epoch = disc_resume_epoch();
    s_iso_epoch = s_cooked_epoch;
    if (!root_override) root_override = melee_cfg_get("disc_root");
    /* 1. cooked tree (ux0:, uma0:, imc0: unless root_override selects a path) */
    {
        const char* cooked_dirs[4];
        int ci = 0, c;
        if (root_override) {
            if (!root_is_image(root_override)) cooked_dirs[ci++] = root_override;
        } else {
            cooked_dirs[ci++] = MELEE_HD_GAME_DIR;
            cooked_dirs[ci++] = MELEE_HD_GAME_DIR_UMA0;
            cooked_dirs[ci++] = MELEE_HD_GAME_DIR_IMC0;
        }
        cooked_dirs[ci] = NULL;
        for (c = 0; cooked_dirs[c] && s_mode == MELEE_DISC_NONE; ++c) {
            snprintf(s_root, sizeof(s_root), "%s", cooked_dirs[c]);
            join(path, sizeof(path), s_root, "sys/boot.bin");
            if (mio_size(path) < 0x440) continue;
            if (read_exact(path, 0, s_header, sizeof(s_header)) != 0 || memcmp(s_header, "GALE01", 6) != 0) {
                set_mount_error(MELEE_DISC_ERR_BAD_HEADER, "%s/sys/boot.bin is not GALE01", s_root);
                continue;
            }
            {
                const uint32_t fst_size = be32(s_header + 0x428);
                join(path, sizeof(path), s_root, "sys/fst.bin");
                size = mio_size(path);
                if (size >= 12 && (uint64_t) size == (uint64_t) fst_size && fst_size <= 16u * 1024u * 1024u) {
                    s_fst = malloc((size_t) fst_size + 1u);
                    if (s_fst && read_exact(path, 0, s_fst, fst_size) == 0) {
                        s_fst[fst_size] = '\0';
                        s_fst_size = fst_size;
                        s_mode = MELEE_DISC_COOKED;
                    } else {
                        free(s_fst); s_fst = NULL;
                        set_mount_error(MELEE_DISC_ERR_BAD_FST, "cannot read %s/sys/fst.bin", s_root);
                    }
                } else {
                    set_mount_error(MELEE_DISC_ERR_BAD_FST, "sys/fst.bin missing or wrong size in %s", s_root);
                }
            }
        }
    }
    /* 2. raw ISO (ux0:, uma0:, imc0:, legacy ux0:/uma0: unless root_override selects a path) */
    if (s_mode == MELEE_DISC_NONE) {
        const char* candidates[6];
        int ci = 0, c;
        if (root_override) {
            if (root_is_image(root_override)) candidates[ci++] = root_override;
        } else {
            candidates[ci++] = MELEE_HD_DISC_ISO;
            candidates[ci++] = MELEE_HD_DISC_ISO_UMA0;
            candidates[ci++] = MELEE_HD_DISC_ISO_IMC0;
            candidates[ci++] = MELEE_HD_DISC_ISO_LEGACY;
            candidates[ci++] = MELEE_HD_DISC_ISO_UMA0_LEGACY;
        }
        candidates[ci] = NULL;
        free(s_fst); s_fst = NULL;
        for (c = 0; candidates[c] && s_mode == MELEE_DISC_NONE; ++c) {
            mio_fd fd = mio_open(candidates[c]);
            if (fd < 0) continue;
            size = mio_size(candidates[c]);
            if (mio_pread(fd, s_header, sizeof(s_header), 0) == (int64_t) sizeof(s_header) && !memcmp(s_header, "GALE01", 6) &&
                be32(s_header + 0x1C) == 0xC2339F3Du) {
                const uint32_t fst_off = be32(s_header + 0x424), fst_size = be32(s_header + 0x428);
                const uint64_t iso_sz = size > 0 ? (uint64_t) size : 0u;
                if (fst_size >= 12 && fst_size <= 16u * 1024u * 1024u) {
                    if ((uint64_t) fst_off + (uint64_t) fst_size > iso_sz) {
                        set_mount_error(MELEE_DISC_ERR_TRUNCATED_ISO,
                                        "ISO is incomplete (%u MB, file table missing) - copy it again",
                                        (unsigned) (iso_sz / (1024ull * 1024ull)));
                        mio_close(fd);
                        break;
                    }
                    s_fst = malloc((size_t) fst_size + 1u);
                    if (s_fst && mio_pread(fd, s_fst, fst_size, fst_off) == (int64_t) fst_size) {
                        const uint32_t mount_epoch = disc_resume_epoch();
                        s_fst[fst_size] = '\0';
                        s_fst_size = fst_size;
                        s_iso_slots[0].fd = fd;
                        s_iso_slots[0].epoch = mount_epoch;
                        s_iso_slots[0].refs = 0;
                        s_iso_slots[0].retired = 0;
                        s_iso_cur = 0;
                        s_iso_epoch = mount_epoch;
                        snprintf(s_iso_path, sizeof(s_iso_path), "%s", candidates[c]);
                        s_iso_size = iso_sz;
                        s_mode = MELEE_DISC_ISO;
                        (void) ISO_EXPECTED_SIZE;   /* trimmed/scrubbed ISOs are accepted as long as every FST extent fits in s_iso_size */
                    } else {
                        free(s_fst); s_fst = NULL;
                        set_mount_error(MELEE_DISC_ERR_BAD_FST, "cannot read file table from %s", candidates[c]);
                    }
                } else {
                    set_mount_error(MELEE_DISC_ERR_BAD_FST, "invalid file table size in %s", candidates[c]);
                }
            } else {
                set_mount_error(MELEE_DISC_ERR_BAD_HEADER, "%s is not a Melee (GALE01) disc image", candidates[c]);
            }
            if (s_mode == MELEE_DISC_NONE) mio_close(fd);
        }
    }
    if (s_mode == MELEE_DISC_NONE) {
        free(s_fst); s_fst = NULL;
        if (s_mount_err == MELEE_DISC_ERR_OK)
            set_mount_error(MELEE_DISC_ERR_NOT_FOUND, "game disc image not found");
        return MELEE_DISC_NONE;
    }
    s_fst_count = be32(s_fst + 8);
    if (s_fst[0] == 0 || s_fst_count == 0 || s_fst_count > FST_COUNT_MAX ||
        s_fst_count > s_fst_size / 12u || build_tables() != 0) {
        if (s_mount_err == MELEE_DISC_ERR_OK)
            set_mount_error(MELEE_DISC_ERR_BAD_FST, "corrupt or unsupported disc file table");
        melee_disc_unmount();
        return MELEE_DISC_NONE;
    }
    melee_disc_overlay_rescan(NULL);
    return s_mode;
}

void melee_disc_unmount(void)
{
    uint32_t i;
    melee_disc_cache_shutdown();
    for (i = 0; i < FD_CACHE; ++i) { if (s_fd[i].fd >= 0) mio_close(s_fd[i].fd); s_fd[i].fd = -1; s_fd[i].file = -1; s_fd[i].refs = 0; s_fd[i].retired = 0; }
    for (i = 0; i < ISO_FD_SLOTS; ++i) { if (s_iso_slots[i].fd >= 0) mio_close(s_iso_slots[i].fd); s_iso_slots[i].fd = -1; s_iso_slots[i].refs = 0; s_iso_slots[i].retired = 0; }
    s_iso_cur = -1;
    for (i = 0; i < s_file_count; ++i) {
        if (s_paths) free(s_paths[i]);
        if (s_flat) free(s_flat[i]);
        if (s_disc_names) free(s_disc_names[i]);
    }
    free(s_paths); free(s_flat); free(s_disc_names); free(s_files); free(s_fst);
    s_paths = s_flat = s_disc_names = NULL; s_files = NULL; s_fst = NULL;
    s_file_count = s_fst_size = s_fst_count = 0;
    overlay_free();
    s_mode = MELEE_DISC_NONE;
}

const char* melee_disc_source_path(void)
{
    return s_mode == MELEE_DISC_ISO ? s_iso_path : s_mode == MELEE_DISC_COOKED ? s_root : "";
}

int melee_disc_header(uint8_t out[0x440]) { if (s_mode == MELEE_DISC_NONE) return -1; memcpy(out, s_header, 0x440); return 0; }
const uint8_t* melee_disc_fst(uint32_t* size_out) { if (size_out) *size_out = s_fst_size; return s_fst; }

const MeleeDiscFile* melee_disc_file_at(uint32_t offset)
{
    uint32_t lo = 0, hi = s_file_count;
    while (lo < hi) {   /* last file with start <= offset */
        const uint32_t mid = (lo + hi) / 2;
        if (s_files[mid].offset <= offset) lo = mid + 1; else hi = mid;
    }
    while (lo > 0) {
        --lo;
        if (s_files[lo].size == 0u) continue;   /* skip zero-size entries sharing an offset */
        return offset - s_files[lo].offset < s_files[lo].size ? &s_files[lo] : NULL;
    }
    return NULL;
}

const MeleeDiscFile* melee_disc_file_by_path(const char* path)
{
    char norm[320];
    uint32_t i, h;
    if (!path) return NULL;
    snprintf(norm, sizeof(norm), "%s%s", path[0] == '/' ? "" : "/", path);
    h = fnv1a_lower(norm);
    for (i = 0; i < s_file_count; ++i)
        if (s_files[i].path_hash == h && !strcasecmp(s_disc_names[i], norm)) return &s_files[i];
    return NULL;
}

static int file_index(const MeleeDiscFile* f) { return (int) (f - s_files); }

/* ISO: refcounted descriptor table so resume invalidation and error reopens never close an fd while another thread is in mio_pread. */
static int iso_acquire(uint32_t cur_epoch, mio_fd* fd_out, int* cached)
{
    int i, free_slot = -1;
    mio_fd close_list[ISO_FD_SLOTS];
    int nclose = 0;
    uint32_t open_epoch;
    mio_fd fd;
    mt_mutex_lock(&s_fd_lock);
    if (cur_epoch > s_iso_epoch) {
        s_iso_epoch = cur_epoch;
        for (i = 0; i < ISO_FD_SLOTS; ++i) {
            if (s_iso_slots[i].fd < 0) continue;
            s_iso_slots[i].retired = 1;
            if (s_iso_slots[i].refs == 0u) {
                close_list[nclose++] = s_iso_slots[i].fd;
                s_iso_slots[i].fd = -1;
                s_iso_slots[i].retired = 0;
            }
        }
        s_iso_cur = -1;
    }
    if (s_iso_cur >= 0 && s_iso_slots[s_iso_cur].fd >= 0 && !s_iso_slots[s_iso_cur].retired) {
        if (s_iso_slots[s_iso_cur].epoch >= cur_epoch && s_iso_slots[s_iso_cur].epoch >= s_iso_epoch) {
            ++s_iso_slots[s_iso_cur].refs;
            *fd_out = s_iso_slots[s_iso_cur].fd;
            *cached = 1;
            i = s_iso_cur;
            mt_mutex_unlock(&s_fd_lock);
            for (free_slot = 0; free_slot < nclose; ++free_slot) mio_close(close_list[free_slot]);
            return i;
        }
        /* Resume epoch advanced: retire all old ISO descriptors. */
        for (i = 0; i < ISO_FD_SLOTS; ++i) {
            if (s_iso_slots[i].fd < 0) continue;
            s_iso_slots[i].retired = 1;
            if (s_iso_slots[i].refs == 0u) {
                close_list[nclose++] = s_iso_slots[i].fd;
                s_iso_slots[i].fd = -1;
                s_iso_slots[i].retired = 0;
            }
        }
        s_iso_cur = -1;
    }
    mt_mutex_unlock(&s_fd_lock);
    for (i = 0; i < nclose; ++i) mio_close(close_list[i]);
    nclose = 0;

    /* Capture resume epoch BEFORE opening so a pre-sleep fd can never be cached after wake. */
    open_epoch = disc_resume_epoch();
    fd = mio_open(s_iso_path);
    if (fd < 0) return -1;
    if (disc_resume_epoch() != open_epoch) {
        mio_close(fd);
        return -1;
    }

    mt_mutex_lock(&s_fd_lock);
    if (disc_resume_epoch() != open_epoch || open_epoch < s_iso_epoch) {
        mt_mutex_unlock(&s_fd_lock);
        mio_close(fd);
        return -1;
    }
    if (open_epoch > s_iso_epoch) {
        s_iso_epoch = open_epoch;
        for (i = 0; i < ISO_FD_SLOTS; ++i) {
            if (s_iso_slots[i].fd < 0) continue;
            s_iso_slots[i].retired = 1;
            if (s_iso_slots[i].refs == 0u) {
                close_list[nclose++] = s_iso_slots[i].fd;
                s_iso_slots[i].fd = -1;
                s_iso_slots[i].retired = 0;
            }
        }
        s_iso_cur = -1;
    }
    if (s_iso_cur >= 0 && s_iso_slots[s_iso_cur].fd >= 0 && !s_iso_slots[s_iso_cur].retired &&
        s_iso_slots[s_iso_cur].epoch >= open_epoch) {
        /* Another thread reopened the ISO meanwhile: share it. */
        ++s_iso_slots[s_iso_cur].refs;
        *fd_out = s_iso_slots[s_iso_cur].fd;
        *cached = 1;
        i = s_iso_cur;
        mt_mutex_unlock(&s_fd_lock);
        for (free_slot = 0; free_slot < nclose; ++free_slot) mio_close(close_list[free_slot]);
        mio_close(fd);
        return i;
    }
    for (i = 0; i < ISO_FD_SLOTS; ++i) {
        if (s_iso_slots[i].fd < 0) { free_slot = i; break; }
    }
    if (free_slot < 0) {
        mt_mutex_unlock(&s_fd_lock);
        for (i = 0; i < nclose; ++i) mio_close(close_list[i]);
        *fd_out = fd;
        *cached = 0;
        return 0;
    }
    s_iso_slots[free_slot].fd = fd;
    s_iso_slots[free_slot].epoch = open_epoch;
    s_iso_slots[free_slot].refs = 1;
    s_iso_slots[free_slot].retired = 0;
    s_iso_cur = free_slot;
    mt_mutex_unlock(&s_fd_lock);
    for (i = 0; i < nclose; ++i) mio_close(close_list[i]);
    *fd_out = fd;
    *cached = 1;
    return free_slot;
}

static void iso_release(int slot, mio_fd fd, int cached, int invalidate)
{
    mio_fd to_close = -1;
    if (!cached) { mio_close(fd); return; }
    mt_mutex_lock(&s_fd_lock);
    if (invalidate) {
        s_iso_slots[slot].retired = 1;
        if (s_iso_cur == slot) s_iso_cur = -1;
    }
    if (s_iso_slots[slot].refs > 0u) --s_iso_slots[slot].refs;
    if (s_iso_slots[slot].retired && s_iso_slots[slot].refs == 0u && s_iso_slots[slot].fd >= 0) {
        to_close = s_iso_slots[slot].fd;
        s_iso_slots[slot].fd = -1;
        s_iso_slots[slot].retired = 0;
    }
    mt_mutex_unlock(&s_fd_lock);
    if (to_close >= 0) mio_close(to_close);
}

/* cooked: an fd for file `idx`, opened on first use; 8 stay open, least recently used out.  The table lock is held only for table bookkeeping:
 * the open and the (slow) pread run outside it, so the game's DVD thread and the cache worker read in parallel.  A slot a reader holds (refs > 0)
 * is never closed or replaced; when every slot is held, the new descriptor is used once and closed (*cached = 0).  Returns the slot or -1. */
static int cooked_acquire(int idx, uint32_t cur_epoch, mio_fd* fd_out, int* cached)
{
    int i, victim = -1;
    mio_fd close_list[FD_CACHE];
    int nclose = 0;
    uint32_t open_epoch;
    mio_fd fd;
    char path[360];
    mt_mutex_lock(&s_fd_lock);
    if (cur_epoch > s_cooked_epoch) {
        /* Console resumed from sleep: retire every cached descriptor so stale SD2Vita handles are reopened. */
        s_cooked_epoch = cur_epoch;
        for (i = 0; i < FD_CACHE; ++i) {
            if (s_fd[i].fd < 0) continue;
            s_fd[i].retired = 1;
            if (s_fd[i].refs == 0u) {
                close_list[nclose++] = s_fd[i].fd;
                s_fd[i].fd = -1;
                s_fd[i].file = -1;
                s_fd[i].retired = 0;
            }
        }
    }
    for (i = 0; i < FD_CACHE; ++i)
        if (s_fd[i].file == idx && !s_fd[i].retired &&
            s_fd[i].epoch >= cur_epoch && s_fd[i].epoch >= s_cooked_epoch) {
            s_fd[i].tick = ++s_fd_tick; ++s_fd[i].refs; *fd_out = s_fd[i].fd; *cached = 1;
            mt_mutex_unlock(&s_fd_lock);
            for (victim = 0; victim < nclose; ++victim) mio_close(close_list[victim]);
            return i;
        }
    mt_mutex_unlock(&s_fd_lock);
    for (i = 0; i < nclose; ++i) mio_close(close_list[i]);
    nclose = 0;

    /* Capture resume epoch BEFORE opening so a pre-sleep SD2Vita fd can never be cached after wake. */
    open_epoch = disc_resume_epoch();
    join(path, sizeof(path), s_root, s_paths[idx]);
    fd = mio_open(path);
    if (fd < 0 && strcmp(s_paths[idx], s_flat[idx])) { join(path, sizeof(path), s_root, s_flat[idx]); fd = mio_open(path); }
    if (fd < 0) return -1;
    if (disc_resume_epoch() != open_epoch) {
        mio_close(fd);
        return -1;
    }

    mt_mutex_lock(&s_fd_lock);
    if (disc_resume_epoch() != open_epoch || open_epoch < s_cooked_epoch) {
        mt_mutex_unlock(&s_fd_lock);
        mio_close(fd);
        return -1;
    }
    if (open_epoch > s_cooked_epoch) {
        s_cooked_epoch = open_epoch;
        for (i = 0; i < FD_CACHE; ++i) {
            if (s_fd[i].fd < 0) continue;
            s_fd[i].retired = 1;
            if (s_fd[i].refs == 0u) {
                close_list[nclose++] = s_fd[i].fd;
                s_fd[i].fd = -1;
                s_fd[i].file = -1;
                s_fd[i].retired = 0;
            }
        }
    }
    for (i = 0; i < FD_CACHE; ++i)          /* another thread opened the same file meanwhile: share its descriptor */
        if (s_fd[i].file == idx && !s_fd[i].retired && s_fd[i].epoch >= open_epoch) {
            s_fd[i].tick = ++s_fd_tick; ++s_fd[i].refs; *fd_out = s_fd[i].fd; *cached = 1;
            mt_mutex_unlock(&s_fd_lock);
            for (victim = 0; victim < nclose; ++victim) mio_close(close_list[victim]);
            mio_close(fd);
            return i;
        }
    for (i = 0; i < FD_CACHE; ++i) {
        if (s_fd[i].refs) continue;
        if (s_fd[i].file < 0) { victim = i; break; }
        if (s_fd[i].retired) { victim = i; break; }
        if (victim < 0 || s_fd[i].tick < s_fd[victim].tick) victim = i;
    }
    if (victim < 0) {
        mt_mutex_unlock(&s_fd_lock);
        for (i = 0; i < nclose; ++i) mio_close(close_list[i]);
        *fd_out = fd; *cached = 0;
        return 0;
    }
    {
        const mio_fd old = s_fd[victim].fd >= 0 ? s_fd[victim].fd : -1;
        s_fd[victim].file = idx; s_fd[victim].fd = fd; s_fd[victim].tick = ++s_fd_tick;
        s_fd[victim].refs = 1; s_fd[victim].epoch = open_epoch; s_fd[victim].retired = 0;
        mt_mutex_unlock(&s_fd_lock);
        for (i = 0; i < nclose; ++i) mio_close(close_list[i]);
        mio_close(old);
    }
    *fd_out = fd; *cached = 1;
    return victim;
}

static void cooked_release(int slot, mio_fd fd, int cached, int invalidate)
{
    mio_fd to_close = -1;
    if (!cached) { mio_close(fd); return; }
    mt_mutex_lock(&s_fd_lock);
    if (invalidate) s_fd[slot].retired = 1;
    if (s_fd[slot].refs > 0u) --s_fd[slot].refs;
    if (s_fd[slot].retired && s_fd[slot].refs == 0u && s_fd[slot].fd >= 0) {
        to_close = s_fd[slot].fd;
        s_fd[slot].fd = -1;
        s_fd[slot].file = -1;
        s_fd[slot].retired = 0;
    }
    mt_mutex_unlock(&s_fd_lock);
    if (to_close >= 0) mio_close(to_close);
}

static int32_t read_cooked(uint8_t* out, uint32_t len, uint32_t offset)
{
    uint32_t done = 0;
    while (done < len) {
        const uint32_t pos = offset + done;
        const MeleeDiscFile* f = melee_disc_file_at(pos);
        if (!f) {   /* a gap: zeros up to the next file */
            uint32_t lo = 0, hi = s_file_count, gap_end = offset + len;
            while (lo < hi) { uint32_t m = (lo + hi) / 2; if (s_files[m].offset <= pos) lo = m + 1; else hi = m; }
            if (lo < s_file_count && s_files[lo].offset < gap_end) gap_end = s_files[lo].offset;
            memset(out + done, 0, gap_end - pos);
            done += gap_end - pos;
        } else {
            uint32_t in_file = pos - f->offset, n = f->size - in_file;
            int attempt;
            int max_retries = disc_recently_resumed(disc_resume_epoch())
                                  ? DISC_IO_RESUME_RETRIES : DISC_IO_RETRIES;
            int64_t got = -1;
            if (n > len - done) n = len - done;
            for (attempt = 0; attempt <= max_retries; ++attempt) {
                const uint32_t epoch = disc_resume_epoch();
                mio_fd fd = -1;
                int cached = 0, slot;
                if (attempt > 0) disc_sleep_ms(retry_delay_ms(attempt));
                slot = cooked_acquire(file_index(f), epoch, &fd, &cached);
                if (slot < 0) {
                    if (disc_recently_resumed(disc_resume_epoch())) max_retries = DISC_IO_RESUME_RETRIES;
                    continue;
                }
                /* pread is positionless and thread-safe; loop on short reads until complete, EOF, or error */
                {
                    uint32_t file_done = 0;
                    int io_err = 0;
                    while (file_done < n) {
                        const int64_t step = mio_pread(fd, out + done + file_done,
                                                       n - file_done, (uint64_t) in_file + file_done);
                        if (step < 0) { io_err = 1; got = step; break; }
                        if (step == 0) break;
                        file_done += (uint32_t) step;
                    }
                    if (!io_err) got = (int64_t) file_done;
                }
                if (got >= 0 && (got == (int64_t) n || f->fst_index == 0xFFFFFFFFu)) {
                    cooked_release(slot, fd, cached, 0);
                    break;
                }
                cooked_release(slot, fd, cached, 1);
                if (disc_resume_epoch() != epoch || disc_recently_resumed(epoch)) {
                    max_retries = DISC_IO_RESUME_RETRIES;
                } else if (got > 0) {
                    /* Positive short read on a real file with no resume: genuine EOF / damaged copy. */
                    break;
                }
                melee_disc_log("cooked pread failed file=%d off=%u len=%u rc=%d attempt=%d/%d; reopening",
                               file_index(f), in_file, n, (int) got, attempt + 1, max_retries + 1);
            }
            /* a system pseudo-file may be shorter than its disc extent (Dolphin writes main.dol at its exact length, the disc pads it): zero-fill.
             * A real file that is short is a damaged copy: an error, so the game stops instead of loading half an archive. */
            if (got < 0 || (got != (int64_t) n && f->fst_index != 0xFFFFFFFFu)) return -1;
            if (got < (int64_t) n) memset(out + done + got, 0, n - (uint32_t) got);
            done += n;
        }
    }
    return (int32_t) len;
}

static int32_t disc_read_card(void* out, uint32_t len, uint32_t offset)
{
    int32_t r;
    uint64_t t0 = mio_now_us();
    if (s_mode == MELEE_DISC_ISO) {
        /* Bytes that must exist inside the ISO file; only a tail past s_iso_size (e.g. 32-byte
         * rounding on the last file of a trimmed image) may be zero-filled. */
        const uint32_t expected = (uint64_t) offset < s_iso_size
                                      ? ((s_iso_size - (uint64_t) offset < (uint64_t) len)
                                             ? (uint32_t) (s_iso_size - (uint64_t) offset)
                                             : len)
                                      : 0u;
        int attempt;
        int max_retries = disc_recently_resumed(disc_resume_epoch())
                              ? DISC_IO_RESUME_RETRIES : DISC_IO_RETRIES;
        int64_t got = (expected == 0u) ? 0 : -1;
        for (attempt = 0; expected > 0u && attempt <= max_retries; ++attempt) {
            const uint32_t epoch = disc_resume_epoch();
            mio_fd fd = -1;
            int cached = 0;
            int iso_slot;
            uint32_t got_total = 0;
            int io_err = 0;
            if (attempt > 0) disc_sleep_ms(retry_delay_ms(attempt));
            iso_slot = iso_acquire(epoch, &fd, &cached);
            if (iso_slot < 0) {
                if (disc_recently_resumed(disc_resume_epoch())) max_retries = DISC_IO_RESUME_RETRIES;
                continue;
            }
            while (got_total < expected) {
                const int64_t step = mio_pread(fd, (uint8_t*) out + got_total,
                                               expected - got_total,
                                               (uint64_t) offset + got_total);
                if (step < 0) { io_err = 1; got = step; break; }
                if (step == 0) break;
                got_total += (uint32_t) step;
            }
            if (!io_err && got_total == expected) {
                iso_release(iso_slot, fd, cached, 0);
                got = (int64_t) got_total;
                break;
            }
            if (!io_err) got = (int64_t) got_total;
            iso_release(iso_slot, fd, cached, 1);
            if (disc_resume_epoch() != epoch || disc_recently_resumed(epoch))
                max_retries = DISC_IO_RESUME_RETRIES;
            melee_disc_log("iso pread failed off=0x%X len=%u got=%d/%u attempt=%d/%d; reopening",
                           offset, len, (int) got, expected, attempt + 1, max_retries + 1);
        }
        if (got < (int64_t) expected) return -1;
        if (expected < len) memset((uint8_t*) out + expected, 0, len - expected);   /* trimmed image tail past s_iso_size */
        r = (int32_t) len;
    } else {
        r = read_cooked(out, len, offset);
    }
    atomic_fetch_add(&s_io_reads, 1);
    atomic_fetch_add(&s_io_bytes, len);
    atomic_fetch_add(&s_io_us, mio_now_us() - t0);
    return r;
}

/* Background preload read (disc_cache.c worker): goes straight to storage without bumping the foreground SDIO yield gate. */
int32_t melee_disc_read_bg(void* out, uint32_t len, uint32_t offset)
{
    if (len == 0) return 0;
    if (!out || s_mode == MELEE_DISC_NONE) return -1;
    return disc_read_card(out, len, offset);
}

int32_t melee_disc_read(void* out, uint32_t len, uint32_t offset)
{
    int32_t r;
    if (len == 0) return 0;
    if (!out || s_mode == MELEE_DISC_NONE) return -1;
    if (melee_disc_cache_read(offset, len, out)) return (int32_t) len;
    melee_disc_fg_begin();
    r = disc_read_card(out, len, offset);
    melee_disc_fg_end();
    return r;
}

void melee_disc_io_stats(MeleeDiscIoStats* out)
{
    if (!out) return;
    out->reads = atomic_load(&s_io_reads); out->bytes = atomic_load(&s_io_bytes); out->us = atomic_load(&s_io_us);
}

void melee_disc_log(const char* format, ...)
{
    va_list ap;
    char line[256];
    va_start(ap, format);
    vsnprintf(line, sizeof(line), format, ap);
    va_end(ap);
#ifdef __vita__
    melee_vita_log_warn("[disc] %s", line);
#else
    if (getenv("MELEE_DISC_LOG")) fprintf(stderr, "[disc] %s\n", line);
#endif
}

uint8_t* melee_disc_read_dol(uint32_t* size_out)
{
    const uint32_t dol_off = be32(s_header + 0x420), fst_off = be32(s_header + 0x424);
    uint8_t* dol;
    if (s_mode == MELEE_DISC_NONE || fst_off <= dol_off || fst_off - dol_off > (8u << 20)) return NULL;
    dol = malloc(fst_off - dol_off);
    if (!dol || melee_disc_read(dol, fst_off - dol_off, dol_off) < 0) { free(dol); return NULL; }
    if (size_out) *size_out = fst_off - dol_off;
    return dol;
}

static void overlay_fd_ensure_init(void)
{
    if (!s_lock_ready) { mt_mutex_init(&s_fd_lock); s_lock_ready = 1; }
    if (!s_ov_fd_inited) {
        int i;
        memset(s_ov_fd, 0, sizeof(s_ov_fd));
        for (i = 0; i < OVERLAY_FD_CACHE; ++i) { s_ov_fd[i].ov = -1; s_ov_fd[i].fd = -1; }
        s_ov_fd_tick = 0;
        s_ov_epoch = disc_resume_epoch();
        s_ov_fd_inited = 1;
    }
}

static void overlay_fd_close_all(void)
{
    mio_fd close_list[OVERLAY_FD_CACHE];
    int i, nclose = 0;
    if (!s_ov_fd_inited) return;
    mt_mutex_lock(&s_fd_lock);
    for (i = 0; i < OVERLAY_FD_CACHE; ++i) {
        if (s_ov_fd[i].fd >= 0) close_list[nclose++] = s_ov_fd[i].fd;
        s_ov_fd[i].ov = -1;
        s_ov_fd[i].fd = -1;
        s_ov_fd[i].tick = 0;
        s_ov_fd[i].refs = 0;
        s_ov_fd[i].epoch = 0;
        s_ov_fd[i].retired = 0;
    }
    s_ov_fd_tick = 0;
    s_ov_epoch = disc_resume_epoch();
    mt_mutex_unlock(&s_fd_lock);
    for (i = 0; i < nclose; ++i) mio_close(close_list[i]);
}

static void overlay_free(void)
{
    uint32_t i;
    overlay_fd_close_all();
    if (s_lock_ready) mt_mutex_lock(&s_fd_lock);
    for (i = 0; i < s_ov_count; ++i) { free(s_ov[i].key); free(s_ov[i].host); }
    free(s_ov);
    s_ov = NULL;
    s_ov_count = 0;
    s_mod_class = MELEE_MOD_NONE;
    s_gameplay_mod_hash = 0u;
    s_gameplay_mod_hash_ready = 0;
    s_ov_skip_logged = 0u;
    if (s_lock_ready) mt_mutex_unlock(&s_fd_lock);
}

static int has_ext_lower(const char* s, const char* ext)
{
    const size_t sl = strlen(s);
    const size_t el = strlen(ext);
    return sl >= el && strcmp(s + sl - el, ext) == 0;
}

static int is_allowed_mod_ext(const char* key)
{
    return has_ext_lower(key, ".dat") || has_ext_lower(key, ".usd") || has_ext_lower(key, ".ukd") ||
           has_ext_lower(key, ".hps") || has_ext_lower(key, ".ssm") || has_ext_lower(key, ".sem") ||
           has_ext_lower(key, ".mth") || has_ext_lower(key, ".thp") || has_ext_lower(key, ".ini") ||
           has_ext_lower(key, ".bin");
}

static uint8_t classify_overlay_key(const char* key)
{
    /* Audio & streaming movies: always visual/audio-only (online & Ranked safe). */
    if (strncmp(key, "audio/", 6) == 0) return MELEE_MOD_VISUAL;
    if (has_ext_lower(key, ".hps") || has_ext_lower(key, ".ssm") ||
        has_ext_lower(key, ".sem") || has_ext_lower(key, ".thp"))
        return MELEE_MOD_VISUAL;

    /* Root-level disc archives. */
    if (strchr(key, '/') == NULL) {
        const size_t len = strlen(key);
        const int is_dat_or_usd = has_ext_lower(key, ".dat") || has_ext_lower(key, ".usd");
        if (strncmp(key, "mv", 2) == 0 && has_ext_lower(key, ".mth"))
            return MELEE_MOD_VISUAL;
        if ((strncmp(key, "mn", 2) == 0 || strncmp(key, "if", 2) == 0 || strncmp(key, "sd", 2) == 0 ||
             strncmp(key, "ty", 2) == 0 || strncmp(key, "gmpause", 7) == 0) && is_dat_or_usd)
            return MELEE_MOD_VISUAL;
        /* Fighter costume skins: Pl<XX><CC>.dat|.usd (exact 10 chars, suffix != AJ; e.g. NTSC-U PlCaRe.usd). */
        if (len == 10u && key[0] == 'p' && key[1] == 'l' && is_dat_or_usd &&
            isalnum((unsigned char) key[2]) && isalnum((unsigned char) key[3]) &&
            isalnum((unsigned char) key[4]) && isalnum((unsigned char) key[5]) &&
            !(key[4] == 'a' && key[5] == 'j'))
            return MELEE_MOD_VISUAL;
        /* Kirby hat costume skins: PlKb<CC>Cp<XX>.dat (exact 14 chars, <CC> != AJ); 12-char PlKbCp<XX>.dat stays GAMEPLAY. */
        if (len == 14u && strncmp(key, "plkb", 4) == 0 &&
            isalnum((unsigned char) key[4]) && isalnum((unsigned char) key[5]) &&
            !(key[4] == 'a' && key[5] == 'j') &&
            key[6] == 'c' && key[7] == 'p' &&
            isalnum((unsigned char) key[8]) && isalnum((unsigned char) key[9]) &&
            strcmp(key + 10, ".dat") == 0)
            return MELEE_MOD_VISUAL;
        /* Stage archives: Gr*.dat */
        if (strncmp(key, "gr", 2) == 0 && has_ext_lower(key, ".dat"))
            return MELEE_MOD_STAGE;
    }

    /* PlCo.dat, ItCo.dat, LbRb.dat, LbBf.dat, Pl<XX>.dat, Pl<XX>AJ.dat, PlKbCp<XX>.dat, Ef*.dat, or any unrecognized archive. */
    return MELEE_MOD_GAMEPLAY;
}

static int ov_idx_cmp(const void* a, const void* b)
{
    const uint32_t ia = *(const uint32_t*) a;
    const uint32_t ib = *(const uint32_t*) b;
    return strcmp(s_ov[ia].key, s_ov[ib].key);
}

static const char* mod_class_name(int cls)
{
    switch (cls) {
    case MELEE_MOD_NONE: return "none";
    case MELEE_MOD_VISUAL: return "visual";
    case MELEE_MOD_STAGE: return "stage";
    case MELEE_MOD_GAMEPLAY: return "gameplay";
    default: return "unknown";
    }
}

/* Classify active overlays immediately at scan time (0 file I/O). Hashing is deferred until
 * melee_disc_gameplay_mod_hash() is first called so large stage/gameplay mods never stall boot. */
static void overlay_finalize_mods(void)
{
    uint32_t i;
    int max_cls = MELEE_MOD_NONE;
    for (i = 0; i < s_ov_count; ++i) {
        if ((int) s_ov[i].mod_class > max_cls) max_cls = (int) s_ov[i].mod_class;
    }
    s_mod_class = max_cls;
    s_gameplay_mod_hash = 0u;
    s_gameplay_mod_hash_ready = (max_cls < MELEE_MOD_STAGE) ? 1 : 0;
}

/* Caller holds s_fd_lock. */
static uint32_t compute_gameplay_mod_hash_locked(void)
{
    uint32_t i, gp_count = 0;
    uint32_t* gp_idx = NULL;
    uint32_t h = 2166136261u;
    uint8_t* buf = NULL;

    for (i = 0; i < s_ov_count; ++i) {
        if (s_ov[i].mod_class >= MELEE_MOD_STAGE) ++gp_count;
    }
    if (gp_count == 0u) return 0u;

    gp_idx = (uint32_t*) malloc(gp_count * sizeof(uint32_t));
    buf = (uint8_t*) malloc(OVERLAY_HASH_BUF_BYTES);
    if (!gp_idx || !buf) {
        /* Fail-safe: never return 0 when Stage/Gameplay mods are present. */
        free(gp_idx);
        free(buf);
        return 0xBAD00001u;
    }
    {
        uint32_t k = 0;
        for (i = 0; i < s_ov_count; ++i) {
            if (s_ov[i].mod_class >= MELEE_MOD_STAGE) gp_idx[k++] = i;
        }
    }
    qsort(gp_idx, gp_count, sizeof(uint32_t), ov_idx_cmp);

    for (i = 0; i < gp_count; ++i) {
        const OverlayFile* o = &s_ov[gp_idx[i]];
        const unsigned char* p;
        uint32_t sz = o->size;
        mio_fd fd;
        uint64_t off = 0;
        /* Hash lower-case disc path including NUL terminator for domain separation. */
        for (p = (const unsigned char*) o->key; ; ++p) {
            h = (h ^ (uint32_t) *p) * 16777619u;
            if (*p == '\0') break;
        }
        /* Hash file length (LE). */
        for (unsigned b = 0; b < 4u; ++b) {
            h = (h ^ ((sz >> (b * 8u)) & 0xFFu)) * 16777619u;
        }
        /* Hash full file contents in 128 KiB chunks. */
        fd = mio_open(o->host);
        if (fd < 0) {
            h = (h ^ 0xEEu) * 16777619u;
            melee_disc_log("mods: warning: could not hash %s", o->host);
            continue;
        }
        while (off < (uint64_t) o->size) {
            const uint32_t left = o->size - (uint32_t) off;
            const size_t want = left > OVERLAY_HASH_BUF_BYTES ? OVERLAY_HASH_BUF_BYTES : (size_t) left;
            const int64_t got = mio_pread(fd, buf, want, off);
            int64_t j;
            if (got <= 0) {
                h = (h ^ 0xEFu) * 16777619u;
                melee_disc_log("mods: warning: short read while hashing %s", o->host);
                break;
            }
            for (j = 0; j < got; ++j) {
                h = (h ^ (uint32_t) buf[j]) * 16777619u;
            }
            off += (uint64_t) got;
        }
        mio_close(fd);
    }

    free(gp_idx);
    free(buf);
    return h != 0u ? h : 1u;
}

static void overlay_scan(const char* host_dir, const char* rel, int depth, uint8_t source_prio)
{
    mio_dir d = mio_dir_open(host_dir);
    char name[256];
    int is_dir;
    int64_t size;
    while (mio_dir_next(d, name, sizeof(name), &is_dir, &size)) {
        char host[400], key[300];
        size_t k;
        if (name[0] == '.' || strstr(name, "..")) continue;
        if (is_dir && strcasecmp(name, "__MACOSX") == 0) continue;
        if (!is_dir && (strcasecmp(name, "desktop.ini") == 0 || strcasecmp(name, "thumbs.db") == 0)) {
            if (s_ov_skip_logged < OVERLAY_SKIP_LOG_CAP) {
                melee_disc_log("mods: ignoring OS metadata file %s/%s", host_dir, name);
                ++s_ov_skip_logged;
            }
            continue;
        }
        {
            const int hn = snprintf(host, sizeof(host), "%s/%s", host_dir, name);
            const int kn = snprintf(key, sizeof(key), "%s%s%s", rel, rel[0] ? "/" : "", name);
            /* every consumer copies the host path into a MeleeDiscExtent.path (200): a longer one would be
             * opened cut short, so it is not listed at all */
            if (hn < 0 || (size_t) hn >= sizeof(((MeleeDiscExtent*) 0)->path) || kn < 0 || (size_t) kn >= sizeof(key)) {
                melee_disc_log("overlay: %s/%s skipped (path longer than %u characters)", host_dir, name, (unsigned) sizeof(((MeleeDiscExtent*) 0)->path) - 1u);
                continue;
            }
        }
        for (k = 0; key[k]; ++k) key[k] = (char) tolower((unsigned char) key[k]);
        if (is_dir) {
            if (depth < OVERLAY_DEPTH) overlay_scan(host, key, depth + 1, source_prio);
        } else if (!is_allowed_mod_ext(key)) {
            if (s_ov_skip_logged < OVERLAY_SKIP_LOG_CAP) {
                melee_disc_log("mods: ignoring non-disc file %s", key);
                ++s_ov_skip_logged;
            }
            continue;
        } else if (size > 0 && (uint64_t) size <= (uint64_t) OVERLAY_MAX_FILE_SIZE) {
            uint8_t auto_mapped = 0;
            uint32_t h, i;
            int dup_idx = -1;
            /* Flat .hps / .ssm / .sem convenience: a root-level audio file not at FST root maps to audio/<name> or audio/us/<name>. */
            if (depth == 0 && (has_ext_lower(key, ".hps") || has_ext_lower(key, ".ssm") || has_ext_lower(key, ".sem"))) {
                if (melee_disc_file_by_path(key) == NULL) {
                    char cand[320];
                    int cn = snprintf(cand, sizeof(cand), "audio/%s", key);
                    if (cn > 0 && (size_t) cn < sizeof(key) && melee_disc_file_by_path(cand) != NULL) {
                        memcpy(key, cand, (size_t) cn + 1u);
                        auto_mapped = 1;
                    } else {
                        cn = snprintf(cand, sizeof(cand), "audio/us/%s", key);
                        if (cn > 0 && (size_t) cn < sizeof(key) && melee_disc_file_by_path(cand) != NULL) {
                            memcpy(key, cand, (size_t) cn + 1u);
                            auto_mapped = 1;
                        }
                    }
                }
            }
            h = fnv1a_lower(key);
            for (i = 0; i < s_ov_count; ++i) {
                if (s_ov[i].hash == h && strcmp(s_ov[i].key, key) == 0) {
                    dup_idx = (int) i;
                    break;
                }
            }
            if (dup_idx >= 0) {
                /* An explicit path (e.g. mods/audio/castle.hps) beats a flat auto-mapped file in the same directory;
                 * otherwise earlier scan order wins (mods/ > uma0:mods/ > overlay/). */
                if (s_ov[dup_idx].auto_mapped && !auto_mapped && s_ov[dup_idx].source_prio == source_prio) {
                    char* host_dup = dupstr(host);
                    if (host_dup) {
                        free(s_ov[dup_idx].host);
                        s_ov[dup_idx].host = host_dup;
                        s_ov[dup_idx].size = (uint32_t) size;
                        s_ov[dup_idx].auto_mapped = 0;
                    }
                }
                continue;
            }
            if (s_ov_count >= OVERLAY_MAX) continue;
            if (has_ext_lower(key, ".dat") && size > (int64_t) OVERLAY_DAT_WARN_BYTES) {
                melee_disc_log("mods: warning: %s is %u KiB (> 4 MiB; large .dat overlays can pressure MEM1 lbHeap)",
                               key, (unsigned) (size >> 10));
            }
            {
                char* key_dup = dupstr(key);
                char* host_dup = dupstr(host);
                OverlayFile* grown;
                if (!key_dup || !host_dup) { free(key_dup); free(host_dup); break; }
                grown = realloc(s_ov, (s_ov_count + 1u) * sizeof(OverlayFile));
                if (!grown) { free(key_dup); free(host_dup); break; }
                s_ov = grown;
                s_ov[s_ov_count].hash = h;
                s_ov[s_ov_count].key = key_dup;
                s_ov[s_ov_count].host = host_dup;
                s_ov[s_ov_count].size = (uint32_t) size;
                s_ov[s_ov_count].mod_class = classify_overlay_key(key);
                s_ov[s_ov_count].source_prio = source_prio;
                s_ov[s_ov_count].auto_mapped = auto_mapped;
                ++s_ov_count;
            }
        }
    }
    mio_dir_close(d);
}

void melee_disc_overlay_rescan(const char* dir)
{
    overlay_fd_ensure_init();
    overlay_free();
    if (melee_cfg_int("MELEE_MODS", 1) == 0) {
        melee_disc_log("mods: disabled (MELEE_MODS=0)");
        return;
    }
    if (dir != NULL) {
        overlay_scan(dir, "", 0, 0);
    } else {
        overlay_scan(MELEE_HD_MODS_DIR, "", 0, 0);
        overlay_scan(MELEE_HD_MODS_DIR_UMA0, "", 0, 1);
        overlay_scan(MELEE_HD_OVERLAY_DIR, "", 0, 2);
    }
    overlay_finalize_mods();
    if (s_ov_count) {
        melee_disc_log("mods: %u file(s) listed (class=%s)", (unsigned) s_ov_count, mod_class_name(s_mod_class));
    }
}

uint32_t melee_disc_overlay_count(void) { return s_ov_count; }
int melee_disc_mod_class(void) { return s_mod_class; }

uint32_t melee_disc_gameplay_mod_hash(void)
{
    uint32_t h;
    if (s_mod_class < MELEE_MOD_STAGE) return 0u;
    overlay_fd_ensure_init();
    mt_mutex_lock(&s_fd_lock);
    if (!s_gameplay_mod_hash_ready) {
        s_gameplay_mod_hash = compute_gameplay_mod_hash_locked();
        s_gameplay_mod_hash_ready = 1;
        melee_disc_log("mods: computed gameplay/stage hash 0x%08x", (unsigned) s_gameplay_mod_hash);
    }
    h = s_gameplay_mod_hash;
    mt_mutex_unlock(&s_fd_lock);
    return h;
}

static const OverlayFile* overlay_find(const char* disc_path)
{
    char key[300];
    size_t n = 0;
    uint32_t i, h;
    if (s_ov_count == 0 || !disc_path) return NULL;      /* the usual case: nothing to look up, no syscall */
    while (*disc_path == '/') ++disc_path;
    if (!*disc_path || strstr(disc_path, "..")) return NULL;
    for (; *disc_path && n < sizeof(key) - 1; ++disc_path) key[n++] = (char) tolower((unsigned char) *disc_path);
    if (*disc_path != '\0') return NULL;                 /* reject overlong paths instead of silently truncating */
    key[n] = '\0';
    h = fnv1a_lower(key);
    for (i = 0; i < s_ov_count; ++i)
        if (s_ov[i].hash == h && !strcmp(s_ov[i].key, key)) return &s_ov[i];
    return NULL;
}

int melee_disc_has_overlay(const char* disc_path) { return overlay_find(disc_path) != NULL; }

const char* melee_disc_overlay_path(const char* disc_path, char* buffer, size_t size)
{
    const OverlayFile* o = overlay_find(disc_path);
    int n;
    if (!o || !buffer || size == 0) return NULL;
    n = snprintf(buffer, size, "%s", o->host);
    return n >= 0 && (size_t) n < size ? buffer : NULL;   /* never a truncated path */
}

int32_t melee_disc_overlay_find_index(const char* disc_path, uint32_t* size_out)
{
    const OverlayFile* o = overlay_find(disc_path);
    if (!o) return -1;
    if (size_out) *size_out = o->size;
    return (int32_t) (o - s_ov);
}

uint32_t melee_disc_overlay_size(uint32_t idx)
{
    return idx < s_ov_count ? s_ov[idx].size : 0u;
}

/* 8-slot LRU refcounted FD cache for overlay reads: mirrors cooked_acquire / cooked_release so up to
 * OVERLAY_MAX files of up to 2 GiB each share at most 8 open FDs with sleep/resume epoch handling. */
static int overlay_acquire(uint32_t idx, uint32_t cur_epoch, const char* host, mio_fd* fd_out, int* cached)
{
    int i, victim = -1;
    mio_fd close_list[OVERLAY_FD_CACHE];
    int nclose = 0;
    uint32_t open_epoch;
    mio_fd fd;
    overlay_fd_ensure_init();
    mt_mutex_lock(&s_fd_lock);
    if (cur_epoch > s_ov_epoch) {
        s_ov_epoch = cur_epoch;
        for (i = 0; i < OVERLAY_FD_CACHE; ++i) {
            if (s_ov_fd[i].fd < 0) continue;
            s_ov_fd[i].retired = 1;
            if (s_ov_fd[i].refs == 0u) {
                close_list[nclose++] = s_ov_fd[i].fd;
                s_ov_fd[i].fd = -1;
                s_ov_fd[i].ov = -1;
                s_ov_fd[i].retired = 0;
            }
        }
    }
    for (i = 0; i < OVERLAY_FD_CACHE; ++i) {
        if (s_ov_fd[i].ov == (int32_t) idx && !s_ov_fd[i].retired &&
            s_ov_fd[i].epoch >= cur_epoch && s_ov_fd[i].epoch >= s_ov_epoch)
        {
            s_ov_fd[i].tick = ++s_ov_fd_tick;
            ++s_ov_fd[i].refs;
            *fd_out = s_ov_fd[i].fd;
            *cached = 1;
            mt_mutex_unlock(&s_fd_lock);
            for (victim = 0; victim < nclose; ++victim) mio_close(close_list[victim]);
            return i;
        }
    }
    mt_mutex_unlock(&s_fd_lock);
    for (i = 0; i < nclose; ++i) mio_close(close_list[i]);
    nclose = 0;

    open_epoch = disc_resume_epoch();
    fd = mio_open(host);
    if (fd < 0) return -1;
    if (disc_resume_epoch() != open_epoch) {
        mio_close(fd);
        return -1;
    }

    mt_mutex_lock(&s_fd_lock);
    if (disc_resume_epoch() != open_epoch || open_epoch < s_ov_epoch) {
        mt_mutex_unlock(&s_fd_lock);
        mio_close(fd);
        return -1;
    }
    if (open_epoch > s_ov_epoch) {
        s_ov_epoch = open_epoch;
        for (i = 0; i < OVERLAY_FD_CACHE; ++i) {
            if (s_ov_fd[i].fd < 0) continue;
            s_ov_fd[i].retired = 1;
            if (s_ov_fd[i].refs == 0u) {
                close_list[nclose++] = s_ov_fd[i].fd;
                s_ov_fd[i].fd = -1;
                s_ov_fd[i].ov = -1;
                s_ov_fd[i].retired = 0;
            }
        }
    }
    for (i = 0; i < OVERLAY_FD_CACHE; ++i) {
        if (s_ov_fd[i].ov == (int32_t) idx && !s_ov_fd[i].retired && s_ov_fd[i].epoch >= open_epoch) {
            s_ov_fd[i].tick = ++s_ov_fd_tick;
            ++s_ov_fd[i].refs;
            *fd_out = s_ov_fd[i].fd;
            *cached = 1;
            mt_mutex_unlock(&s_fd_lock);
            for (victim = 0; victim < nclose; ++victim) mio_close(close_list[victim]);
            mio_close(fd);
            return i;
        }
    }
    for (i = 0; i < OVERLAY_FD_CACHE; ++i) {
        if (s_ov_fd[i].refs) continue;
        if (s_ov_fd[i].ov < 0) { victim = i; break; }
        if (s_ov_fd[i].retired) { victim = i; break; }
        if (victim < 0 || s_ov_fd[i].tick < s_ov_fd[victim].tick) victim = i;
    }
    if (victim < 0) {
        mt_mutex_unlock(&s_fd_lock);
        for (i = 0; i < nclose; ++i) mio_close(close_list[i]);
        *fd_out = fd;
        *cached = 0;
        return 0;
    }
    {
        const mio_fd old = s_ov_fd[victim].fd >= 0 ? s_ov_fd[victim].fd : -1;
        s_ov_fd[victim].ov = (int32_t) idx;
        s_ov_fd[victim].fd = fd;
        s_ov_fd[victim].tick = ++s_ov_fd_tick;
        s_ov_fd[victim].refs = 1;
        s_ov_fd[victim].epoch = open_epoch;
        s_ov_fd[victim].retired = 0;
        mt_mutex_unlock(&s_fd_lock);
        for (i = 0; i < nclose; ++i) mio_close(close_list[i]);
        if (old >= 0) mio_close(old);
    }
    *fd_out = fd;
    *cached = 1;
    return victim;
}

static void overlay_release(int slot, mio_fd fd, int cached, int invalidate)
{
    mio_fd to_close = -1;
    if (!cached) { mio_close(fd); return; }
    mt_mutex_lock(&s_fd_lock);
    if (invalidate) s_ov_fd[slot].retired = 1;
    if (s_ov_fd[slot].refs > 0u) --s_ov_fd[slot].refs;
    if (s_ov_fd[slot].retired && s_ov_fd[slot].refs == 0u && s_ov_fd[slot].fd >= 0) {
        to_close = s_ov_fd[slot].fd;
        s_ov_fd[slot].fd = -1;
        s_ov_fd[slot].ov = -1;
        s_ov_fd[slot].retired = 0;
    }
    mt_mutex_unlock(&s_fd_lock);
    if (to_close >= 0) mio_close(to_close);
}

int32_t melee_disc_overlay_read(uint32_t idx, void* out, uint32_t len, uint32_t file_offset)
{
    uint32_t ov_len, available;
    const char* host;
    if (len == 0u) return 0;
    if (!out || idx >= s_ov_count || len > 0x7FFFFFFFu) return -1;
    ov_len = s_ov[idx].size;
    host = s_ov[idx].host;
    if ((uint64_t) file_offset + (uint64_t) len > (uint64_t) ov_len + OVERLAY_MIN_XFER - 1u)
        return -1;
    available = file_offset < ov_len ? ov_len - file_offset : 0u;
    if (available > len) available = len;
    if (available > 0u) {
        const uint64_t t0 = mio_now_us();
        int attempt;
        int max_retries = disc_recently_resumed(disc_resume_epoch())
                              ? DISC_IO_RESUME_RETRIES : DISC_IO_RETRIES;
        int ok = 0;
        melee_disc_fg_begin();
        for (attempt = 0; attempt <= max_retries; ++attempt) {
            const uint32_t epoch = disc_resume_epoch();
            mio_fd fd = -1;
            int cached = 0, slot;
            uint32_t file_done = 0;
            int io_err = 0;
            int64_t got = -1;
            if (attempt > 0) disc_sleep_ms(retry_delay_ms(attempt));
            slot = overlay_acquire(idx, epoch, host, &fd, &cached);
            if (slot < 0) {
                if (disc_recently_resumed(disc_resume_epoch())) max_retries = DISC_IO_RESUME_RETRIES;
                continue;
            }
            while (file_done < available) {
                const int64_t step = mio_pread(fd, (uint8_t*) out + file_done,
                                               available - file_done,
                                               (uint64_t) file_offset + file_done);
                if (step < 0) { io_err = 1; got = step; break; }
                if (step == 0) break;
                file_done += (uint32_t) step;
            }
            if (!io_err) got = (int64_t) file_done;
            if (!io_err && file_done == available) {
                overlay_release(slot, fd, cached, 0);
                ok = 1;
                break;
            }
            overlay_release(slot, fd, cached, 1);
            if (disc_resume_epoch() != epoch || disc_recently_resumed(epoch)) {
                max_retries = DISC_IO_RESUME_RETRIES;
            } else if (got > 0) {
                /* Positive short read with no resume: genuine EOF / damaged overlay file. */
                break;
            }
            melee_disc_log("overlay pread failed idx=%u off=%u len=%u rc=%d attempt=%d/%d; reopening",
                           (unsigned) idx, (unsigned) file_offset, (unsigned) available,
                           (int) got, attempt + 1, max_retries + 1);
        }
        melee_disc_fg_end();
        if (!ok) return -1;
        atomic_fetch_add(&s_io_reads, 1);
        atomic_fetch_add(&s_io_bytes, available);
        atomic_fetch_add(&s_io_us, mio_now_us() - t0);
    }
    if (available < len) memset((uint8_t*) out + available, 0, len - available);
    return (int32_t) len;
}

int melee_disc_locate(const char* name, MeleeDiscExtent* out)
{
    const MeleeDiscFile* f;
    char ov[sizeof(out->path)];
    if (!name || !out) return -1;
    if (melee_disc_overlay_path(name, ov, sizeof(ov))) {
        snprintf(out->path, sizeof(out->path), "%s", ov);
        out->base = 0;
        out->size = overlay_find(name)->size;
        return 0;
    }
    f = melee_disc_file_by_path(name);
    if (!f || s_mode == MELEE_DISC_NONE) return -1;
    out->size = f->size;
    if (s_mode == MELEE_DISC_ISO) {
        snprintf(out->path, sizeof(out->path), "%s", s_iso_path);
        out->base = f->offset;
        return 0;
    }
    {
        const int idx = file_index(f);
        join(out->path, sizeof(out->path), s_root, s_paths[idx]);
        if (mio_size(out->path) < 0) join(out->path, sizeof(out->path), s_root, s_flat[idx]);
        out->base = 0;
        return mio_size(out->path) < 0 ? -1 : 0;
    }
}
