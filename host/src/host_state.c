/* Determinism probe (MELEE_HOST_STATE=1): folds each fight frame's fighter state (the fields frame_checksum() uses, exact bits)
 * into one running FNV-1a-64 and logs it every 300 frames and at exit. Same binary semantics -> same hash. */
#include "host.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <execinfo.h>
#include <signal.h>
#include <unistd.h>
#include "pc/compat.h"
#include <melee/gm/forward.h>
#include <melee/gm/types.h>
#include <melee/ft/fighter.h>
#include <melee/ft/inlines.h>
#include <melee/pl/player.h>
#include <sysdolphin/baselib/random.h>
#include <melee/cm/camera.h>
#include <melee/if/ifmagnify.h>
#include <melee/lb/lbvector.h>
#include <sysdolphin/baselib/cobj.h>
#include <melee/it/types.h>
#include <melee/it/inlines.h>
#include <melee/it/forward.h>
#include <sysdolphin/baselib/gobjplink.h>

extern struct GameSceneInfo* gm_804D6720;
static unsigned long long s_h = 1469598103934665603ull;
static int s_on = -1, s_fight_frames;
static void fold(const void* p, size_t n) {
    const unsigned char* b = (const unsigned char*)p;
    for (size_t i = 0; i < n; i++) { s_h ^= b[i]; s_h *= 1099511628211ull; }
}
/* MELEE_HOST_WING="<f0>:<f1>:<slot>:<px>": from frame f0 to f1 pin fighter <slot> horizontally so that Melee's own 640-wide projection puts it at
 * pixel <px> (640+ = outside the original 4:3 picture, inside a 16:9 one), then log what the game decides about it every frame:
 * wing f<frame> slot<n> px=<screen x> offscreen=<fighter flag> mag=<magnifier / offscreen-damage bit> dmg=<percent>. Test hook only. */
static void wing_probe(unsigned frame) {
    static int parsed = -1;
    static unsigned f0, f1; static int slot; static float target;
    if (parsed < 0) {
        const char* e = getenv("MELEE_HOST_WING");
        parsed = e && sscanf(e, "%u:%u:%d:%f", &f0, &f1, &slot, &target) == 4;
    }
    if (!parsed || frame < f0 || frame > f1 + 4) return;
    HSD_GObj* g = Player_GetEntity(slot);
    HSD_GObj* cam = Camera_80030A50();
    if (g == NULL || cam == NULL || g->classifier != HSD_GOBJ_CLASS_FIGHTER) return;
    Fighter* fp = GET_FIGHTER(g);
    if (frame <= f1) {
        Vec3 p = fp->x890_cameraBox->bone_pos, q, r;
        float dx = 0.0f;
        for (int it = 0; it < 3; it++) {
            Vec3 a = p, b = p; a.x += dx; b.x += dx + 1.0f;
            if (!lbVector_WorldToScreen(GET_COBJ(cam), &a, &q, 1) || !lbVector_WorldToScreen(GET_COBJ(cam), &b, &r, 1)) break;
            float per = r.x - q.x;
            if (per > -0.001f && per < 0.001f) break;
            dx += (target - q.x) / per;
        }
        fp->cur_pos.x += dx; fp->prev_pos.x += dx;
        fp->coll_data.cur_pos.x += dx; fp->coll_data.prev_pos.x += dx; fp->coll_data.last_pos.x += dx;
    }
    host_log("wing f%u slot%d px=%d offscreen=%d mag=%d dmg=%.0f", frame, slot, (int)fp->x2188.x, (int)fp->x221F_b0,
             (int)ifMagnify_802FC998(slot), (double)fp->dmg.x1830_percent);
}

/* MELEE_HOST_POS="<slot>:<f0>:<f1>[:<step>]": log fighter <slot>'s x, y, motion id and the stick the game saw every 5 frames from f0 to f1. */
static void pos_probe(unsigned frame) {
    static int parsed = -1, slot; static unsigned f0, f1, step = 5;
    if (parsed < 0) { const char* e = getenv("MELEE_HOST_POS"); unsigned st = 0; int n = e ? sscanf(e, "%d:%u:%u:%u", &slot, &f0, &f1, &st) : 0; parsed = n >= 3; if (n == 4 && st) step = st; }
    if (!parsed || frame < f0 || frame > f1 || frame % step) return;
    HSD_GObj* g = Player_GetEntity(slot);
    if (g == NULL || g->classifier != HSD_GOBJ_CLASS_FIGHTER) return;
    const Fighter* fp = GET_FIGHTER(g);
    host_log("pos f%u slot%d face=%d anim=%.1f x=%.3f y=%.3f motion=%d stick=%.3f,%.3f cstick=%.3f,%.3f", frame, slot, (int)fp->facing_dir, (double)fp->cur_anim_frame, (double)fp->cur_pos.x,
             (double)fp->cur_pos.y, (int)fp->motion_id, (double)fp->input.lstick[0].x, (double)fp->input.lstick[0].y,
             (double)fp->input.cstick[0].x, (double)fp->input.cstick[0].y);
}

