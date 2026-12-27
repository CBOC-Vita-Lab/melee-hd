#pragma once
#include <psp2/types.h>
#ifdef __cplusplus
extern "C" {
#endif
uint64_t sceKernelGetProcessTimeWide(void);
uint32_t sceKernelGetProcessTimeLow(void);
int sceKernelExitProcess(int);
#define SCE_KERNEL_POWER_TICK_DEFAULT 0
#define SCE_KERNEL_POWER_TICK_DISABLE_AUTO_SUSPEND 1
#define SCE_KERNEL_POWER_TICK_DISABLE_OLED_OFF 4
#define SCE_KERNEL_POWER_TICK_DISABLE_OLED_DIMMING 6
int sceKernelPowerTick(int type);
#ifdef __cplusplus
}
#endif
