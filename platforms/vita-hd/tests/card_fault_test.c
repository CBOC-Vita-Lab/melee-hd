/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Power-loss and I/O-error test of card.c + vita_safe_replace.h, built with -D__vita__ against a fake sceIo so the console's own code path runs
 * (on the console sceIoRename does not replace an existing file, unlike the POSIX branch of the other card tests).
 *
 * For every operation and every mutating I/O call N inside it (open-for-write, write, sync, close, rename, remove):
 *   power   the power is cut at call N: a write is left half done, unsynced files are emptied, every later call does nothing;
 *   fail    call N alone fails (card glitch), the game carries on;
 *   full    call N and every later write/open-for-write fail (card full);
 * then the card is started again in a new process and each save must read back as its old or its new contents (never lost, never mixed),
 * and when the operation reported success it must be the new contents.  A second sweep cuts the power again during that recovery. */
#define __vita__ 1
#include <dirent.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <psp2/io/dirent.h>
#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>

/* ---- fake sceIo with fault injection ---- */
enum { F_NONE, F_POWER, F_ONCE, F_FULL };
static int f_mode, f_at, f_count, f_dead, f_full;
static int f_unsynced[1024];   /* fds opened for writing and not yet synced */
static char f_path[1024][320];

/* 0 = do it, 1 = fail / do nothing, 2 = power is cut in the middle of this call */
static int f_step(int allocates)
{
    if (f_dead) return 1;
    ++f_count;
    if (f_mode != F_NONE && f_count == f_at) {
        if (f_mode == F_POWER) return 2;
        if (f_mode == F_FULL) f_full = 1;
        return 1;
    }
    if (f_full && allocates) return 1;
    return 0;
}
static void f_die(void)
{
    f_dead = 1;
    for (int fd = 0; fd < 1024; ++fd)
        if (f_unsynced[fd]) { if (truncate(f_path[fd], 0) != 0) { } f_unsynced[fd] = 0; }
}

SceUID sceIoOpen(const char* path, int flags, int mode)
{
    int fd, wr = (flags & SCE_O_WRONLY) != 0;
    if (f_dead) return -1;
    if (wr) {
        const int s = f_step(1);
        if (s == 2) { f_die(); return -1; }
        if (s) return -1;
    }
    fd = open(path, wr ? O_WRONLY | ((flags & SCE_O_CREAT) ? O_CREAT : 0) | ((flags & SCE_O_TRUNC) ? O_TRUNC : 0) : O_RDONLY, mode);
    if (fd >= 0 && fd < 1024 && wr) { f_unsynced[fd] = 1; snprintf(f_path[fd], sizeof f_path[fd], "%s", path); }
    return fd;
}
SceSSize sceIoWrite(SceUID fd, const void* data, SceSize n)
{
    const int s = f_step(1);
    if (s == 2) { if (write(fd, data, n / 2) < 0) { } f_die(); return -1; }
    if (s) return -1;
    return (SceSSize) write(fd, data, n);
}
SceSSize sceIoRead(SceUID fd, void* data, SceSize n) { return f_dead ? -1 : (SceSSize) read(fd, data, n); }
SceSSize sceIoPread(SceUID fd, void* data, SceSize n, SceOff off) { return f_dead ? -1 : (SceSSize) pread(fd, data, n, (off_t) off); }
int sceIoSyncByFd(SceUID fd, int flag)
{
    const int s = f_step(1);
    (void) flag;
    if (s == 2) { f_die(); return -1; }
    if (s) return (int) 0x80010005;   /* EIO */
    if (fd >= 0 && fd < 1024) f_unsynced[fd] = 0;
    return 0;
}
int sceIoClose(SceUID fd)
{
    int was_writer = fd >= 0 && fd < 1024 && f_path[fd][0] != '\0';
    int s = 0;
    if (was_writer && !f_dead) s = f_step(0);
    if (s == 2) f_die();
    if (fd >= 0 && fd < 1024) { f_path[fd][0] = '\0'; if (!s) f_unsynced[fd] = 0; }
    close(fd);
    return s || f_dead ? -1 : 0;
}
int sceIoRename(const char* from, const char* to)
{
    struct stat st;
    const int s = f_step(0);
    if (s == 2) { f_die(); return -1; }
    if (s) return -1;
    if (stat(to, &st) == 0) return -1;   /* the console refuses to overwrite */
    return rename(from, to) == 0 ? 0 : -1;
}
int sceIoRemove(const char* path)
{
    const int s = f_step(0);
    if (s == 2) { f_die(); return -1; }
    if (s) return -1;
    return unlink(path) == 0 ? 0 : -1;
}
int sceIoGetstat(const char* path, SceIoStat* out)
{
    struct stat st;
    if (f_dead || stat(path, &st) != 0) return -1;
    memset(out, 0, sizeof *out);
    out->st_size = st.st_size;
    out->st_mode = S_ISDIR(st.st_mode) ? SCE_S_IFDIR : SCE_S_IFREG;
    return 0;
}
int sceIoMkdir(const char* path, int mode) { return mkdir(path, (mode_t) mode); }
SceOff sceIoLseek(SceUID fd, SceOff off, int whence) { return f_dead ? -1 : (SceOff) lseek(fd, (off_t) off, whence == SCE_SEEK_END ? SEEK_END : whence == SCE_SEEK_CUR ? SEEK_CUR : SEEK_SET); }
static DIR* f_dirs[8];
SceUID sceIoDopen(const char* path)
{
    for (int i = 0; !f_dead && i < 8; ++i)
        if (f_dirs[i] == NULL) return (f_dirs[i] = opendir(path)) != NULL ? i + 1 : -1;
    return -1;
}
int sceIoDread(SceUID d, SceIoDirent* out)
{
    struct dirent* e = f_dead ? NULL : readdir(f_dirs[d - 1]);
    if (f_dead) return -1;
    if (e == NULL) return 0;
    snprintf(out->d_name, sizeof out->d_name, "%s", e->d_name);
    return 1;
}
int sceIoDclose(SceUID d) { closedir(f_dirs[d - 1]); f_dirs[d - 1] = NULL; return 0; }

