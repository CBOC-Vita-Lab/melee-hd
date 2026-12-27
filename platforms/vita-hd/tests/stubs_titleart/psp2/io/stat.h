#pragma once
#include <psp2/types.h>
#ifdef __cplusplus
extern "C" {
#endif
#define SCE_S_IFDIR 0x1000
#define SCE_S_IFREG 0x2000
#define SCE_S_ISDIR(m) (((m) & 0xF000) == SCE_S_IFDIR)
#define SCE_S_ISREG(m) (((m) & 0xF000) == SCE_S_IFREG)
typedef struct SceIoStat { unsigned int st_mode; SceOff st_size; } SceIoStat;
int sceIoGetstat(const char* file, SceIoStat* stat);
int sceIoMkdir(const char* dir, SceMode mode);
#ifdef __cplusplus
}
#endif
