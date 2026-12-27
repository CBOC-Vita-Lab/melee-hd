#pragma once
#include <psp2/types.h>
#ifdef __cplusplus
extern "C" {
#endif
enum { SCE_SYSMODULE_NET = 0x0001, SCE_SYSMODULE_HTTPS = 0x0003, SCE_SYSMODULE_SSL = 0x000D, SCE_SYSMODULE_HTTP = 0x0002, SCE_SYSMODULE_IME = 0x0026,
       SCE_SYSMODULE_APPUTIL = 0x0024, SCE_SYSMODULE_JPEG = 0x0020 };
int sceSysmoduleLoadModule(SceUInt16 id);
int sceSysmoduleUnloadModule(SceUInt16 id);
int sceSysmoduleIsLoaded(SceUInt16 id);
#ifdef __cplusplus
}
#endif