static uint64_t f_clock = 1000000u;
uint64_t sceKernelGetProcessTimeWide(void) { return f_clock += 100u; }
int sceKernelDelayThread(unsigned us) { f_clock += us; return 0; }
int sceKernelExitProcess(int code) { _exit(40 + (code & 7)); }
uint32_t melee_vita_resume_epoch(void) { return 0; }
int melee_bootui_error(int err, const char* detail, int can_continue) { (void) err; (void) detail; (void) can_continue; return 1; }

/* newlib on the console: rename() is remove(destination) + sceIoRename() */
static int fi_remove(const char* path) { return sceIoRemove(path); }
static int fi_rename(const char* from, const char* to) { (void) sceIoRemove(to); return sceIoRename(from, to); }
#define remove(p) fi_remove(p)
#define rename(a, b) fi_rename(a, b)
#include "../src/card.c"
#undef remove
#undef rename

/* ---- the scenarios ---- */
#define SZ (5u * 8192u)
#define SZB (2u * 8192u)
static u8 A_old[SZ], A_new[SZ], B_data[SZB];
static int s_reported_ok;   /* the operation told the game it succeeded */

static void fill(void)
{
    for (unsigned i = 0; i < SZ; ++i) { A_old[i] = (u8) (i * 7u + i / 8192u); A_new[i] = (u8) (i < 8192u ? A_old[i] : i * 11u + 5u); }
    for (unsigned i = 0; i < SZB; ++i) B_data[i] = (u8) (i * 3u + 9u);
}
static void wipe(void)
{
    if (system("rm -rf '" MELEE_HD_ROOT "' && mkdir -p '" MELEE_HD_ROOT "'") != 0) exit(2);
}
static int make_file(const char* name, const u8* data, u32 n)
{
    CARDFileInfo fi;
    CARDStat st;
    if (CARDCreate(0, name, n, &fi) != CARD_RESULT_READY) return 0;
    if (CARDWrite(&fi, data, (s32) n, 0) != CARD_RESULT_READY || CARDClose(&fi) != CARD_RESULT_READY) return 0;
    if (CARDGetStatus(0, fi.fileNo, &st) != CARD_RESULT_READY) return 0;
    st.iconAddr = 0x1000;
    st.commentAddr = 0;
    return CARDSetStatus(0, fi.fileNo, &st) == CARD_RESULT_READY;
}

enum { OP_WRITE, OP_POLL, OP_SUSPEND, OP_CREATE, OP_DELETE, OP_STATUS, OP_RENAME, OP_N };
static const char* k_op[OP_N] = { "write+close", "write+idle poll", "write+suspend flush", "create", "delete", "set status", "rename" };