/* MELEE_HOST_SIMHASH=<file>: per-frame simulation state hash for parity tests (tools/simhash/run_matrix.sh): one line per fight frame
 * "f<frame> <hash>" where hash covers the RNG seed, EVERY fighter in the fighter list (so Nana and other sub fighters too: kind, slot,
 * motion, animation frame, positions, velocities, facing, percent, shield, hitlag, airborne flag, the four hitbox capsules), every item
 * (kind, state, owner slot, position, velocity, facing, hitboxes), the stocks and the stage collision state (vertex positions, joint flags
 * and bounding boxes, line flags: mpLib_DebugFoldState). Two runs with the same scripted input are bit-exact iff the files are identical;
 * the first differing line is the first divergent frame. At exit it appends the Core 3 queue statistics. */
extern void mpLib_DebugFoldState(void (*fold)(const void* p, size_t n));
extern void core3_anim_get_stats(uint32_t* max_events, uint32_t* max_vec_free, uint32_t* spills, uint32_t* drops, uint32_t* batches);
static unsigned long long s_fh;
static void ffold(const void* p, size_t n) {
    const unsigned char* b = (const unsigned char*)p;
    for (size_t i = 0; i < n; i++) { s_fh ^= b[i]; s_fh *= 1099511628211ull; }
}
static void fold_hit(const HitCapsule* h) {
    u32 st = (u32)h->state;
    ffold(&st, sizeof st);
    if (h->state != HitCapsule_Disabled) {
        ffold(&h->x4C, sizeof h->x4C);
        ffold(&h->x58, sizeof h->x58);
        ffold(&h->damage, sizeof h->damage);
    }
}
static FILE* s_simf;
static int s_sim_on = -1;
static void simhash_exit(void) {
    if (s_simf != NULL) {
        uint32_t me = 0, mv = 0, sp = 0, dr = 0, ba = 0;
        core3_anim_get_stats(&me, &mv, &sp, &dr, &ba);
        fprintf(s_simf, "core3 batches=%u max_events=%u max_vec_free=%u spills=%u drops=%u\n", ba, me, mv, sp, dr);
        fclose(s_simf);
        s_simf = NULL;
    }
}
static void simhash_tick(unsigned frame) {
    if (s_sim_on < 0) {
        const char* e = getenv("MELEE_HOST_SIMHASH");
        s_sim_on = 0;
        if (e != NULL && e[0] != '\0') {
            s_simf = fopen(e, "w");
            if (s_simf != NULL) { s_sim_on = 1; atexit(simhash_exit); }
        }
    }
    if (!s_sim_on) return;
    if (gm_804D6720 == NULL || (gm_804D6720->scene_kind != GS_VS && gm_804D6720->scene_kind != GS_SUDDEN_DEATH)) return;
    static int dump_parsed = -1; static unsigned d0, d1;
    if (dump_parsed < 0) { const char* e = getenv("MELEE_HOST_SIMDUMP"); dump_parsed = e && sscanf(e, "%u:%u", &d0, &d1) == 2; }
    const int dump = dump_parsed && frame >= d0 && frame <= d1;
    char parts[512]; int pn = 0;
    parts[0] = 0;
    s_fh = 1469598103934665603ull;
    ffold(HSD_RandSeedPtr, sizeof(u32));
    pn += snprintf(parts + pn, sizeof parts - pn, " r%08x", (unsigned) *(u32*) HSD_RandSeedPtr);
    for (HSD_GObj* g = HSD_GObjPLinkHead[HSD_GOBJ_PLINK_FIGHTER]; g != NULL; g = g->next) {
        const Fighter* fp = GET_FIGHTER(g);
        if (fp == NULL) continue;
        unsigned long long before = s_fh;
        if (dump) {
            fprintf(s_simf, "  dump f%u ft slot%d sub%d kind%d motion%d anim=%a pos=%a,%a vel=%a,%a kb=%a,%a pct=%a victim=%d grabber=%d hit=%d/%d/%d/%d hurtpos0=%a,%a,%a skip0=%d\n",
                    frame, fp->player_idx, (int) fp->is_sub_fighter, fp->kind, fp->motion_id, (double) fp->cur_anim_frame,
                    (double) fp->cur_pos.x, (double) fp->cur_pos.y, (double) fp->self_vel.x, (double) fp->self_vel.y,
                    (double) fp->x8c_kb_vel.x, (double) fp->x8c_kb_vel.y, (double) fp->dmg.x1830_percent,
                    fp->victim_gobj ? GET_FIGHTER(fp->victim_gobj)->player_idx : -1, fp->x1A5C ? GET_FIGHTER(fp->x1A5C)->player_idx : -1,
                    (int) fp->x914[0].state, (int) fp->x914[1].state, (int) fp->x914[2].state, (int) fp->x914[3].state,
                    (double) fp->hurt_capsules[0].capsule.a_pos.x, (double) fp->hurt_capsules[0].capsule.a_pos.y,
                    (double) fp->hurt_capsules[0].capsule.a_pos.z, (int) fp->hurt_capsules[0].capsule.skip_update_pos);
        }
        s32 kind = fp->kind, slot = fp->player_idx, sub = fp->is_sub_fighter, ga = fp->ground_or_air, sleep = fp->is_sleeping;
        ffold(&kind, sizeof kind); ffold(&slot, sizeof slot); ffold(&sub, sizeof sub); ffold(&sleep, sizeof sleep);
        ffold(&fp->motion_id, sizeof fp->motion_id);
        ffold(&fp->cur_anim_frame, sizeof fp->cur_anim_frame);
        ffold(&fp->cur_pos, sizeof fp->cur_pos);
        ffold(&fp->prev_pos, sizeof fp->prev_pos);
        ffold(&fp->self_vel, sizeof fp->self_vel);
        ffold(&fp->x8c_kb_vel, sizeof fp->x8c_kb_vel);
        ffold(&fp->facing_dir, sizeof fp->facing_dir);
        ffold(&fp->dmg.x1830_percent, sizeof fp->dmg.x1830_percent);
        ffold(&fp->shield_health, sizeof fp->shield_health);
        ffold(&fp->dmg.x195c_hitlag_frames, sizeof fp->dmg.x195c_hitlag_frames);
        ffold(&ga, sizeof ga);
        ffold(&fp->coll_data.floor.index, sizeof fp->coll_data.floor.index);
        for (int i = 0; i < 4; i++) fold_hit(&fp->x914[i]);
        pn += snprintf(parts + pn, sizeof parts - pn, " p%d%s:%08x", fp->player_idx, fp->is_sub_fighter ? "n" : "",
                       (unsigned) ((s_fh ^ before) & 0xffffffffu));
    }
    for (HSD_GObj* g = HSD_GObjPLinkHead[HSD_GOBJ_PLINK_ITEM]; g != NULL; g = g->next) {
        const Item* ip = GET_ITEM(g);
        if (ip == NULL) continue;
        s32 kind = ip->kind, msid = ip->msid;
        s32 owner = -1;
        if (ip->owner != NULL && ip->owner->classifier == HSD_GOBJ_CLASS_FIGHTER) owner = GET_FIGHTER(ip->owner)->player_idx;
        ffold(&kind, sizeof kind); ffold(&msid, sizeof msid); ffold(&owner, sizeof owner);
        ffold(&ip->pos, sizeof ip->pos);
        ffold(&ip->x40_vel, sizeof ip->x40_vel);
        ffold(&ip->facing_dir, sizeof ip->facing_dir);
        for (int i = 0; i < 4; i++) fold_hit(&ip->x5D4_hitboxes[i].hit);
    }
    for (int slot = 0; slot < 4; slot++) { s32 st = Player_GetStocks(slot); ffold(&st, sizeof st); }
    {
        unsigned long long before = s_fh;
        mpLib_DebugFoldState(ffold);
        pn += snprintf(parts + pn, sizeof parts - pn, " st:%08x", (unsigned) ((s_fh ^ before) & 0xffffffffu));
    }
    fprintf(s_simf, "f%u %016llx%s\n", frame, s_fh, parts);
}

