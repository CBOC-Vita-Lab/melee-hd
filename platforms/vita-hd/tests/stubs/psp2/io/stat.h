#pragma once
#include <psp2/types.h>
#ifdef __cplusplus
extern "C" {
#endif
typedef struct SceIoStat { int st_mode; unsigned int st_attr; SceOff st_size; } SceIoStat;
#define SCE_S_IFDIR 0x1000
#define SCE_S_IFREG 0x2000
#define SCE_S_ISDIR(m) (((m) & 0xF000) == SCE_S_IFDIR)
#define SCE_S_ISREG(m) (((m) & 0xF000) == SCE_S_IFREG)
int sceIoGetstat(const char*, SceIoStat*);
int sceIoMkdir(const char*, int);
#ifdef __cplusplus
}
#endif
