/* SPDX-License-Identifier: MIT */
/*
 * pk_neon_memops: ARMv7 Cortex-A9 NEON memcpy/memmove/memset + ARM RTABI
 * __aeabi_mem{move,clr,set}{,4,8} wrappers for PS Vita
 * (-Wl,--wrap=memcpy -Wl,--wrap=memmove -Wl,--wrap=memset -Wl,--wrap=__aeabi_*).
 *
 * Adapted for Melee HD from vitadhoc-2.0 playerkit/vita/pk_neon_memops.c.
 * Gated by TC_NEON_MEMOPS=1 (default ON; set TC_NEON_MEMOPS=0 to A/B against
 * newlib's scalar word/byte loops).
 *
 * Note that VitaSDK's libc.a aeabi_memcpy.o already tail-jumps to memcpy,
 * whereas libc.a __aeabi_memmove is a byte loop and __aeabi_memset/__aeabi_memclr
 * are scalar word loops.  All wrappers are verified safe under -mfloat-abi=hard
 * because __wrap_memcpy/__wrap_memmove/__wrap_memset never touch callee-saved
 * d8..d15.
 *
 * Vita memory safety: USER_RW (Normal Cacheable) and USER_RW_UNCACHE /
 * USER_CDRAM_RW (Normal Non-Cacheable / Write-Combine) all support unaligned
 * ARMv7 vld1.8/vst1.8 and ldr/str accesses on Cortex-A9 (SCTLR.A=0), and
 * copies >= 256 bytes align dst to 16 bytes for write-combine burst efficiency.
 *
 * Copyright CBOC-Vita. MIT licence (adapted from playerkit/vita/pk_neon_memops.c).
 */
#if (defined(__vita__) && (defined(__ARM_NEON) || defined(__ARM_NEON__))) || \
    defined(PK_NEON_MEMOPS_HOST_TEST)

#include <arm_neon.h>
#include <stddef.h>
#include <stdint.h>

#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC push_options
#pragma GCC optimize("no-tree-loop-distribute-patterns")
#endif

#if defined(__clang__)
#define PK_MEMOPS_NO_BUILTIN __attribute__((no_builtin))
#elif defined(__GNUC__)
#define PK_MEMOPS_NO_BUILTIN __attribute__((optimize("no-tree-loop-distribute-patterns")))
#else
#define PK_MEMOPS_NO_BUILTIN
#endif

typedef uint16_t u16_ua __attribute__((aligned(1), may_alias));
typedef uint32_t u32_ua __attribute__((aligned(1), may_alias));

static inline __attribute__((always_inline)) uint16_t load_u16(const uint8_t *p)
{
   return *(const u16_ua *)p;
}

static inline __attribute__((always_inline)) void store_u16(uint8_t *p, uint16_t v)
{
   *(u16_ua *)p = v;
}

static inline __attribute__((always_inline)) uint32_t load_u32(const uint8_t *p)
{
   return *(const u32_ua *)p;
}

static inline __attribute__((always_inline)) void store_u32(uint8_t *p, uint32_t v)
{
   *(u32_ua *)p = v;
}

static inline __attribute__((always_inline)) void copy64_unaligned(uint8_t *d, const uint8_t *s)
{
   const uint8x16_t q0 = vld1q_u8(s);
   const uint8x16_t q1 = vld1q_u8(s + 16);
   const uint8x16_t q2 = vld1q_u8(s + 32);
   const uint8x16_t q3 = vld1q_u8(s + 48);
   vst1q_u8(d, q0);
   vst1q_u8(d + 16, q1);
   vst1q_u8(d + 32, q2);
   vst1q_u8(d + 48, q3);
}

static inline __attribute__((always_inline)) void fill64_unaligned(uint8_t *d, uint8x16_t v)
{
   vst1q_u8(d, v);
   vst1q_u8(d + 16, v);
   vst1q_u8(d + 32, v);
   vst1q_u8(d + 48, v);
}

void *__wrap_memmove(void *dst, const void *src, size_t n);

