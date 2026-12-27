#pragma once
#include <psp2/types.h>
#ifdef __cplusplus
extern "C" {
#endif
typedef uint8_t SceChar8;
typedef struct SceAppUtilInitParam { SceSize workBufSize; uint8_t reserved[60]; } SceAppUtilInitParam;
typedef struct SceAppUtilBootParam { unsigned int attr; unsigned int appVersion; uint8_t reserved[32]; } SceAppUtilBootParam;
enum { SCE_SYSTEM_PARAM_ID_LANG = 1, SCE_SYSTEM_PARAM_ID_ENTER_BUTTON = 2, SCE_SYSTEM_PARAM_ID_USERNAME = 3 };
int sceAppUtilInit(SceAppUtilInitParam* initParam, SceAppUtilBootParam* bootParam);
int sceAppUtilShutdown(void);
int sceAppUtilSystemParamGetInt(unsigned int paramId, int* value);
int sceAppUtilSystemParamGetString(unsigned int paramId, SceChar8* buf, SceSize bufSize);
typedef int SceSystemParamLang;
typedef int SceSystemParamEnterButtonAssign;
#define SCE_APPUTIL_ERROR_BUSY (int) 0x80100660
#ifdef __cplusplus
}
#endif
