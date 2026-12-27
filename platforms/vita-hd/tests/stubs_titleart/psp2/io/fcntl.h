#pragma once
#include <psp2/types.h>
#ifdef __cplusplus
extern "C" {
#endif
#define SCE_O_RDONLY 1
#define SCE_O_WRONLY 2
#define SCE_O_CREAT 0x200
#define SCE_O_TRUNC 0x400
SceUID sceIoOpen(const char* file, int flags, SceMode mode);
int sceIoClose(SceUID fd);
int sceIoRead(SceUID fd, void* data, SceSize size);
int sceIoWrite(SceUID fd, const void* data, SceSize size);
int sceIoRemove(const char* file);
int sceIoRename(const char* oldname, const char* newname);
#ifdef __cplusplus
}
#endif
