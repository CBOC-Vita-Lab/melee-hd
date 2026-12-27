#pragma once
#include <psp2/types.h>
#ifdef __cplusplus
extern "C" {
#endif
typedef enum SceDisplayPixelFormat { SCE_DISPLAY_PIXELFORMAT_A8B8G8R8 = 0x00000000 } SceDisplayPixelFormat;
typedef enum SceDisplaySetBufSync { SCE_DISPLAY_SETBUF_IMMEDIATE = 0, SCE_DISPLAY_SETBUF_NEXTFRAME = 1 } SceDisplaySetBufSync;
typedef struct SceDisplayFrameBuf { SceSize size; void* base; unsigned int pitch; unsigned int pixelformat; unsigned int width; unsigned int height; } SceDisplayFrameBuf;
int sceDisplayWaitVblankStart(void);
int sceDisplayGetFrameBuf(SceDisplayFrameBuf* pFrameBuf, SceDisplaySetBufSync sync);
#ifdef __cplusplus
}
#endif
