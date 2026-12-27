#pragma once
#include <psp2/types.h>
#ifdef __cplusplus
extern "C" {
#endif
int sceDisplayWaitVblankStart(void);
unsigned int sceDisplayGetVcount(void);
#define SCE_DISPLAY_PIXELFORMAT_A8B8G8R8 0
#define SCE_DISPLAY_SETBUF_IMMEDIATE 0
#define SCE_DISPLAY_SETBUF_NEXTFRAME 1
typedef struct SceDisplayFrameBuf { SceSize size; void* base; unsigned int pitch; unsigned int pixelformat; unsigned int width; unsigned int height; } SceDisplayFrameBuf;
int sceDisplaySetFrameBuf(const SceDisplayFrameBuf* buf, int sync);
int sceDisplayGetFrameBuf(SceDisplayFrameBuf* buf, int sync);
int sceDisplayGetMaximumFrameBufResolution(int* width, int* height);
int sceDisplayWaitSetFrameBuf(void);
#ifdef __cplusplus
}
#endif
