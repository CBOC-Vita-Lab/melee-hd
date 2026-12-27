#pragma once
#include <psp2/types.h>
#include <psp2/common_dialog.h>
#ifdef __cplusplus
extern "C" {
#endif
typedef uint16_t SceWChar16;
#ifndef SCE_TRUE
#define SCE_TRUE 1
#define SCE_FALSE 0
#endif
enum { SCE_IME_TYPE_DEFAULT = 0, SCE_IME_TYPE_BASIC_LATIN = 1, SCE_IME_TYPE_NUMBER = 2, SCE_IME_TYPE_EXTENDED_NUMBER = 3, SCE_IME_TYPE_URL = 4, SCE_IME_TYPE_MAIL = 5 };
#define SCE_IME_LANGUAGE_ENGLISH 0x00000002ULL
#define SCE_IME_OPTION_NO_ASSISTANCE 0x00000100
enum { SCE_IME_DIALOG_BUTTON_NONE = 0, SCE_IME_DIALOG_BUTTON_CLOSE = 1, SCE_IME_DIALOG_BUTTON_ENTER = 2 };
typedef struct SceImeDialogParam {
    SceUInt32 sdkVersion; SceCommonDialogParam commonParam; SceUInt64 supportedLanguages; SceBool languagesForced; SceUInt32 type; SceUInt32 option;
    void* filter; SceUInt32 dialogMode; SceUInt32 textBoxMode; const SceWChar16* title; SceUInt32 maxTextLength; SceWChar16* initialText;
    SceWChar16* inputTextBuffer; uint8_t reserved[32];
} SceImeDialogParam;
typedef struct SceImeDialogResult { SceInt32 result; SceInt32 button; uint8_t reserved[28]; } SceImeDialogResult;
void sceImeDialogParamInit(SceImeDialogParam* param);
int sceImeDialogInit(const SceImeDialogParam* param);
SceCommonDialogStatus sceImeDialogGetStatus(void);
int sceImeDialogGetResult(SceImeDialogResult* result);
int sceImeDialogAbort(void);
int sceImeDialogTerm(void);
#ifdef __cplusplus
}
#endif