static void run_op(int op)
{
    CARDFileInfo fi;
    CARDStat st;
    switch (op) {
    case OP_WRITE:
        if (CARDOpen(0, "MeleeMain", &fi) != CARD_RESULT_READY) return;
        if (CARDWrite(&fi, A_new, SZ, 0) != CARD_RESULT_READY) return;
        s_reported_ok = CARDClose(&fi) == CARD_RESULT_READY;
        f_clock += 10000000u;
        melee_vita_card_poll();   /* the delayed .gci mirror, under the same faults */
        break;
    case OP_POLL:
        if (CARDOpen(0, "MeleeMain", &fi) != CARD_RESULT_READY) return;
        if (CARDWrite(&fi, A_new, SZ, 0) != CARD_RESULT_READY) return;
        for (int i = 0; i < 4 && melee_vita_card_busy(); ++i) { f_clock += 70000000u; melee_vita_card_poll(); }
        s_reported_ok = !melee_vita_card_busy();
        break;
    case OP_SUSPEND:
        if (CARDOpen(0, "MeleeMain", &fi) != CARD_RESULT_READY) return;
        if (CARDWrite(&fi, A_new, SZ, 0) != CARD_RESULT_READY) return;
        melee_vita_card_flush_suspend();
        s_reported_ok = !melee_vita_card_busy();
        melee_vita_card_poll();
        break;
    case OP_CREATE: s_reported_ok = CARDCreate(0, "Snapshot", SZB, &fi) == CARD_RESULT_READY; break;
    case OP_DELETE: s_reported_ok = CARDDelete(0, "Other") == CARD_RESULT_READY; break;
    case OP_STATUS:
        if (CARDOpen(0, "MeleeMain", &fi) != CARD_RESULT_READY || CARDGetStatus(0, fi.fileNo, &st) != CARD_RESULT_READY) return;
        st.iconAddr = 0x2000;
        s_reported_ok = CARDSetStatus(0, fi.fileNo, &st) == CARD_RESULT_READY;
        break;
    case OP_RENAME: s_reported_ok = CARDRename(0, "MeleeMain", "MeleeRenamed") == CARD_RESULT_READY; break;
    }
}

/* 1 present with exactly this content, 0 absent, -1 present but unreadable or different */
static int has(const char* name, const u8* data, u32 n)
{
    static u8 back[SZ];
    CARDFileInfo fi;
    CARDStat st;
    if (CARDOpen(0, name, &fi) != CARD_RESULT_READY) return 0;
    if (CARDGetStatus(0, fi.fileNo, &st) != CARD_RESULT_READY || st.length != n) return -1;
    if (CARDRead(&fi, back, (s32) n, 0) != CARD_RESULT_READY) return -1;
    return memcmp(back, data, n) == 0 ? 1 : -1;
}

/* a .gci mirror, when present, holds a whole old or new save (never a torn one) */
static int gci_sound(void)
{
    static u8 buf[0x40 + SZ + 1];
    FILE* f = fopen(MELEE_HD_SAVE_DIR "/export/MeleeMain.gci", "rb");
    size_t n;
    if (f == NULL) return 1;
    n = fread(buf, 1, sizeof buf, f);
    fclose(f);
    return n == 0x40 + SZ && (memcmp(buf + 0x40, A_old, SZ) == 0 || memcmp(buf + 0x40, A_new, SZ) == 0);
}

/* after a restart: 0 = as it must be */
static int verify(int op, int reported_ok)
{
    int old_ok, new_ok, b;
    if (s_read_only) return 1;
    if (!gci_sound()) return 11;
    old_ok = has("MeleeMain", A_old, SZ) == 1;
    new_ok = has("MeleeMain", A_new, SZ) == 1;
    b = has("Other", B_data, SZB);
    if (op != OP_DELETE && b != 1) return 2;                       /* an untouched save must survive */
    if (op == OP_DELETE && b < 0) return 3;
    if (op == OP_DELETE && reported_ok && b != 0) return 4;
    if (op == OP_WRITE || op == OP_POLL || op == OP_SUSPEND) {
        if (!old_ok && !new_ok) return 5;
        if (reported_ok && !new_ok) return 6;
    } else if (op == OP_RENAME) {
        const int moved = has("MeleeRenamed", A_old, SZ);
        if (!((old_ok && moved == 0) || (moved == 1 && has("MeleeMain", A_old, SZ) == 0))) return 7;
        if (reported_ok && moved != 1) return 8;
    } else if (!old_ok) {
        return 9;
    }
    if (op == OP_CREATE && reported_ok) {
        CARDFileInfo fi;
        if (CARDOpen(0, "Snapshot", &fi) != CARD_RESULT_READY) return 10;
    }
    return 0;
}

