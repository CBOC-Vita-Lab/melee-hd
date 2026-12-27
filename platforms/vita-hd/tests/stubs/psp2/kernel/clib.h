#pragma once
#include <psp2/types.h>
#ifdef __cplusplus
extern "C" {
#endif
int sceClibPrintf(const char* fmt, ...);
int sceClibSnprintf(char* dst, SceSize len, const char* fmt, ...);
void* sceClibMemcpy(void* dst, const void* src, SceSize len);
void* sceClibMemset(void* dst, int ch, SceSize len);
#ifdef __cplusplus
}
#endif
