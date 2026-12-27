#pragma once
#ifdef __cplusplus
extern "C" {
#endif
typedef void* tjhandle;
#define TJPF_RGBA 7
#define TJFLAG_FASTUPSAMPLE 256
#define TJFLAG_FASTDCT 2048
#define TJERR_FATAL 1
tjhandle tjInitDecompress(void);
int tjDestroy(tjhandle);
int tjDecompressHeader3(tjhandle, const unsigned char*, unsigned long, int*, int*, int*, int*);
int tjDecompress2(tjhandle, const unsigned char*, unsigned long, unsigned char*, int, int, int, int, int);
int tjGetErrorCode(tjhandle);
char* tjGetErrorStr2(tjhandle);
#ifdef __cplusplus
}
#endif
