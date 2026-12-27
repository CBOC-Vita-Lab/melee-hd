/* Force-included (-include) into every SDK C file: MWCC intrinsics and PPC-only calls for a host compiler. */
#ifndef GX_PRELUDE_H
#define GX_PRELUDE_H
#include <stdint.h>
#define PORT_GX 1
static inline int __cntlzw(unsigned int v) { return v ? __builtin_clz(v) : 32; }
static inline void __sync(void) { __sync_synchronize(); }
#endif
