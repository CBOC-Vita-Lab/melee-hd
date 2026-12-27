/* melee_host32: DVD driver over a raw GALE01 .iso or an extracted folder, no nod, no threads.
 *
 * Structure follows platforms/browser/dvd.c (single-threaded: a read completes inside the call, the
 * completion callback is queued and delivered by host_dvd_deliver from the game thread), with the
 * disc source being pread() on the image or the files of an extracted tree.
 *
 * Folder layout accepted: either the Dolphin extraction (<dir>/files/..., <dir>/sys/boot.bin,
 * <dir>/sys/main.dol) or the files directly in <dir> (then the disc ID defaults to GALE01 rev 2
 * and the DOL is searched at <dir>/main.dol or <dir>/../sys/main.dol).
 */
#define _GNU_SOURCE
#include <aurora/dvd.h>
#include <dolphin/dvd.h>

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#include "host.h"

typedef struct Entry {
    u8 is_dir;
    char* name;
    u32 parent;
    u32 next; /* dir: index one past its last descendant */
    u32 off;  /* iso: disc offset */
    u32 len;
    char* path; /* folder mode */
} Entry;

static Entry* s_entries;
static u32 s_nentries;
static int s_iso_fd = -1;
static int s_is_folder;
static char s_root[4096];
static DVDDiskID s_disk_id;
static u8* s_dol;
static s32 s_dol_size;
static int s_open;
static char s_locale_ext[8];

static u32 be32(const u8* p) { return (u32)p[0] << 24 | (u32)p[1] << 16 | (u32)p[2] << 8 | p[3]; }

static int read_exact(int fd, void* dst, size_t len, off_t off) {
    u8* d = dst;
    while (len) {
        ssize_t n = pread(fd, d, len, off);
        if (n <= 0) return -1;
        d += n;
        len -= (size_t)n;
        off += n;
    }
    return 0;
}

/* ---- ISO ---- */
static int open_iso(const char* path) {
    int fd = open(path, O_RDONLY);
    if (fd < 0) {
        fprintf(stderr, "melee_host32: cannot open disc image %s: %s\n", path, strerror(errno));
        return -1;
    }
    u8 h[0x440];
    if (read_exact(fd, h, sizeof h, 0) < 0) {
        fprintf(stderr, "melee_host32: %s is too small to be a GameCube disc image\n", path);
        close(fd);
        return -1;
    }
    if (!memcmp(h, "CISO", 4) || !memcmp(h, "WIA\x01", 4) || !memcmp(h, "RVZ\x01", 4) ||
        !memcmp(h, "WBFS", 4) || !memcmp(h, "GCZ\x01", 4) || (h[0] == 0x01 && h[1] == 0xC0 && h[2] == 0x0B)) {
        fprintf(stderr, "melee_host32: %s is a compressed/container disc format; convert it to a raw .iso (e.g. with Dolphin or nodtool) or extract it to a folder\n", path);
        close(fd);
        return -1;
    }
    if (be32(h + 0x1C) != 0xC2339F3D) {
        fprintf(stderr, "melee_host32: %s has no GameCube disc magic at 0x1C (not a raw GCM/ISO)\n", path);
        close(fd);
        return -1;
    }
    if (memcmp(h, "GALE01", 6) != 0) {
        fprintf(stderr, "melee_host32: warning: disc id is %.6s, expected GALE01 (Melee NTSC-U); continuing\n", h);
    }
    memcpy(&s_disk_id, h, 32);
    u32 dol = be32(h + 0x420), fst_off = be32(h + 0x424), fst_size = be32(h + 0x428);
    if (fst_size == 0 || fst_size > 8u * 1024 * 1024) {
        fprintf(stderr, "melee_host32: bad FST size 0x%x in %s\n", fst_size, path);
        close(fd);
        return -1;
    }
    u8* fst = malloc(fst_size);
    if (!fst || read_exact(fd, fst, fst_size, fst_off) < 0) {
        fprintf(stderr, "melee_host32: cannot read the FST of %s\n", path);
        close(fd);
        return -1;
    }
    u32 n = be32(fst + 8);
    if (n == 0 || (size_t)n * 12 > fst_size) {
        fprintf(stderr, "melee_host32: corrupt FST in %s\n", path);
        close(fd);
        return -1;
    }
    s_entries = calloc(n, sizeof(Entry));
    const char* names = (const char*)fst + (size_t)n * 12;
    u32 parent_stack[64];
    u32 end_stack[64];
    int sp = 0;
    parent_stack[0] = 0;
    end_stack[0] = n;
    for (u32 i = 0; i < n; i++) {
        const u8* e = fst + (size_t)i * 12;
        u32 w0 = be32(e);
        Entry* en = &s_entries[i];
        en->is_dir = (u8)(w0 >> 24);
        if (i > 0) en->name = strdup(names + (w0 & 0xFFFFFF));
        else en->name = strdup("");
        while (sp > 0 && i >= end_stack[sp]) sp--;
        en->parent = parent_stack[sp];
        if (en->is_dir) {
            en->next = be32(e + 8);
            if (i > 0 && sp < 63) {
                sp++;
                parent_stack[sp] = i;
                end_stack[sp] = en->next;
            }
        } else {
            en->off = be32(e + 4);
            en->len = be32(e + 8);
        }
    }
    s_nentries = n;
    free(fst);
    /* DOL for the font atlas scan. Size is bounded by the FST offset (the DOL precedes it). */
    if (fst_off > dol && fst_off - dol <= 8u * 1024 * 1024) {
        s_dol_size = (s32)(fst_off - dol);
        s_dol = malloc((size_t)s_dol_size);
        if (!s_dol || read_exact(fd, s_dol, (size_t)s_dol_size, dol) < 0) {
            free(s_dol);
            s_dol = NULL;
            s_dol_size = 0;
        }
    }
    s_iso_fd = fd;
    return 0;
}