/* MELEE_HOST_HEAP_FILL=<hex byte>[:<frame>]: every block the game takes from a heap or an object pool is filled with this byte (from that frame on), as leftovers
 * of an earlier use would. A value that is read and never set shows up as a different simulation hash between two fill bytes (tools/simhash).
 * MELEE_HOST_HEAP_FILL_B=<hex byte>:<lo>:<hi>[:<first byte>:<end byte>]: blocks number lo..hi-1 get this other byte (only in that part of the block), and a range of
 * one block prints who took it. tools/simhash/leftover.py closes in on the block and the field with it. */
static unsigned s_frame_now;
static unsigned s_fill_count;
void host_heap_fill(void* p, unsigned long n) {
    static int byte = -2, other = -1; static unsigned from, lo, hi, o1, o2 = ~0u;
    if (byte == -2) {
        const char* e = getenv("MELEE_HOST_HEAP_FILL"); unsigned b = 0;
        byte = e != NULL && sscanf(e, "%x:%u", &b, &from) >= 1 ? (int) (b & 255) : -1;
        e = getenv("MELEE_HOST_HEAP_FILL_B");
        if (e != NULL && sscanf(e, "%x:%u:%u:%u:%u", &b, &lo, &hi, &o1, &o2) >= 3) other = (int) (b & 255);
    }
    if (byte < 0 || p == NULL || s_frame_now < from) return;
    unsigned id = s_fill_count++;
    memset(p, byte, n);
    if (other >= 0 && id >= lo && id < hi) {
        if (o1 < n) memset((char*) p + o1, other, (o2 < n ? o2 : n) - o1);
        if (hi - lo == 1) {
            void* pcs[24];
            int c = backtrace(pcs, 24);
            fprintf(stderr, "[leftover] block %u of %lu bytes, frame %u\n", id, n, s_frame_now);
            for (int i = 0; i < c; i++) fprintf(stderr, "[crash] pc %p\n", pcs[i]);
        }
    }
}

