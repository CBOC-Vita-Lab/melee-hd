#ifndef SYSDOLPHIN_BASELIB_HSDPROF_H
#define SYSDOLPHIN_BASELIB_HSDPROF_H

/* Render-walk counters (MELEE_HSD_PROF=1 prints them every 600 pictures, with the game thread's update and
 * draw-walk milliseconds). Plain increments: always on, no measurable cost. */
enum {
    HSDPROF_INVALIDATE,   /* HSD_StateInvalidate calls */
    HSDPROF_INVALIDATE_ALL,   /* ... that cleared every state class */
    HSDPROF_TOBJ_SETUP,   /* HSD_TObjSetup calls */
    HSDPROF_TOBJ_LOAD,   /* ... that reached GXLoadTexObj */
    HSDPROF_TOBJ_SKIP,   /* ... that skipped the load (cached) */
    HSDPROF_PS_QUAD,   /* particle quads drawn */
    HSDPROF_PS_BEGIN,   /* GXBegin calls from the particle quad path */
    HSDPROF_PS_TEXLOAD,   /* particle texture loads */
    HSDPROF_LOD_WALK,   /* ftParts_800750C8 walks */
    HSDPROF_LOD_SKIP,   /* ... skipped by the cache */
    HSDPROF_SHADOWCHK,   /* grDisplay_801C5B90 per-JObj fighter shadow checks */
    HSDPROF_SHADOWCHK_SKIP,
    HSDPROF_TEV_STAGE,   /* HSD_SetupTevStage calls */
    HSDPROF_TEV_STAGE_SKIP,
    HSDPROF_TEV_CNT,   /* NumTevStages + NumTexGens sends */
    HSDPROF_TEV_CNT_SKIP,
    HSDPROF_TEXP_REG,   /* HSD_TExpSetReg calls that had constants */
    HSDPROF_TEXP_REG_SKIP,   /* ... of which nothing needed sending */
    HSDPROF_PS_FL0,   /* 16 counters: why a particle quad batch was cut (blend, acmp, tev, chanctl, chanreg, tevreg, zmode, fog, mirror, lut, tex, texlod, mtx, nonquad, end, fmt/full) */
    HSDPROF_N = HSDPROF_PS_FL0 + 16
};
extern unsigned hsdprof_cnt[HSDPROF_N];

/* MELEE_HSD_OPT=<mask> switches the render-walk savings off one by one (default: all on) for A/B proofs on the host:
 * the same binary then gives both the "before" and the "after" picture. */
enum {
    HSDOPT_PS_VTXDESC = 1,   /* psdisp: skip the descriptor clear/set when the format is unchanged */
    HSDOPT_PS_BATCH = 2,     /* psdisp: consecutive quads in one GXBegin */
    HSDOPT_PS_LUT = 4,       /* psdisp: prevLut is remembered (palette + texture not reloaded per particle) */
    HSDOPT_PS_LE = 8,        /* psdisp: the 1-byte billboard array is not flagged little-endian */
    HSDOPT_TOBJ = 0x10,      /* HSD_TObjSetup: texture / palette binds that repeat are skipped */
    HSDOPT_TEV = 0x100,      /* tev.c: TEV stage / stage-count / texgen-count sends that repeat are skipped */
    HSDOPT_TEXP = 0x200,     /* texp.c: HSD_TExpSetReg skips constants already in the registers */
    HSDOPT_ALL = 0x3FF
};
extern unsigned hsd_opt_state;
unsigned hsd_opt_read(void);
static inline unsigned hsd_opt(void)
{
    return hsd_opt_state != 0 ? hsd_opt_state : hsd_opt_read();
}

#define HSDPROF_INC(n) (hsdprof_cnt[(n)]++)

#endif
