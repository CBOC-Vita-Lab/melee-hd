#pragma once
#include <psp2/types.h>
#ifdef __cplusplus
extern "C" {
#endif
#define SCE_AUDIO_OUT_PORT_TYPE_BGM 1
#define SCE_AUDIO_OUT_MODE_STEREO 1
int sceAudioOutOpenPort(int, int, int, int);
int sceAudioOutOutput(int, const void*);
int sceAudioOutReleasePort(int);
#define SCE_AUDIO_OUT_PORT_TYPE_MAIN 0
#define SCE_AUDIO_OUT_PORT_TYPE_VOICE 2
#define SCE_AUDIO_OUT_MODE_MONO 0
#define SCE_AUDIO_VOLUME_0DB 32768
typedef enum SceAudioOutChannelFlag { SCE_AUDIO_VOLUME_FLAG_L_CH = 1, SCE_AUDIO_VOLUME_FLAG_R_CH = 2 } SceAudioOutChannelFlag;
int sceAudioOutSetVolume(int port, SceAudioOutChannelFlag flag, int* vol);
int sceAudioOutGetRestSample(int port);
int sceAudioOutSetConfig(int port, SceSize len, int freq, int mode);
#ifdef __cplusplus
}
#endif