/* ---- folder ---- */
static int cmp_names(const void* a, const void* b) { return strcasecmp(*(char* const*)a, *(char* const*)b); }

static u32 scan_dir(const char* dirpath, u32 parent, u32* count, u32* cap) {
    DIR* d = opendir(dirpath);
    if (!d) return 0;
    char** names = NULL;
    size_t n = 0, nc = 0;
    struct dirent* de;
    while ((de = readdir(d))) {
        if (de->d_name[0] == '.') continue;
        if (n == nc) names = realloc(names, (nc = nc ? nc * 2 : 64) * sizeof(char*));
        names[n++] = strdup(de->d_name);
    }
    closedir(d);
    qsort(names, n, sizeof(char*), cmp_names);
    for (size_t i = 0; i < n; i++) {
        char full[4096];
        snprintf(full, sizeof full, "%s/%s", dirpath, names[i]);
        struct stat st;
        if (stat(full, &st) < 0) { free(names[i]); continue; }
        if (*count == *cap) {
            *cap *= 2;
            s_entries = realloc(s_entries, (size_t)*cap * sizeof(Entry));
        }
        u32 idx = (*count)++;
        Entry* e = &s_entries[idx];
        memset(e, 0, sizeof *e);
        e->name = names[i];
        e->parent = parent;
        if (S_ISDIR(st.st_mode)) {
            e->is_dir = 1;
            scan_dir(full, idx, count, cap);
            s_entries[idx].next = *count;
        } else {
            e->len = (u32)st.st_size;
            e->path = strdup(full);
        }
    }
    free(names);
    return 0;
}

static int open_folder(const char* path) {
    char files[4096];
    struct stat st;
    snprintf(files, sizeof files, "%s/files", path);
    const char* root = (stat(files, &st) == 0 && S_ISDIR(st.st_mode)) ? files : path;
    u32 cap = 2048, count = 1;
    s_entries = calloc(cap, sizeof(Entry));
    s_entries[0].is_dir = 1;
    s_entries[0].name = strdup("");
    scan_dir(root, 0, &count, &cap);
    s_entries[0].next = count;
    s_nentries = count;
    if (count < 2) {
        fprintf(stderr, "melee_host32: folder %s contains no files\n", path);
        return -1;
    }
    s_is_folder = 1;
    snprintf(s_root, sizeof s_root, "%s", root);
    /* disc id */
    char b[4096];
    snprintf(b, sizeof b, "%s/sys/boot.bin", path);
    FILE* f = fopen(b, "rb");
    if (f) {
        if (fread(&s_disk_id, 32, 1, f) != 1) memset(&s_disk_id, 0, sizeof s_disk_id);
        fclose(f);
    } else {
        memcpy(&s_disk_id, "GALE01\x00\x02", 8); /* GALE01, rev 2 (v1.02) */
    }
    const char* dols[] = {"%s/sys/main.dol", "%s/main.dol", "%s/../sys/main.dol"};
    for (int i = 0; i < 3 && !s_dol; i++) {
        snprintf(b, sizeof b, dols[i], path);
        f = fopen(b, "rb");
        if (!f) continue;
        fseek(f, 0, SEEK_END);
        long sz = ftell(f);
        fseek(f, 0, SEEK_SET);
        if (sz > 0 && sz <= 8 * 1024 * 1024) {
            s_dol = malloc((size_t)sz);
            if (s_dol && fread(s_dol, 1, (size_t)sz, f) == (size_t)sz) s_dol_size = (s32)sz;
            else { free(s_dol); s_dol = NULL; }
        }
        fclose(f);
    }
    return 0;
}

