#ifndef SYSDOLPHIN_BASELIB_SKIN_GPU_H
#define SYSDOLPHIN_BASELIB_SKIN_GPU_H

/* Envelope (multi-bone) skinning on the GPU.  The original path blends the envelope's joint matrices on the CPU for every
 * envelope PObj draw (up to ten blended position matrices, ten normal matrices, ten texture matrices through the GX stream).
 * Here the draw sends the BONE matrices (view * joint matrix * envelope matrix, one per distinct joint) and a small table that
 * names, for each of the PObj's matrix slots, up to four bones and their weights; the vertex shader makes the slot matrix
 * (matrix blending, the same linear sum), its inverse transpose for the normal and transforms the vertex.
 *
 * Protocol with the renderer (vgx/vgx/src/vgx_skin.h):
 *   XF 0x0800..0x0AFF hold up to 64 bone matrices (3x4 = 12 floats each, bone n at 0x0800 + 12n), kept between PObjs of the same view
 *   with zero collision against GX_PNMTX0..9 or GX_TEXMTX0..9;
 *   normal matrix memory holds the slot table at the place GXLoadNrmMtxImm(.., slot row) writes:
 *   (packed 6-bit bone numbers, w0 .. w3) as floats, 1 / 3 / 5 of them for 1 / 2 / 4 bones a slot;
 *   XF register 0x1007 is the mode word of the next draw (0 off, 1 / 2 / 4), elided when unchanged across consecutive skinned PObjs.
 * Anything unusual (a slot with more than four joints, normal projection, >21 distinct joints in one PObj, a shadow texgen, no joint matrix)
 * takes the original path.  Switch: MELEE_SKIN_GPU=0 off (default: 9-13 MSAA-edge pixels/frame differ by >2 LSB vs CPU from blend/view FP order),
 * 1 on, 2 verify (reloads and compares every cached bone matrix); MELEE_SKIN_GPU_ELIDE=1 (default) elides redundant mode toggles.  Compile-out: -DMELEE_NO_SKIN_GPU. */
#include <dolphin/mtx.h>
#include <sysdolphin/baselib/forward.h>

#if defined(TARGET_PC) && !defined(MELEE_NO_SKIN_GPU)
#define MELEE_SKIN_GPU 1

/* 1 when the switch is on (cached). */
int melee_skin_gpu_enabled(void);
/* Frame start (after HSD_StartRender): forget what the bone palette holds. */
void melee_skin_gpu_begin_frame(void);
/* SetupEnvelopeModelMtx: skin this PObj on the GPU.  Returns 0 when it takes the original path (nothing was written to the stream), else the mode
 * (1, 2 or 4) which the draw is now in: the caller draws, then calls melee_skin_gpu_end(). */
int melee_skin_gpu_setup(HSD_PObj* pobj, HSD_JObj* jobj, MtxPtr vmtx, u32 rendermode);
/* An envelope PObj that stays on the original path because it reads the normal matrix as a texture matrix (statistics only). */
void melee_skin_gpu_note_projection(void);
/* After the draw of a PObj melee_skin_gpu_setup returned nonzero for. */
void melee_skin_gpu_end(void);
/* Reset XF skin mode to 0 if currently active (before non-skinned draws or frame end). */
void melee_skin_gpu_reset_mode(void);

typedef struct MeleeSkinGpuStats {
    unsigned frames;
    unsigned pobjs;        /* envelope PObjs offered */
    unsigned gpu;          /* of them skinned on the GPU */
    unsigned fb_proj;      /* original path: normal projection (reflection / highlight texgen) */
    unsigned fb_texmtx;    /* original path: per-vertex texture matrix indices in the vertex format */
    unsigned fb_slots;     /* original path: more than ten slots, a slot with more than four joints, no envelope matrix, no joint */
    unsigned fb_bones;     /* original path: more distinct joints than free palette rows */
    unsigned fb_shadow;    /* original path: a shadow texgen (reads the first position matrix) */
    unsigned bone_loads;   /* bone matrices written to the stream */
    unsigned bone_hits;    /* bone matrices found in the palette */
    unsigned flushes;      /* palette emptied: another view / frame / something else wrote the rows */
    unsigned slot_writes;  /* slot table entries written */
    unsigned bones_hist[17]; /* PObjs by distinct joints */
    unsigned slot_hist[5];   /* slots by joints (1..4) */
    unsigned verify_cmp, verify_bad;
} MeleeSkinGpuStats;
const MeleeSkinGpuStats* melee_skin_gpu_stats(void);
#endif

#endif
