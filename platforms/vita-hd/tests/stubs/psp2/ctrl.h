#pragma once
#include <psp2/types.h>
#ifdef __cplusplus
extern "C" {
#endif
typedef struct SceCtrlData { uint64_t timeStamp; unsigned buttons; uint8_t lx, ly, rx, ry; uint8_t up, right, down, left, lt2, rt2, lt, rt, triangle, circle, cross, square; uint8_t reserved[4]; } SceCtrlData;
#define SCE_CTRL_MODE_ANALOG_WIDE 2
enum { SCE_CTRL_SELECT=1, SCE_CTRL_L3=2, SCE_CTRL_R3=4, SCE_CTRL_START=8, SCE_CTRL_UP=0x10, SCE_CTRL_RIGHT=0x20, SCE_CTRL_DOWN=0x40,
 SCE_CTRL_LEFT=0x80, SCE_CTRL_LTRIGGER=0x100, SCE_CTRL_RTRIGGER=0x200, SCE_CTRL_L1=0x400, SCE_CTRL_R1=0x800, SCE_CTRL_TRIANGLE=0x1000,
 SCE_CTRL_CIRCLE=0x2000, SCE_CTRL_CROSS=0x4000, SCE_CTRL_SQUARE=0x8000, SCE_CTRL_L2=SCE_CTRL_LTRIGGER, SCE_CTRL_R2=SCE_CTRL_RTRIGGER };
int sceCtrlSetSamplingMode(int);
int sceCtrlSetSamplingModeExt(int);
int sceCtrlPeekBufferPositive(int, SceCtrlData*, int);
int sceCtrlPeekBufferPositive2(int, SceCtrlData*, int);
int sceCtrlPeekBufferPositiveExt2(int, SceCtrlData*, int);
typedef struct SceCtrlActuator { unsigned char small; unsigned char large; uint8_t unk[6]; } SceCtrlActuator;
typedef struct SceCtrlPortInfo { uint8_t port[5]; uint8_t unk[11]; } SceCtrlPortInfo;
enum { SCE_CTRL_TYPE_UNPAIRED = 0, SCE_CTRL_TYPE_PHY = 1, SCE_CTRL_TYPE_VIRT = 2, SCE_CTRL_TYPE_DS3 = 4, SCE_CTRL_TYPE_DS4 = 8 };
int sceCtrlSetActuator(int port, const SceCtrlActuator* state);
int sceCtrlGetControllerPortInfo(SceCtrlPortInfo* info);
#ifdef __cplusplus
}
#endif