static int child_status(pid_t pid)
{
    int st = 0;
    if (waitpid(pid, &st, 0) != pid || !WIFEXITED(st)) return 99;
    return WEXITSTATUS(st);
}

/* exit: bit 0 = reported ok, bit 1 = the operation made fewer than N calls (sweep done) */
static int do_op(int op, int mode, int at)
{
    const pid_t pid = fork();
    if (pid == 0) {
        CARDInit("GALE", "01");
        f_mode = mode; f_at = at; f_count = 0;
        run_op(op);
        _exit((s_reported_ok ? 1 : 0) | (f_count < at ? 2 : 0));
    }
    return child_status(pid);
}

static int do_check(int op, int ok, int recovery_cut)
{
    pid_t pid = fork();
    if (pid == 0) {
        if (recovery_cut) { f_mode = F_POWER; f_at = recovery_cut; f_count = 0; }
        CARDInit("GALE", "01");
        if (recovery_cut) {
            (void) verify(op, ok);   /* reading is what recovers a slot */
            _exit(f_count < recovery_cut ? 50 : 0);
        }
        _exit(verify(op, ok));
    }
    return child_status(pid);
}

#define SH(cmd) do { if (system(cmd) != 0) { fprintf(stderr, "card_fault_test: command failed: %s\n", cmd); return 2; } } while (0)

/* CARDInit itself under power cuts: a damaged index being rebuilt, and a .gci import replacing a save.  what: 0 = rebuild, 1 = import */
static int init_sweep(int what, int* cases)
{
    int failures = 0;
    for (int at = 1; at < 400; ++at) {
        pid_t pid;
        int done, bad;
        SH("rm -rf '" MELEE_HD_ROOT "' && cp -a '" MELEE_HD_ROOT ".base' '" MELEE_HD_ROOT "'");
        if (what == 0) SH("printf x > '" MELEE_HD_SAVE_DIR "/card.index' && printf x > '" MELEE_HD_SAVE_DIR "/card.index.bak'");
        else SH("mkdir -p '" MELEE_HD_SAVE_DIR "/import' && cp '" MELEE_HD_ROOT ".newgci' '" MELEE_HD_SAVE_DIR "/import/MeleeMain.gci'");
        pid = fork();
        if (pid == 0) {
            f_mode = F_POWER; f_at = at; f_count = 0;
            CARDInit("GALE", "01");
            _exit(f_count < at ? 2 : 0);
        }
        done = child_status(pid);
        ++*cases;
        pid = fork();
        if (pid == 0) {
            CARDInit("GALE", "01");
            if (s_read_only) _exit(1);
            if (has("Other", B_data, SZB) != 1) _exit(2);
            if (what == 0) _exit(has("MeleeMain", A_old, SZ) == 1 ? 0 : 3);
            /* the import is still waiting after an early cut, so this start finishes it */
            if (has("MeleeMain", A_new, SZ) != 1) _exit(4);
            /* and the replaced save is still on the card, as the .gci kept aside */
            {
                static u8 buf[0x40 + SZ];
                FILE* g = fopen(MELEE_HD_SAVE_DIR "/export/MeleeMain.gci.before-import", "rb");
                size_t n = g != NULL ? fread(buf, 1, sizeof buf, g) : 0;
                if (g != NULL) fclose(g);
                _exit(n == sizeof buf && memcmp(buf + 0x40, A_old, SZ) == 0 ? 0 : 5);
            }
        }
        bad = child_status(pid);
        if (bad && failures++ < 10) fprintf(stderr, "FAIL %s, power cut at I/O call %d of the start: check %d\n", what ? "import" : "index rebuild", at, bad);
        if (done == 2) break;
    }
    return failures;
}

/* export/*.gci -> a new card's import folder -> the same bytes and directory entry */
static int round_trip(void)
{
    pid_t pid = fork();
    if (pid == 0) {
        CARDStat st;
        CARDFileInfo fi;
        CARDInit("GALE", "01");
        if (has("MeleeMain", A_old, SZ) != 1 || has("Other", B_data, SZB) != 1) _exit(1);
        if (CARDOpen(0, "MeleeMain", &fi) != CARD_RESULT_READY || CARDGetStatus(0, fi.fileNo, &st) != CARD_RESULT_READY) _exit(2);
        _exit(st.iconAddr == 0x1000 && st.commentAddr == 0 && st.length == SZ && memcmp(st.gameName, "GALE", 4) == 0 ? 0 : 3);
    }
    return child_status(pid);
}

