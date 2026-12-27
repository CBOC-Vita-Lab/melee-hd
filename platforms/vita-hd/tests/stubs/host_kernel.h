/* Host test kernel: a scripted stand-in for the few kernel calls vita_cores.cpp and pace.c make, defined in tests/host_kernel.cpp. */
#pragma once
#include <psp2/types.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/display.h>

#ifdef __cplusplus
extern "C" {
#endif
/* How the scripted kernel treats the fourth core (mask 0x80000). */
typedef enum {
    HK_CORE3_OK = 0,
    HK_CORE3_REFUSED = 1,
    HK_CORE3_READBACK_DROPS = 2,
    HK_CORE3_THREAD_SHARES_CORE0 = 3,
    HK_CORE3_STALLED = 4
} HostCore3Mode;
void host_kernel_set_core3(HostCore3Mode mode);
#ifdef __cplusplus
}
#endif
