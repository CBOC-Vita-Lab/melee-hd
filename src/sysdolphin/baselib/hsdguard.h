#ifndef SYSDOLPHIN_BASELIB_HSDGUARD_H
#define SYSDOLPHIN_BASELIB_HSDGUARD_H

/* Include AFTER the GX headers in every file that writes TEV / texture-generator state with raw GX calls instead of
 * through HSD (tev.c): HSD remembers what it last sent (HSD_SetupTevStage, HSD_StateSetNumTevStages / NumTexGens)
 * and skips repeats, so a raw write behind its back must drop that memory. */
void HSD_TevCacheDirty(void);

#define GXSetNumTevStages(...) (HSD_TevCacheDirty(), GXSetNumTevStages(__VA_ARGS__))
#define GXSetNumTexGens(...) (HSD_TevCacheDirty(), GXSetNumTexGens(__VA_ARGS__))
#define GXSetTevOrder(...) (HSD_TevCacheDirty(), GXSetTevOrder(__VA_ARGS__))
#define GXSetTevColorIn(...) (HSD_TevCacheDirty(), GXSetTevColorIn(__VA_ARGS__))
#define GXSetTevAlphaIn(...) (HSD_TevCacheDirty(), GXSetTevAlphaIn(__VA_ARGS__))
#define GXSetTevColorOp(...) (HSD_TevCacheDirty(), GXSetTevColorOp(__VA_ARGS__))
#define GXSetTevAlphaOp(...) (HSD_TevCacheDirty(), GXSetTevAlphaOp(__VA_ARGS__))
#define GXSetTevSwapMode(...) (HSD_TevCacheDirty(), GXSetTevSwapMode(__VA_ARGS__))
#define GXSetTevKColorSel(...) (HSD_TevCacheDirty(), GXSetTevKColorSel(__VA_ARGS__))
#define GXSetTevKAlphaSel(...) (HSD_TevCacheDirty(), GXSetTevKAlphaSel(__VA_ARGS__))
#define GXSetTevOp(...) (HSD_TevCacheDirty(), GXSetTevOp(__VA_ARGS__))
#define GXSetTevColor(...) (HSD_TevCacheDirty(), GXSetTevColor(__VA_ARGS__))
#define GXSetTevKColor(...) (HSD_TevCacheDirty(), GXSetTevKColor(__VA_ARGS__))
#define GXSetTevColorS10(...) (HSD_TevCacheDirty(), GXSetTevColorS10(__VA_ARGS__))

#endif
