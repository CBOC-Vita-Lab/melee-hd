#pragma once
#include <psp2/types.h>
#ifdef __cplusplus
extern "C" {
#endif
int sceAppMgrAppParamGetString(int pid, int param, char* string, SceSize length);
#ifdef __cplusplus
}
#endif
