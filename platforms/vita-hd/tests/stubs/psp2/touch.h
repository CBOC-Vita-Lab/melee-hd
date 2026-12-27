#pragma once
#include <psp2/types.h>
#ifdef __cplusplus
extern "C" {
#endif
#define SCE_TOUCH_PORT_FRONT 0
#define SCE_TOUCH_SAMPLING_STATE_START 1
typedef struct SceTouchReport { uint8_t id, force; int16_t x, y; } SceTouchReport;
typedef struct SceTouchData { uint64_t timeStamp; unsigned status; unsigned reportNum; SceTouchReport report[8]; } SceTouchData;
typedef struct SceTouchPanelInfo { int16_t minAaX, minAaY, maxAaX, maxAaY, minDispX, minDispY, maxDispX, maxDispY; uint8_t minForce, maxForce; } SceTouchPanelInfo;
int sceTouchSetSamplingState(int, int);
int sceTouchGetPanelInfo(int, SceTouchPanelInfo*);
int sceTouchPeek(int, SceTouchData*, unsigned);
#define SCE_TOUCH_PORT_BACK 1
#ifdef __cplusplus
}
#endif