__attribute__((noinline)) PK_MEMOPS_NO_BUILTIN
void *__wrap_memcpy(void *__restrict dst, const void *__restrict src, size_t n)
{
   uint8_t *__restrict d;
   const uint8_t *__restrict s;

   if (__builtin_expect(n == 0, 0))
      return dst;

   d = (uint8_t *__restrict)dst;
   s = (const uint8_t *__restrict)src;

   if (n < 16u)
   {
      if (n >= 8u)
      {
         const uint8x8_t a = vld1_u8(s);
         const uint8x8_t b = vld1_u8(s + n - 8u);
         vst1_u8(d, a);
         vst1_u8(d + n - 8u, b);
         return dst;
      }
      if (n >= 4u)
      {
         const uint32_t a = load_u32(s);
         const uint32_t b = load_u32(s + n - 4u);
         store_u32(d, a);
         store_u32(d + n - 4u, b);
         return dst;
      }
      if (n >= 2u)
      {
         const uint16_t a = load_u16(s);
         const uint16_t b = load_u16(s + n - 2u);
         store_u16(d, a);
         store_u16(d + n - 2u, b);
         return dst;
      }
      d[0] = s[0];
      return dst;
   }

   if (n <= 32u)
   {
      const uint8x16_t q0 = vld1q_u8(s);
      const uint8x16_t q1 = vld1q_u8(s + n - 16u);
      vst1q_u8(d, q0);
      vst1q_u8(d + n - 16u, q1);
      return dst;
   }

   if (n <= 64u)
   {
      const uint8x16_t q0 = vld1q_u8(s);
      const uint8x16_t q1 = vld1q_u8(s + 16u);
      const uint8x16_t q2 = vld1q_u8(s + n - 32u);
      const uint8x16_t q3 = vld1q_u8(s + n - 16u);
      vst1q_u8(d, q0);
      vst1q_u8(d + 16u, q1);
      vst1q_u8(d + n - 32u, q2);
      vst1q_u8(d + n - 16u, q3);
      return dst;
   }

   /* Overlapping ranges: the GameCube library memcpy is overlap safe (and newlib's
    * forward copy was for dst < src), but the unaligned head/tail blocks below are
    * not: they read source bytes again after writing over them.  Up to 64 bytes
    * every load happens before the first store; above, hand over to memmove. */
   if (__builtin_expect((uintptr_t)d - (uintptr_t)s < n || (uintptr_t)s - (uintptr_t)d < n, 0))
      return __wrap_memmove(dst, src, n);

   if (n >= 256u)
   {
      const uint8x16_t head = vld1q_u8(s);
      const size_t adv = 16u - ((uintptr_t)d & 15u);
      vst1q_u8(d, head);
      d += adv;
      s += adv;
      n -= adv;
      do
      {
         __builtin_prefetch(s + 256, 0, 0);
         __builtin_prefetch(s + 288, 0, 0);
         copy64_unaligned(d, s);
         s += 64u;
         d += 64u;
         n -= 64u;
      } while (n >= 64u);
   }
   else
   {
      do
      {
         __builtin_prefetch(s + 96, 0, 0);
         copy64_unaligned(d, s);
         s += 64u;
         d += 64u;
         n -= 64u;
      } while (n >= 64u);
   }

   if (n)
      copy64_unaligned(d + n - 64u, s + n - 64u);

   return dst;
}

__attribute__((noinline)) PK_MEMOPS_NO_BUILTIN
void *__wrap_memmove(void *dst, const void *src, size_t n)
{
   uint8_t *d = (uint8_t *)dst;
   const uint8_t *s = (const uint8_t *)src;
   uintptr_t da, sa;

   if (__builtin_expect(n == 0 || d == s, 0))
      return dst;

   da = (uintptr_t)d;
   sa = (uintptr_t)s;

   /* Strictly non-overlapping ranges (overflow-free) can safely delegate to
    * __wrap_memcpy without violating its __restrict qualifier. */
   if (da < sa ? (sa - da >= n) : (da - sa >= n))
      return __wrap_memcpy(dst, src, n);

   /* Overlapping forward (dst < src): strict forward chunks without __restrict
    * and without backing up on the tail. */
   if (da < sa)
   {
      while (n >= 64u)
      {
         __builtin_prefetch(s + 128u, 0, 0);
         copy64_unaligned(d, s);
         s += 64u;
         d += 64u;
         n -= 64u;
      }
      while (n >= 16u)
      {
         vst1q_u8(d, vld1q_u8(s));
         s += 16u;
         d += 16u;
         n -= 16u;
      }
      if (n >= 8u)
      {
         vst1_u8(d, vld1_u8(s));
         s += 8u;
         d += 8u;
         n -= 8u;
      }
      if (n >= 4u)
      {
         store_u32(d, load_u32(s));
         s += 4u;
         d += 4u;
         n -= 4u;
      }
      if (n >= 2u)
      {
         store_u16(d, load_u16(s));
         s += 2u;
         d += 2u;
         n -= 2u;
      }
      if (n)
         d[0] = s[0];
      return dst;
   }

   /* Overlapping backward (dst > src): copy from high to low. */
   d += n;
   s += n;

   while (n >= 64u)
   {
      d -= 64u;
      s -= 64u;
      n -= 64u;
      copy64_unaligned(d, s);
   }
   while (n >= 16u)
   {
      d -= 16u;
      s -= 16u;
      n -= 16u;
      vst1q_u8(d, vld1q_u8(s));
   }
   if (n >= 8u)
   {
      d -= 8u;
      s -= 8u;
      n -= 8u;
      vst1_u8(d, vld1_u8(s));
   }
   if (n >= 4u)
   {
      d -= 4u;
      s -= 4u;
      n -= 4u;
      store_u32(d, load_u32(s));
   }
   if (n >= 2u)
   {
      d -= 2u;
      s -= 2u;
      n -= 2u;
      store_u16(d, load_u16(s));
   }
   if (n)
      d[-1] = s[-1];

   return dst;
}

