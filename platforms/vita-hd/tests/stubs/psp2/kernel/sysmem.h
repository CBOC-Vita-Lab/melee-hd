#pragma once
#include <psp2/types.h>
#ifdef __cplusplus
extern "C" {
#endif
#define SCE_KERNEL_MEMBLOCK_TYPE_USER_RW 0x0C20D060
#define SCE_KERNEL_MEMBLOCK_TYPE_USER_CDRAM_RW 0x09408060
SceUID sceKernelAllocMemBlock(const char*, int type, int size, void* opt);
int sceKernelGetMemBlockBase(SceUID, void**);
int sceKernelFreeMemBlock(SceUID);
int sceKernelIsPSVitaTV(void);
typedef struct SceKernelFreeMemorySizeInfo { int size; int size_user; int size_cdram; int size_phycont; } SceKernelFreeMemorySizeInfo;
int sceKernelGetFreeMemorySize(SceKernelFreeMemorySizeInfo*);
#ifdef __cplusplus
}
#endif
