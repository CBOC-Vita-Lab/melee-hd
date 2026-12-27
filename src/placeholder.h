#ifndef PLACEHOLDER_H
#define PLACEHOLDER_H

#include <m2c_macros.h> // IWYU pragma: export

/// label in jump table
typedef void (*jmp_t)(void);

/// A jump table
typedef jmp_t jtbl_t[];

#ifndef MWERKS_GEKKO
/* Reciprocal sqrt estimate; callers Newton-refine it as 1/sqrt. */
#ifndef MELEE_FAST_RSQRT
#if defined(TARGET_VITA)
#define MELEE_FAST_RSQRT 1
#else
#define MELEE_FAST_RSQRT 0
#endif
#endif
#if MELEE_FAST_RSQRT
#define __frsqrte(x) (1.0f / sqrtf((float)(x)))
#else
#define __frsqrte(x) (1.0 / sqrt(x))
#endif
#define sqrtf__Ff(x) sqrtf(x)
#define sqrtf_accurate(x) sqrtf(x)
#define __fabs(f) fabsf(f)
#endif

#ifndef UNK_T
#ifdef M2CTX
#define UNK_T M2C_UNK
#else
#define UNK_T void*
#endif
#endif

#define U32_TO_F32 4503599627370496.0
#define S32_TO_F32 4503601774854144.0

/* A local that is fully written before it is read, in a hot function: skip -ftrivial-auto-var-init=zero's memset for it.
 * Only where every byte is written first (GXInitTexObj memsets its object, padding arrays are never read). */
#if defined(__GNUC__) && !defined(__clang__) && __GNUC__ >= 12
#define MELEE_NOINIT __attribute__((uninitialized))
#else
#define MELEE_NOINIT
#endif

#ifdef MELEE_PAD_STACK_NOP
/* Non-GameCube builds: the padding only mattered for matching MWCC stack layouts. With
 * -ftrivial-auto-var-init=zero it becomes a live memset on every call. */
#define PAD_STACK(bytes) \
    do { \
    } while (0)
#else
#define PAD_STACK(bytes) \
    do { \
        UNUSED unsigned char _[(bytes)]; \
    } while (0)
#endif

/// @warning Creates fake @c .rodata entries!
#define FORCE_PAD_STACK(bytes) \
    do { \
        UNUSED unsigned char _[(bytes)] = { 0 }; \
    } while (0)

#define FORCE_PAD_STACK_4 \
    do { \
        UNUSED u32 _0 = 0; \
    } while (0)

#define FORCE_PAD_STACK_8 \
    do { \
        UNUSED u64 _0 = 0; \
    } while (0)

#define FORCE_PAD_STACK_16 \
    do { \
        UNUSED u64 _0 = 0, _1 = 0; \
    } while (0)

#define FORCE_PAD_STACK_32 \
    do { \
        UNUSED u64 _0 = 0, _1 = 0, _2 = 0, _3 = 0; \
    } while (0)

#endif