__attribute__((noinline)) PK_MEMOPS_NO_BUILTIN
void *__wrap_memset(void *dst, int c, size_t n)
{
   uint8_t *d;
   uint8_t byte;
   uint8x16_t v;

   if (__builtin_expect(n == 0, 0))
      return dst;

   d = (uint8_t *)dst;
   byte = (uint8_t)c;

   if (n < 16u)
   {
      uint32_t v32;
      if (n >= 8u)
      {
         const uint8x8_t v8 = vdup_n_u8(byte);
         vst1_u8(d, v8);
         vst1_u8(d + n - 8u, v8);
         return dst;
      }
      v32 = (uint32_t)byte * 0x01010101u;
      if (n >= 4u)
      {
         store_u32(d, v32);
         store_u32(d + n - 4u, v32);
         return dst;
      }
      if (n >= 2u)
      {
         const uint16_t v16 = (uint16_t)v32;
         store_u16(d, v16);
         store_u16(d + n - 2u, v16);
         return dst;
      }
      d[0] = byte;
      return dst;
   }

   v = vdupq_n_u8(byte);

   if (n <= 32u)
   {
      vst1q_u8(d, v);
      vst1q_u8(d + n - 16u, v);
      return dst;
   }

   if (n <= 64u)
   {
      vst1q_u8(d, v);
      vst1q_u8(d + 16u, v);
      vst1q_u8(d + n - 32u, v);
      vst1q_u8(d + n - 16u, v);
      return dst;
   }

   if (n >= 256u)
   {
      const size_t adv = 16u - ((uintptr_t)d & 15u);
      vst1q_u8(d, v);
      d += adv;
      n -= adv;
   }

   do
   {
      fill64_unaligned(d, v);
      d += 64u;
      n -= 64u;
   } while (n >= 64u);

   if (n)
      fill64_unaligned(d + n - 64u, v);

   return dst;
}

/*
 * ARM RTABI (section 4.3.4) wrappers:
 *   __aeabi_memmove{,4,8}(void *dst, const void *src, size_t n)
 *   __aeabi_memclr{,4,8}(void *dst, size_t n)
 *   __aeabi_memset{,4,8}(void *dst, size_t n, int c)  <-- n and c SWAPPED vs C memset!
 */
PK_MEMOPS_NO_BUILTIN
void __wrap___aeabi_memmove(void *dst, const void *src, size_t n)
{
   (void)__wrap_memmove(dst, src, n);
}

PK_MEMOPS_NO_BUILTIN
void __wrap___aeabi_memmove4(void *dst, const void *src, size_t n)
{
   (void)__wrap_memmove(dst, src, n);
}

PK_MEMOPS_NO_BUILTIN
void __wrap___aeabi_memmove8(void *dst, const void *src, size_t n)
{
   (void)__wrap_memmove(dst, src, n);
}

PK_MEMOPS_NO_BUILTIN
void __wrap___aeabi_memclr(void *dst, size_t n)
{
   (void)__wrap_memset(dst, 0, n);
}

PK_MEMOPS_NO_BUILTIN
void __wrap___aeabi_memclr4(void *dst, size_t n)
{
   (void)__wrap_memset(dst, 0, n);
}

PK_MEMOPS_NO_BUILTIN
void __wrap___aeabi_memclr8(void *dst, size_t n)
{
   (void)__wrap_memset(dst, 0, n);
}

PK_MEMOPS_NO_BUILTIN
void __wrap___aeabi_memset(void *dst, size_t n, int c)
{
   (void)__wrap_memset(dst, c, n);
}

PK_MEMOPS_NO_BUILTIN
void __wrap___aeabi_memset4(void *dst, size_t n, int c)
{
   (void)__wrap_memset(dst, c, n);
}

PK_MEMOPS_NO_BUILTIN
void __wrap___aeabi_memset8(void *dst, size_t n, int c)
{
   (void)__wrap_memset(dst, c, n);
}

#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC pop_options
#endif

#endif /* (__vita__ && __ARM_NEON) || PK_NEON_MEMOPS_HOST_TEST */
