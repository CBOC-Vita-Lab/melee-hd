#pragma once
#include <psp2/types.h>
#ifdef __cplusplus
extern "C" {
#endif
#define SCE_KERNEL_CPU_MASK_USER_0 0x10000
#define SCE_KERNEL_CPU_MASK_USER_1 0x20000
#define SCE_KERNEL_CPU_MASK_USER_2 0x40000
#define SCE_KERNEL_MUTEX_ATTR_RECURSIVE 0x2
typedef int (*SceKernelThreadEntry)(SceSize args, void* argp);
typedef struct SceKernelLwMutexWork { int data[4]; } SceKernelLwMutexWork;
typedef struct SceKernelThreadInfo { SceSize size; char name[32]; SceUInt64 runClocks; int currentCpuAffinityMask; int status; int waitType; SceUID waitId; int currentCpuId; int currentPriority; } SceKernelThreadInfo;
SceUID sceKernelCreateThread(const char*, SceKernelThreadEntry, int prio, SceSize stack, SceUInt attr, int cpu, const void* opt);
int sceKernelStartThread(SceUID, SceSize, void*);
int sceKernelDeleteThread(SceUID);
int sceKernelExitDeleteThread(int);
int sceKernelWaitThreadEnd(SceUID, int*, SceUInt*);
int sceKernelDelayThread(SceUInt);
SceUID sceKernelGetThreadId(void);
int sceKernelGetCpuId(void);
int sceKernelChangeThreadCpuAffinityMask(SceUID, int);
int sceKernelGetThreadCpuAffinityMask(SceUID);
int sceKernelGetThreadInfo(SceUID, SceKernelThreadInfo*);
SceUID sceKernelCreateSema(const char*, SceUInt, int, int, void*);
int sceKernelDeleteSema(SceUID);
int sceKernelWaitSema(SceUID, int, SceUInt*);
int sceKernelSignalSema(SceUID, int);
SceUID sceKernelCreateMutex(const char*, SceUInt, int, void*);
int sceKernelDeleteMutex(SceUID);
int sceKernelLockMutex(SceUID, int, SceUInt*);
int sceKernelUnlockMutex(SceUID, int);
int sceKernelCreateLwMutex(SceKernelLwMutexWork*, const char*, SceUInt, int, void*);
int sceKernelLockLwMutex(SceKernelLwMutexWork*, int, SceUInt*);
int sceKernelTryLockLwMutex(SceKernelLwMutexWork*, int);
int sceKernelUnlockLwMutex(SceKernelLwMutexWork*, int);
int sceKernelDeleteLwMutex(SceKernelLwMutexWork*);
#define SCE_KERNEL_ATTR_THREAD_PRIO 0x00002000
typedef int (*SceKernelCallbackFunction)(int notifyId, int notifyCount, int notifyArg, void* common);
SceUID sceKernelCreateCallback(const char* name, unsigned int attr, SceKernelCallbackFunction func, void* arg);
int sceKernelDeleteCallback(SceUID cb);
int sceKernelDelayThreadCB(SceUInt delay);
void* sceKernelGetTLSAddr(int key);
#ifdef __cplusplus
}
#endif
