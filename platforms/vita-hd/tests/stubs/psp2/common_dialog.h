#pragma once
#include <psp2/types.h>
#ifdef __cplusplus
extern "C" {
#endif
typedef enum SceCommonDialogStatus { SCE_COMMON_DIALOG_STATUS_NONE = 0, SCE_COMMON_DIALOG_STATUS_RUNNING = 1, SCE_COMMON_DIALOG_STATUS_FINISHED = 2 } SceCommonDialogStatus;
#define SCE_COMMON_DIALOG_ERROR_BUSY (int) 0x80020401
typedef struct SceCommonDialogConfigParam { SceUInt32 sdkVersion; int language; int enterButtonAssign; uint8_t reserved[32]; } SceCommonDialogConfigParam;
typedef struct SceCommonDialogParam { void* infobarParam; void* bgColor; void* dimmerColor; uint8_t reserved[60]; SceUInt32 magic; } SceCommonDialogParam;
void sceCommonDialogConfigParamInit(SceCommonDialogConfigParam* param);
int sceCommonDialogSetConfigParam(const SceCommonDialogConfigParam* param);
#ifdef __cplusplus
}
#endif
