#pragma once
#include <psp2/types.h>
#ifdef __cplusplus
extern "C" {
#endif
typedef int (*SceKernelThreadEntry)(SceSize args, void* argp);
SceUID sceKernelCreateThread(const char* name, SceKernelThreadEntry entry, int priority, SceSize stack, SceUInt attr, int cpu, const void* opt);
int sceKernelStartThread(SceUID thid, SceSize arglen, void* argp);
int sceKernelDeleteThread(SceUID thid);
int sceKernelExitDeleteThread(int status);
int sceKernelDelayThread(SceUInt delay);
#ifdef __cplusplus
}
#endif