void host_state_tick(unsigned frame) {
    s_frame_now = frame;
    if (s_fill_count != 0 && frame % 100 == 0 && getenv("MELEE_HOST_HEAP_FILL_B") != NULL) fprintf(stderr, "[leftover] frame %u count %u\n", frame, s_fill_count);
    simhash_tick(frame);
    wing_probe(frame);
    pos_probe(frame);
    if (s_on < 0) s_on = getenv("MELEE_HOST_STATE") != NULL;
    if (!s_on) return;
    if (gm_804D6720 != NULL && (gm_804D6720->scene_kind == GS_VS || gm_804D6720->scene_kind == GS_SUDDEN_DEATH)) {
        s_fight_frames++;
        fold(HSD_RandSeedPtr, sizeof(u32));
        for (int slot = 0; slot < 4; slot++) {
            HSD_GObj* g = Player_GetEntity(slot);
            if (g == NULL || g->classifier != HSD_GOBJ_CLASS_FIGHTER) continue;
            const Fighter* fp = GET_FIGHTER(g);
            s32 stocks = Player_GetStocks(slot);
            fold(&fp->cur_pos, sizeof fp->cur_pos);
            fold(&fp->facing_dir, sizeof fp->facing_dir);
            fold(&fp->dmg.x1830_percent, sizeof fp->dmg.x1830_percent);
            fold(&fp->motion_id, sizeof fp->motion_id);
            fold(&stocks, sizeof stocks);
            fold(&fp->self_vel, sizeof fp->self_vel);
            fold(&fp->x8c_kb_vel, sizeof fp->x8c_kb_vel);
        }
    }
    if (frame % 300 == 0) host_log("statehash f%u fightframes=%d %016llx", frame, s_fight_frames, s_h);
}

/* Host crash trace (test harness): on SIGSEGV/SIGBUS/SIGABRT print the raw return addresses ("[crash] pc ...") to stderr, then
 * die with the same signal. tools/simhash/symbolize.py maps them to functions with the binary's symbol table. */
static void host_crash_handler(int sig) {
    void* pcs[48];
    int n = backtrace(pcs, 48);
    char line[64];
    int len = snprintf(line, sizeof line, "[crash] signal %d, %d frames\n", sig, n);
    write(2, line, (size_t) len);
    for (int i = 0; i < n; i++) {
        len = snprintf(line, sizeof line, "[crash] pc %p\n", pcs[i]);
        write(2, line, (size_t) len);
    }
    signal(sig, SIG_DFL);
    raise(sig);
}
__attribute__((constructor)) static void host_crash_install(void) {
    if (getenv("MELEE_HOST_NO_CRASHTRACE") != NULL) return;
    signal(SIGSEGV, host_crash_handler);
    signal(SIGBUS, host_crash_handler);
}
