#ifndef HSD_NATIVE_H
#define HSD_NATIVE_H

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* =========================================================================
 * hsdnative Phase 2 — Pre-Resolved DrawRec & Static Geometry Bypass
 *
 * Runtime mode (MELEE_HSD_NATIVE env var):
 *   0 = off (vanilla GX path)
 *   1 = Phase 1 (material state lists in gx_fifo_gc.c)
 *   2 = Phase 2 (pre-resolved MObj + static PObj DrawRec bypass via 0x5C)
 *
 * In-band GX FIFO token:
 *   [0x5C] [u32 LE token = ((uint32_t)seg << 31) | offset]
 * Core 0 writes aligned native packets into sNativeSeg[seg] BEFORE writing
 * the 5-byte 0x5C token into the GX FIFO segment sSeg = seg.
 * Core 2 (ProcessStreamT) dispatches 0x5C in strict stream order with raw GX.
 * ========================================================================= */

#define HSDN_OP_NATIVE          0x5Cu
#define HSDN_NATIVE_SEG_SIZE    (2u * 1024u * 1024u)
#define HSDN_MAX_POBJ_ATTRS     16u
#define HSDN_MAX_MOBJ_TOBJ      8u
#define HSDN_MAX_PAL_MTX        10u

enum HsdNativeTag {
    HSDN_BUF_UPLOAD        = 1,
    HSDN_BUF_FREE          = 2,
    HSDN_MOBJ_REGISTER     = 3,
    HSDN_MOBJ_FREE         = 4,
    HSDN_MOBJ_PATCH        = 5,
    HSDN_DRAW_POBJ         = 6,
    HSDN_DRAW_POBJ_RAW_MAT = 7,
    HSDN_SYNC_RAW          = 8,
    HSDN_MOBJ_PATCH_SCRATCH = 9,
    HSDN_DRAW_IMM_LE       = 10,
    HSDN_MOBJ_PATCH_TEV    = 11,
};

#define HSDN_VL_NRM   (1u << 0)
#define HSDN_VL_COL0  (1u << 1)
#define HSDN_VL_COL1  (1u << 2)
#define HSDN_VL_TEX0  (1u << 3)

enum HsdNativeMtxMode {
    HSDN_MTX_FROM_G   = 0, /* read pos/nrm/tex matrices from live vgx::g */
    HSDN_MTX_RIGID    = 1, /* 1 pos (3x4) + optional 1 nrm (3x3) inline */
    HSDN_MTX_PALETTE  = 2, /* pal_count (<=10) pos (3x4) + optional nrm (3x3) inline */
};

#define HSDN_DRAW_FLAG_HAS_NRM      (1u << 0)
#define HSDN_DRAW_FLAG_HAS_NRM_TEX  (1u << 1)

/* Packet header common prefix: tag (u8), pad/sub, size in bytes (u16).
 * All packets are 4-byte aligned in HsdNativeSeg. */
typedef struct HsdNativePktHdr {
    uint8_t  tag;
    uint8_t  flags;
    uint16_t bytes;
} HsdNativePktHdr;

typedef struct HsdNativeAttrDesc {
    uint64_t data_ptr;    /* host pointer to vertex array (0 if GX_DIRECT) */
    uint32_t array_bytes; /* bounds hint (0 if unknown / direct) */
    uint8_t  attr;        /* GXAttr (0..25) */
    uint8_t  attr_type;   /* GXAttrType: GX_DIRECT/INDEX8/INDEX16 */
    uint8_t  comp_cnt;    /* GXCompCnt */
    uint8_t  comp_type;   /* GXCompType */
    uint8_t  frac;
    uint8_t  stride;
    uint8_t  is_le;       /* 0 = big-endian disc data, 1 = host LE */
    uint8_t  pad;
} HsdNativeAttrDesc;