int main(void)
{
    int failures = 0, cases = 0;
    fill();
    wipe();
    {
        const pid_t pid = fork();
        if (pid == 0) {
            CARDInit("GALE", "01");
            /* twice, so that .bak copies exist as they do on a card in use */
            _exit(make_file("MeleeMain", A_old, SZ) && make_file("Other", B_data, SZB) ? 0 : 1);
        }
        if (child_status(pid) != 0) { fprintf(stderr, "card_fault_test: setup failed\n"); return 1; }
    }
    if (system("rm -rf '" MELEE_HD_ROOT ".base' && cp -a '" MELEE_HD_ROOT "' '" MELEE_HD_ROOT ".base'") != 0) return 2;
    /* the .gci of the newer save, made on a second card */
    SH("cp '" MELEE_HD_SAVE_DIR "/export/MeleeMain.gci' '" MELEE_HD_ROOT ".oldgci'");
    {
        const pid_t pid = fork();
        if (pid == 0) {
            CARDInit("GALE", "01");
            run_op(OP_WRITE);
            _exit(s_reported_ok ? 0 : 1);
        }
        if (child_status(pid) != 0) return 1;
    }
    SH("cp '" MELEE_HD_SAVE_DIR "/export/MeleeMain.gci' '" MELEE_HD_ROOT ".newgci'");
    for (int what = 0; what < 2; ++what) failures += init_sweep(what, &cases);
    SH("rm -rf '" MELEE_HD_ROOT "' && mkdir -p '" MELEE_HD_SAVE_DIR "/import' && cp '" MELEE_HD_ROOT ".base/save/export/'*.gci '" MELEE_HD_SAVE_DIR "/import/'");
    if (round_trip() != 0) { fprintf(stderr, "FAIL: .gci export -> import round trip\n"); ++failures; }
    for (int op = 0; op < OP_N; ++op) {
        for (int mode = F_POWER; mode <= F_FULL; ++mode) {
            for (int at = 1; at < 400; ++at) {
                int r, bad;
                if (system("rm -rf '" MELEE_HD_ROOT "' && cp -a '" MELEE_HD_ROOT ".base' '" MELEE_HD_ROOT "'") != 0) return 2;
                r = do_op(op, mode, at);
                if (r > 3) { fprintf(stderr, "FAIL %s mode %d call %d: the operation process died (%d)\n", k_op[op], mode, at, r); ++failures; break; }
                ++cases;
                bad = do_check(op, r & 1, 0);
                if (bad == 0) bad = do_check(op, r & 1, 0);   /* and once more: recovery must be stable */
                if (bad && failures++ < 30) fprintf(stderr, "FAIL %s, %s at I/O call %d (reported %s): check %d\n", k_op[op],
                                                    mode == F_POWER ? "power cut" : mode == F_ONCE ? "one error" : "card full", at, r & 1 ? "ok" : "failure", bad);
                if (r & 2) break;
            }
        }
        /* a second power cut during the recovery from the first */
        for (int at = 1; at < 400; ++at) {
            int r = 0;
            for (int cut = 1; cut < 40; ++cut) {
                int c, bad;
                if (system("rm -rf '" MELEE_HD_ROOT "' && cp -a '" MELEE_HD_ROOT ".base' '" MELEE_HD_ROOT "'") != 0) return 2;
                r = do_op(op, F_POWER, at);
                c = do_check(op, 0, cut);
                ++cases;
                bad = do_check(op, r & 1, 0);
                if (bad && failures++ < 30) fprintf(stderr, "FAIL %s, power cut at call %d then at recovery call %d: check %d\n", k_op[op], at, cut, bad);
                if (c == 50) break;
            }
            if (r & 2) break;
        }
    }
    if (system("rm -rf '" MELEE_HD_ROOT "' '" MELEE_HD_ROOT ".base' '" MELEE_HD_ROOT ".oldgci' '" MELEE_HD_ROOT ".newgci'") != 0) return 2;
    if (failures) { fprintf(stderr, "card_fault_test: %d FAILED of %d cases\n", failures, cases); return 1; }
    printf("card: %d power-loss / I/O-error / card-full cases, every save survives\n", cases);
    return 0;
}