/* returns 0 on success; on failure a clear message was printed to stderr */
int host_disc_open(const char* path) {
    if (!path || !path[0]) {
        fprintf(stderr, "melee_host32: no disc given. Pass a GALE01 .iso or an extracted folder as the "
                        "first argument or set MELEE_DISC.\n");
        return -1;
    }
    struct stat st;
    if (stat(path, &st) < 0) {
        fprintf(stderr, "melee_host32: disc path %s does not exist (%s). The game disc is not part of "
                        "this repository; supply your own GALE01 image.\n", path, strerror(errno));
        return -1;
    }
    int rc = S_ISDIR(st.st_mode) ? open_folder(path) : open_iso(path);
    if (rc == 0) {
        s_open = 1;
        host_log("disc: %s (%s), %u FST entries, id %.4s", path, s_is_folder ? "folder" : "iso", s_nentries, s_disk_id.gameName);
    }
    return rc;
}

bool aurora_dvd_open(const char* path) { return host_disc_open(path) == 0; }
void aurora_dvd_close(void) {}
void aurora_dvd_set_locale_extension(const char* ext) {
    snprintf(s_locale_ext, sizeof s_locale_ext, "%s", ext ? ext : "");
}
s32 aurora_dvd_base_entry_count(void) { return (s32)s_nentries; }
int aurora_dvd_inflight(void) { return host_dvd_pending(); }
const u8* DVDGetDOLLocation(s32* n) { *n = s_dol_size; return s_dol; }
const u8* host_disc_dol(s32* n) { return DVDGetDOLLocation(n); }

/* ---- DVD API ---- */
typedef struct Completion {
    struct Completion* next;
    DVDFileInfo* file;
    DVDCallback callback;
    int result;
} Completion;
static Completion *s_head, *s_tail;

int host_dvd_pending(void) {
    int n = 0;
    for (const Completion* c = s_head; c; c = c->next) n++;
    return n;
}

void host_dvd_deliver(void) {
    static int delivering;
    if (delivering) return;
    delivering = 1;
    Completion* end = s_tail;
    while (s_head) {
        Completion* c = s_head;
        s_head = c->next;
        if (!s_head) s_tail = NULL;
        c->file->cb.state = c->result < 0 ? DVD_STATE_FATAL_ERROR : DVD_STATE_END;
        if (c->callback) c->callback(c->result, c->file);
        int last = c == end;
        free(c);
        if (last) break;
    }
    delivering = 0;
}

void DVDInit(void) {}
DVDDiskID* DVDGetCurrentDiskID(void) { return &s_disk_id; }
BOOL DVDCheckDisk(void) { return s_open ? TRUE : FALSE; }
s32 DVDGetDriveStatus(void) {
    host_deliver();
    return s_open ? DVD_STATE_END : DVD_STATE_NO_DISK;
}

static int find_child(u32 dir, const char* name, size_t nlen) {
    u32 end = s_entries[dir].next;
    for (u32 i = dir + 1; i < end;) {
        const Entry* e = &s_entries[i];
        if (strlen(e->name) == nlen && strncasecmp(e->name, name, nlen) == 0) return (int)i;
        i = e->is_dir ? e->next : i + 1;
    }
    return -1;
}