typedef struct HsdNativeBufUploadPkt {
    HsdNativePktHdr hdr;
    uint32_t buf_handle;  /* Core-0 static buffer handle (>= 1) */
    uint64_t dl_ptr;      /* host pointer to PObj display list bytes */
    uint32_t dl_bytes;    /* pobj->n_display << 5 */
    uint16_t vcd_mtx_mask;/* bit 0: PNMTXIDX, bits 1..8: TEX0..7MTXIDX */
    uint8_t  n_attrs;
    uint8_t  max_mtx_row; /* highest PNMTXIDX * 3 seen in DL (or 0) */
    uint8_t  has_nbt;
    uint8_t  has_nrm;
    uint8_t  pad[2];
    /* Followed by HsdNativeAttrDesc attrs[n_attrs] */
} HsdNativeBufUploadPkt;

typedef struct HsdNativeBufFreePkt {
    HsdNativePktHdr hdr;
    uint32_t buf_handle;
} HsdNativeBufFreePkt;

typedef struct HsdNativeMobjRegPkt {
    HsdNativePktHdr hdr;
    uint32_t mobj_handle; /* Core-0 material handle (>= 1) */
    uint32_t scratch_bytes;
    uint32_t mat_rgba;    /* packed diffuse RGB + alpha_u8 in LSB */
    uint32_t amb_rgba;    /* packed HSD_MulColor(mat->ambient, lobj_amb) */
    uint8_t  n_tobj;
    uint8_t  pad[3];
    /* Followed by:
     *   uint8_t  tobj_texmtx_id[n_tobj]; (GXTexMtx / GXPTTexMtx id, or 0xFF)
     *   uint8_t  tobj_is_post[n_tobj];   (1 if >= 64 post matrix, 0 if < 64)
     *   padded to 4 bytes, then scratch_bytes of captured GX FIFO */
} HsdNativeMobjRegPkt;

typedef struct HsdNativeMobjFreePkt {
    HsdNativePktHdr hdr;
    uint32_t mobj_handle;
} HsdNativeMobjFreePkt;

#define HSDN_PATCH_MAT_COL   (1u << 0)
#define HSDN_PATCH_AMB_COL   (1u << 1)
#define HSDN_PATCH_PE_MISC   (1u << 2)
#define HSDN_PATCH_TEXMTX    (1u << 3)

typedef struct HsdNativeMobjPatchTexMtx {
    uint8_t slot;         /* 0..7 (texcoord / texgen slot or tobj index) */
    uint8_t mtx_id;       /* raw GXTexMtx / GXPTTexMtx id (30..57 or 64..127) */
    uint8_t is_post;
    uint8_t pad;
    float   mtx[12];      /* 3x4 row-major */
} HsdNativeMobjPatchTexMtx;

typedef struct HsdNativeMobjPatchPkt {
    HsdNativePktHdr hdr;
    uint32_t mobj_handle;
    uint32_t mat_rgba;
    uint32_t amb_rgba;
    uint8_t  ref0;
    uint8_t  ref1;
    uint8_t  dst_alpha;
    uint8_t  n_texmtx;
    /* Followed by HsdNativeMobjPatchTexMtx texmtx[n_texmtx] */
} HsdNativeMobjPatchPkt;

typedef struct HsdNativeMobjPatchScratchPkt {
    HsdNativePktHdr hdr;
    uint32_t mobj_handle;
    uint32_t scratch_bytes;
    /* Followed by scratch_bytes of captured GX FIFO */
} HsdNativeMobjPatchScratchPkt;

typedef struct HsdNativeMobjPatchTevPkt {
    HsdNativePktHdr hdr;
    uint32_t mobj_handle;
    uint8_t  reg_mask; /* bits 0..3: KCOLOR0..3, bits 4..6: TEVREG0..2 */
    uint8_t  pad[3];
    uint32_t rgba[7];  /* packed (r<<24)|(g<<16)|(b<<8)|a for set bits */
} HsdNativeMobjPatchTevPkt;

