#pragma once
#include <psp2/types.h>
#ifdef __cplusplus
extern "C" {
#endif
enum { SCE_POWER_CB_AFTER_SYSTEM_RESUME = 0x00000080, SCE_POWER_CB_BATTERY_ONLINE = 0x00000100, SCE_POWER_CB_THERMAL_SUSPEND = 0x00000200,
       SCE_POWER_CB_LOW_BATTERY_SUSPEND = 0x00000400, SCE_POWER_CB_LOW_BATTERY = 0x00000800, SCE_POWER_CB_POWER_ONLINE = 0x00001000,
       SCE_POWER_CB_SYSTEM_SUSPEND = 0x00010000, SCE_POWER_CB_SYSTEM_RESUMING = 0x00020000, SCE_POWER_CB_SYSTEM_RESUME = 0x00040000,
       SCE_POWER_CB_UNK_0x100000 = 0x00100000, SCE_POWER_CB_APP_RESUME = 0x00200000, SCE_POWER_CB_APP_SUSPEND = 0x00400000,
       SCE_POWER_CB_APP_RESUMING = 0x00800000, SCE_POWER_CB_BUTTON_PS_START_PRESS = 0x04000000, SCE_POWER_CB_BUTTON_PS_POWER_PRESS = 0x08000000,
       SCE_POWER_CB_BUTTON_PS_HOLD = 0x10000000, SCE_POWER_CB_BUTTON_PS_PRESS = 0x20000000, SCE_POWER_CB_BUTTON_POWER_HOLD = 0x40000000,
       SCE_POWER_CB_BUTTON_POWER_PRESS = (int) 0x80000000 };
int scePowerRegisterCallback(SceUID cbid);
int scePowerUnregisterCallback(SceUID cbid);
int scePowerGetArmClockFrequency(void);
int scePowerGetBusClockFrequency(void);
int scePowerGetGpuClockFrequency(void);
int scePowerGetGpuXbarClockFrequency(void);
int scePowerSetArmClockFrequency(int freq);
int scePowerSetBusClockFrequency(int freq);
int scePowerSetGpuClockFrequency(int freq);
int scePowerSetGpuXbarClockFrequency(int freq);
int scePowerGetBatteryLifePercent(void);
int scePowerIsBatteryCharging(void);
int scePowerIsPowerOnline(void);
#ifdef __cplusplus
}
#endif