static s32 convert_path(const char* path) {
    if (!s_open || !path) return -1;
    u32 cur = 0;
    const char* p = path;
    while (*p) {
        while (*p == '/') p++;
        if (!*p) break;
        const char* q = p;
        while (*q && *q != '/') q++;
        size_t n = (size_t)(q - p);
        if (n == 1 && p[0] == '.') {
        } else if (n == 2 && p[0] == '.' && p[1] == '.') {
            cur = s_entries[cur].parent;
        } else {
            if (!s_entries[cur].is_dir) return -1;
            int i = find_child(cur, p, n);
            if (i < 0) return -1;
            cur = (u32)i;
        }
        p = q;
    }
    return (s32)cur;
}

s32 DVDConvertPathToEntrynum(const char* path) {
    s32 r = convert_path(path);
    if (r < 0 && s_locale_ext[0] && path) {
        size_t n = strlen(path);
        if (n > 4 && (!strcasecmp(path + n - 4, ".usd") || !strcasecmp(path + n - 4, ".dat"))) {
            char alt[1024];
            if (n < sizeof alt - 8) {
                memcpy(alt, path, n - 3);
                snprintf(alt + n - 3, sizeof alt - (n - 3), "%s", s_locale_ext);
                r = convert_path(alt);
            }
        }
    }
    if (r < 0 && path) {
        static int shown;
        if (shown++ < 20) fprintf(stderr, "[host] disc: no file %s\n", path);
    }
    return r;
}

BOOL DVDFastOpen(s32 n, DVDFileInfo* f) {
    if (!s_open || n < 0 || (u32)n >= s_nentries || s_entries[n].is_dir) return FALSE;
    memset(f, 0, sizeof *f);
    f->startAddr = s_is_folder ? (u32)n : s_entries[n].off;
    f->length = s_entries[n].len;
    f->cb.state = DVD_STATE_END;
    return TRUE;
}

BOOL DVDOpen(const char* name, DVDFileInfo* f) {
    s32 n = DVDConvertPathToEntrynum(name);
    return n < 0 ? FALSE : DVDFastOpen(n, f);
}

BOOL DVDClose(DVDFileInfo* f) {
    f->cb.state = DVD_STATE_END;
    return TRUE;
}

static unsigned long long s_bytes_read;
unsigned long long host_disc_bytes_read(void) { return s_bytes_read; }

static s32 read_file(DVDFileInfo* f, void* p, s32 n, s32 off) {
    if (n < 0 || off < 0 || (u32)off > f->length) return -1;
    u32 actual = (u32)n;
    if (actual > f->length - (u32)off) actual = f->length - (u32)off;
    if (actual) {
        if (s_is_folder) {
            const Entry* e = &s_entries[f->startAddr];
            int fd = open(e->path, O_RDONLY);
            if (fd < 0 || read_exact(fd, p, actual, off) < 0) {
                if (fd >= 0) close(fd);
                return -1;
            }
            close(fd);
        } else if (read_exact(s_iso_fd, p, actual, (off_t)f->startAddr + off) < 0) {
            return -1;
        }
    }
    s_bytes_read += actual;
    if (actual < (u32)n) memset((char*)p + actual, 0, (u32)n - actual);
    f->cb.transferredSize = (u32)n;
    host_gx_notify_write(p, (size_t)n); /* GPU-visible memory rewritten in place (GX cache coherence, see sdk-gx README) */
    return n;
}

BOOL DVDReadAsyncPrio(DVDFileInfo* f, void* p, s32 n, s32 o, DVDCallback cb, s32 prio) {
    (void)prio;
    int r = read_file(f, p, n, o);
    Completion* c = malloc(sizeof *c);
    if (!c) abort();
    c->next = NULL;
    c->file = f;
    c->callback = cb;
    c->result = r;
    if (s_tail) s_tail->next = c; else s_head = c;
    s_tail = c;
    f->cb.state = DVD_STATE_BUSY;
    return r >= 0;
}

s32 DVDReadPrio(DVDFileInfo* f, void* p, s32 n, s32 o, s32 prio) {
    (void)prio;
    s32 r = read_file(f, p, n, o);
    f->cb.state = r < 0 ? DVD_STATE_FATAL_ERROR : DVD_STATE_END;
    return r;
}

s32 DVDGetFileInfoStatus(const DVDFileInfo* f) { return f->cb.state; }