typedef struct HsdNativeDrawPobjPkt {
    HsdNativePktHdr hdr;
    uint32_t mobj_handle;
    uint32_t buf_handle;
    uint8_t  cull;        /* GX_CULL_NONE=0, FRONT=1, BACK=2 (note: HSD maps CULL_FRONT->GX_CULL_FRONT, BACK->GX_CULL_BACK) */
    uint8_t  mtx_mode;    /* HsdNativeMtxMode */
    uint8_t  pal_count;   /* number of matrix pairs when HSDN_MTX_PALETTE (1..10), or 1 when RIGID */
    uint8_t  pad;
    /* Followed by float data:
     *   if HSDN_MTX_RIGID: float pos[12]; (and if HAS_NRM: float nrm[9];)
     *   if HSDN_MTX_PALETTE: float pos[pal_count * 12]; (and if HAS_NRM: float nrm[pal_count * 9];)
     */
} HsdNativeDrawPobjPkt;

typedef struct HsdNativeDrawRawMatPkt {
    HsdNativePktHdr hdr;
    uint32_t buf_handle;
    uint8_t  cull;
    uint8_t  pad[3];
} HsdNativeDrawRawMatPkt;

typedef struct HsdNativeSyncRawPkt {
    HsdNativePktHdr hdr;
} HsdNativeSyncRawPkt;

typedef struct HsdNativeDrawImmLePkt {
    HsdNativePktHdr hdr;
    uint32_t layout_mask; /* vgx::VL_* bitmask */
    uint16_t count;       /* vertex count */
    uint8_t  prim;        /* GX primitive opcode, e.g. GX_QUADS (0x80) */
    uint8_t  pad;
    /* Followed by count vertices in vgx::MakeLayout(layout_mask) host-LE layout */
} HsdNativeDrawImmLePkt;

/* =========================================================================
 * Core-0 Cache Structs (attached to HSD_MObj::native_cache / HSD_PObj::native_cache)
 * ========================================================================= */

typedef struct HsdTobjCacheEntry {
    void*    tobj;
    void*    imagedesc;
    void*    tlut;
    void*    image_ptr;
    void*    lod;
    void*    tev;
    float    lod_bias;
    float    blending;
    uint32_t flags_static; /* non-dirty flags */
    uint32_t id;
    uint32_t src;
    uint32_t wrap_s;
    uint32_t wrap_t;
    uint32_t mag_filt;
    uint32_t mtx_id;
    uint32_t coord;
    uint32_t tev_active;
    uint32_t tev_konst;
    uint32_t tev_0;
    uint32_t tev_1;
    uint8_t  tlut_no;
    uint8_t  repeat_s;
    uint8_t  repeat_t;
    uint8_t  is_hilight_or_shadow;
    uint8_t  is_post;
    uint8_t  pad[3];
    float    last_mtx[12];
} HsdTobjCacheEntry;

typedef struct HsdMobjCache {
    uint32_t mobj_handle;
    uint32_t rendermode;
    uint32_t lobj_sig;
    uint32_t toon_epoch;
    uint32_t cobj_epoch;
    void*    pe_ptr;
    uint8_t  pe_flags;
    uint8_t  pe_type;
    uint8_t  pe_src_factor;
    uint8_t  pe_dst_factor;
    uint8_t  pe_logic_op;
    uint8_t  pe_z_comp;
    uint8_t  pe_alpha_comp0;
    uint8_t  pe_alpha_op;
    uint8_t  pe_alpha_comp1;
    uint8_t  pe_ref0;
    uint8_t  pe_ref1;
    uint8_t  pe_dst_alpha;
    uint32_t mat_specular_rgba;
    uint32_t mat_ambient_rgba;
    uint32_t lobj_amb_rgba;
    uint32_t last_mat_rgba;
    uint32_t last_amb_rgba;
    uint8_t  has_nrm_tex;
    uint8_t  has_hilight_or_shadow;
    uint8_t  has_toon;
    uint8_t  valid;
    uint8_t  failed;
    uint8_t  n_tobj;
    uint8_t  pad[2];
    HsdTobjCacheEntry tobj[HSDN_MAX_MOBJ_TOBJ];
} HsdMobjCache;

typedef struct HsdPobjCache {
    uint32_t buf_handle;
    void*    verts_ptr;
    uint8_t* dl_ptr;
    uint32_t dl_bytes;
    uint16_t flags;
    uint8_t  valid;
    uint8_t  uncacheable;
    uint8_t  has_nbt;
    uint8_t  has_nrm;
    uint8_t  pad[2];
} HsdPobjCache;

