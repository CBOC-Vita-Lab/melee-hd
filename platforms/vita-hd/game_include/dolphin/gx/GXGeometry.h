/* Melee HD overlay of extern/aurora/include/dolphin/gx/GXGeometry.h (first on the include path of the PORT_GX game build): GXSETARRAY goes to the retail
 * GXSetArray + gxglue_set_array_le, GXEnd is the retail no-op.  Everything else is aurora's header unchanged. */
#ifndef DOLPHIN_GXGEOMETRY_H
#define DOLPHIN_GXGEOMETRY_H

#include <dolphin/gx/GXEnum.h>

#ifdef __cplusplus
extern "C" {
#endif

void GXSetVtxDesc(GXAttr attr, GXAttrType type);
void GXSetVtxDescv(GXVtxDescList* list);
void GXClearVtxDesc(void);
void GXSetVtxAttrFmtv(GXVtxFmt vtxfmt, const GXVtxAttrFmtList* list);
void GXSetVtxAttrFmt(GXVtxFmt vtxfmt, GXAttr attr, GXCompCnt cnt, GXCompType type, u8 frac);
void GXSetNumTexGens(u8 nTexGens);
void GXBegin(GXPrimitive type, GXVtxFmt vtxfmt, u16 nverts);
#ifdef TARGET_PC
/**
 * Aurora extension: pass as GXBegin's vertex count to have it derived automatically from
 * the number of bytes written before GXEnd. Not supported while recording a display list.
 */
#define GX_AUTO 0xFFFF

/**
 * Aurora extension: begin an indexed triangle draw. The caller writes nverts vertices
 * then calls GXEnd. Indices are copied immediately on begin.
 */
void GXBeginIndexed(GXVtxFmt vtxfmt, u16 nverts, const u16* indices, u32 nindices);
#endif
void GXSetTexCoordGen2(GXTexCoordID dst_coord, GXTexGenType func, GXTexGenSrc src_param, u32 mtx, GXBool normalize,
                       u32 postmtx);
void GXSetLineWidth(u8 width, GXTexOffset texOffsets);
void GXSetPointSize(u8 pointSize, GXTexOffset texOffsets);
void GXEnableTexOffsets(GXTexCoordID coord, GXBool line_enable, GXBool point_enable);
#if defined(PORT_GX)
/* Melee HD (sdk-gx): the retail SDK's GXSetArray has no size and no byte order; the glue takes the byte order per array (default: big-endian guest data). */
#include "gxglue.h"
void GXSetArray(GXAttr attr, const void* data, u8 stride);
#define GXSETARRAY(attr, data, size, stride, le) \
    do { GXSetArray((attr), (data), (stride)); gxglue_set_array_le(GXGLUE_ARRAY_INDEX(attr), (le)); } while (0)
/* retail GXEnd does nothing in a non-debug build (the vgx front end parses the stream by its own lengths) */
static inline void GXEnd(void) {}
#elif defined(TARGET_PC)
void GXSetArray(GXAttr attr, const void* data, u32 size, u8 stride, bool le);
#define GXSETARRAY(attr, data, size, stride, le) GXSetArray((attr), (data), (size), (stride), (le))
#else
void GXSetArray(GXAttr attr, const void* data, u8 stride);
#define GXSETARRAY(attr, data, size, stride, le) GXSetArray((attr), (data), (stride))
#endif
void GXInvalidateVtxCache(void);

static inline void GXSetTexCoordGen(GXTexCoordID dst_coord, GXTexGenType func, GXTexGenSrc src_param, u32 mtx) {
  GXSetTexCoordGen2(dst_coord, func, src_param, mtx, GX_FALSE, GX_PTIDENTITY);
}

#ifdef __cplusplus
}
#endif

#endif
