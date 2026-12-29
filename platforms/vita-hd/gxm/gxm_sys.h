// Platform headers used by the direct-GXM back end.
#pragma once
#if defined(__vita__) && !defined(ML_GXM_HOST_STUB)
#include <psp2/gxm.h>
#include <psp2/display.h>
#include <psp2/kernel/sysmem.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/kernel/clib.h>
#include <vitashark.h>
#define ML_GXM_ON_VITA 1
#else
#include "psp2/gxm.h"
#include "psp2/display.h"
#include "psp2/kernel/sysmem.h"
#include "psp2/kernel/threadmgr.h"
#include "psp2/kernel/clib.h"
#include "vitashark.h"
#define ML_GXM_ON_VITA 0
#endif