/* =========================================================================
 * Weak Core-0 FIFO / Runtime API (implemented in sdk-gx/port/gx_fifo_gc.c)
 * Safe in stub builds (melee_host64) where symbols resolve to NULL.
 * ========================================================================= */
#if defined(__GNUC__)
#define HSDN_WEAK __attribute__((weak))
#else
#define HSDN_WEAK
#endif

extern int      __PortGXHsdnMode(void) HSDN_WEAK;
extern int      __PortGXHsdnReady(void) HSDN_WEAK;
extern void*    __PortGXHsdnAlloc(uint32_t bytes, uint32_t* out_token) HSDN_WEAK;
extern void     __PortGXHsdnEmit(uint32_t token) HSDN_WEAK;
extern void     __PortGXHsdnLeaveRaw(void) HSDN_WEAK;
extern uint32_t __PortGXHsdnEpoch(void) HSDN_WEAK;
extern void     __PortGXHsdnSetSegHook(void (*fn)(int seg)) HSDN_WEAK;
extern int      __PortGXHsdnEmitOwn(uint32_t token, uint32_t bytes, uint32_t epoch, void* pkt, const uint32_t had[4], const uint32_t want[4]) HSDN_WEAK;
extern int      __PortGXHsdnScratchBegin(uint8_t* buf, uint32_t cap) HSDN_WEAK;
extern uint32_t __PortGXHsdnScratchEnd(void) HSDN_WEAK;
extern void     __PortGXHsdnFlushDirty(void) HSDN_WEAK;
extern uint32_t __PortGXHsdnAllocBufHandle(void) HSDN_WEAK;
extern void     __PortGXHsdnFreeBufHandle(uint32_t handle) HSDN_WEAK;
extern uint32_t __PortGXHsdnAllocMobjHandle(void) HSDN_WEAK;
extern void     __PortGXHsdnFreeMobjHandle(uint32_t handle) HSDN_WEAK;

/* Defined in mobj.c, updated across baselib without touching non-baselib targets */
extern HsdMobjCache* g_hsdn_active_mc;
extern struct HSD_MObj* g_hsdn_active_mobj;
extern uint32_t      g_hsdn_lobj_sig;
extern uint32_t      g_hsdn_lobj_amb_rgba;
extern uint32_t      g_hsdn_lobj_amb_flags;
extern uint32_t      g_hsdn_lobj_amb_alpha;
extern uint32_t      g_hsdn_cobj_epoch;
extern uint32_t      g_hsdn_fog_epoch;
extern uint32_t      g_hsdn_copytex_epoch;
extern uint32_t      g_hsdn_toon_epoch;
extern uint32_t      g_hsdn_shadow_tex_epoch;
extern uint8_t       g_hsdn_need_raw_sync;

void HSD_MObjNativeMaterializeRaw(struct HSD_MObj* mobj, uint32_t rendermode);
void HSD_MObjNativeInvalidateAll(void);
void HSD_PObjNativeInvalidateAll(void);

static inline int hsd_native_p2_active(void) {
    return __PortGXHsdnMode != NULL && __PortGXHsdnMode() == 2 &&
           __PortGXHsdnReady != NULL && __PortGXHsdnReady();
}

static inline void hsd_native_leave_to_raw_gx(void) {
    if (g_hsdn_need_raw_sync) {
        g_hsdn_need_raw_sync = 0;
        if (__PortGXHsdnAlloc != NULL && __PortGXHsdnReady != NULL && __PortGXHsdnReady()) {
            uint32_t tok = 0;
            HsdNativeSyncRawPkt* p = (HsdNativeSyncRawPkt*)__PortGXHsdnAlloc(sizeof(HsdNativeSyncRawPkt), &tok);
            if (p) {
                p->hdr.tag = HSDN_SYNC_RAW;
                p->hdr.flags = 0;
                p->hdr.bytes = (uint16_t)sizeof(HsdNativeSyncRawPkt);
                __PortGXHsdnEmit(tok);
            }
        }
    }
}

#ifdef __cplusplus
}
#endif

#endif /* HSD_NATIVE_H */
