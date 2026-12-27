#pragma once
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
int sceAppMgrGetDevInfo(const char* dev, uint64_t* max_size, uint64_t* free_size);
#ifdef __cplusplus
}
#endif
