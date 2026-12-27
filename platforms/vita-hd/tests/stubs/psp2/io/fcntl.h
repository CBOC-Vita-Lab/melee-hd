#pragma once
#include <psp2/types.h>
#ifdef __cplusplus
extern "C" {
#endif
#define SCE_O_RDONLY 1
#define SCE_SEEK_SET 0
SceUID sceIoOpen(const char*, int, int);
int sceIoClose(SceUID);
SceSSize sceIoRead(SceUID, void*, SceSize);
SceSSize sceIoPread(SceUID, void*, SceSize, SceOff);
SceOff sceIoLseek(SceUID, SceOff, int);
int sceIoRename(const char*, const char*);
int sceIoRemove(const char*);
int sceIoLseek32(SceUID, long, int);
#define SCE_O_WRONLY 0x0002
#define SCE_O_RDWR 0x0003
#define SCE_O_APPEND 0x0100
#define SCE_O_CREAT 0x0200
#define SCE_O_TRUNC 0x0400
#define SCE_O_EXCL 0x0800
#define SCE_SEEK_CUR 1
#define SCE_SEEK_END 2
SceSSize sceIoWrite(SceUID, const void*, SceSize);
int sceIoSyncByFd(SceUID, int);
int sceIoMkdir(const char*, int);
int sceIoRmdir(const char*);
#ifdef __cplusplus
}
#endif
